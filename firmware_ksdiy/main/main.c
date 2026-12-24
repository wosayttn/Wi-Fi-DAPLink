/* BSD Socket API Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <sys/param.h>

#include "sdkconfig.h"
#include "main/os_printf.h"
#include "main/tcp_server.h"
#include "main/tcp_netconn.h"
#include "main/kcp_server.h"
#include "main/uart_bridge.h"
#include "main/timer.h"
#include "main/wifi_configuration.h"
#include "main/wifi_handle.h"
#include "main/wifi_cli.h"
#include "main/led_status.h"
#include "main/lcd_status.h"

#include "components/corsacOTA/src/corsacOTA.h"
#include "components/DAP/include/swd_host.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_wifi.h"
#ifdef CONFIG_IDF_TARGET_ESP8266
    #include "esp_event_loop.h"
#endif
#include "esp_log.h"
#include "nvs_flash.h"

#include "lwip/err.h"
#include "lwip/sockets.h"
#include "lwip/sys.h"
#include <lwip/netdb.h>

#include "mdns.h"
#include "microlink.h"
#include "esp_mac.h"

extern void DAP_Setup(void);
extern void DAP_Thread(void *argument);
extern void SWO_Thread();

TaskHandle_t kDAPTaskHandle = NULL;

static const char *MDNS_TAG = "server_common";

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define DAP_TASK_AFFINITY 1
#else
#define DAP_TASK_AFFINITY 0
#endif

void mdns_setup() {
    // initialize mDNS
    int ret;
    ret = mdns_init();
    if (ret != ESP_OK) {
        ESP_LOGW(MDNS_TAG, "mDNS initialize failed:%d", ret);
        return;
    }

    /* Hostname carries the Wi-Fi MAC suffix (same suffix as the
     * MicroLink device name) so multiple boards can share one LAN
     * and one firmware image: dap-a1b2c3.local */
    static char hostname[32];
    static char instance[40];
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(hostname, sizeof(hostname), "%s-%02x%02x%02x",
             MDNS_HOSTNAME, mac[3], mac[4], mac[5]);
    snprintf(instance, sizeof(instance), "%s %02x%02x%02x",
             MDNS_INSTANCE, mac[3], mac[4], mac[5]);

    // set mDNS hostname
    ret = mdns_hostname_set(hostname);
    if (ret != ESP_OK) {
        ESP_LOGW(MDNS_TAG, "mDNS set hostname failed:%d", ret);
        return;
    }
    ESP_LOGI(MDNS_TAG, "mDNS hostname set to: [%s.local]", hostname);

    // set default mDNS instance name
    ret = mdns_instance_name_set(instance);
    if (ret != ESP_OK) {
        ESP_LOGW(MDNS_TAG, "mDNS set instance name failed:%d", ret);
        return;
    }
    ESP_LOGI(MDNS_TAG, "mDNS instance name set to: [%s]", instance);
}

static const char *microlink_state_name(microlink_state_t state)
{
    switch (state) {
    case ML_STATE_IDLE:         return "IDLE";
    case ML_STATE_WIFI_WAIT:    return "WIFI_WAIT";
    case ML_STATE_CONNECTING:   return "CONNECTING";
    case ML_STATE_REGISTERING:  return "REGISTERING";
    case ML_STATE_CONNECTED:    return "CONNECTED";
    case ML_STATE_RECONNECTING: return "RECONNECTING";
    case ML_STATE_ERROR:        return "ERROR";
    case ML_STATE_AUTH_FAILED:  return "AUTH_FAILED";
    case ML_STATE_NEEDS_LOGIN:  return "NEEDS_LOGIN";
    default:                    return "UNKNOWN";
    }
}

static void microlink_state_cb(microlink_t *ml, microlink_state_t state,
                               void *user_data)
{
    (void)user_data;
    ESP_LOGI("MICROLINK", "state: %s (%d)", microlink_state_name(state),
             (int)state);
    if (state == ML_STATE_NEEDS_LOGIN) {
        char url[MICROLINK_AUTH_URL_MAX];
        if (microlink_get_auth_url(ml, url, sizeof(url)) == ESP_OK) {
            ESP_LOGW("MICROLINK",
                     "Login required: open this URL to add this device "
                     "to your tailnet:\n%s", url);
        } else {
            ESP_LOGW("MICROLINK",
                     "Login required, but auth URL is not available yet");
        }
    }
    led_status_set_link_state(state == ML_STATE_CONNECTED);
}

void app_main() {
    // struct rst_info *rtc_info = system_get_rst_info();

    // os_printf("reset reason: %x\n", rtc_info->reason);

    // if (rtc_info->reason == REASON_WDT_RST ||
    //     rtc_info->reason == REASON_EXCEPTION_RST ||
    //     rtc_info->reason == REASON_SOFT_WDT_RST)
    // {
    // if (rtc_info->reason == REASON_EXCEPTION_RST)
    // {
    //     os_printf("Fatal exception (%d):\n", rtc_info->exccause);
    // }
    // os_printf("epc1=0x%08x, epc2=0x%08x, epc3=0x%08x,excvaddr=0x%08x, depc=0x%08x\n",
    //             rtc_info->epc1, rtc_info->epc2, rtc_info->epc3,
    //             rtc_info->excvaddr, rtc_info->depc);
    // }

    ESP_ERROR_CHECK(nvs_flash_init());

    /* Onboard RGB status LED: purple slow blink until MicroLink
     * connects, off when idle+connected, phase colors while flashing. */
    led_status_init();
    lcd_status_init();

#if (USE_UART_BRIDGE == 1)
    uart_bridge_init();
#endif
    DAP_Setup();
    timer_init();

    {
        uint32_t dp_idcode = 0;
        uint32_t pdid = 0;
        uint32_t pdid_addr = 0;
        uint8_t probe_res = swd_probe_nuvoton_pdid(&dp_idcode, &pdid, &pdid_addr);
        if (probe_res == 2) {
            ESP_LOGI("SWD_PROBE", "Target DP_IDCODE=0x%08" PRIX32 ", NuMicro PDID=0x%08" PRIX32 " (@0x%08" PRIX32 ")",
                     dp_idcode, pdid, pdid_addr);
        } else if (probe_res == 1) {
            ESP_LOGW("SWD_PROBE", "Target DP_IDCODE=0x%08" PRIX32 ", but failed to read NuMicro PDID (0x40000000 / 0x50000000)",
                     dp_idcode);
        } else {
            ESP_LOGW("SWD_PROBE", "No SWD target detected at boot");
        }
    }

    /* Start UART0 CLI before wifi_init() blocks in wait_for_ip() so Wi-Fi
     * credentials can be provisioned into NVS over USB serial anytime. */
    wifi_cli_start();

    wifi_init();

    /* MicroLink: join the tailnet so DAP (3240) and UART bridge (1234)
     * are reachable remotely. Servers bind INADDR_ANY, so they answer on
     * the tailnet address once the WireGuard netif is up. Auth key empty:
     * node keys persist in NVS from first interactive login.
     * Device name = CONFIG_ML_DEVICE_NAME + "-" + Wi-Fi MAC suffix
     * (microlink_default_device_name), so one firmware image serves
     * every board without name collisions on the tailnet. */
    {
        const char *device_name = microlink_default_device_name();
        ESP_LOGI("MICROLINK", "device name: %s", device_name);
        microlink_config_t ml_config = {
            .auth_key = CONFIG_ML_TAILSCALE_AUTH_KEY,
            .device_name = device_name,
            .enable_derp = true,
            .enable_stun = true,
            .enable_disco = true,
            .max_peers = CONFIG_ML_MAX_PEERS,
            .wifi_tx_power_dbm = 20,
        };
        microlink_t *ml = microlink_init(&ml_config);
        if (ml) {
            microlink_set_state_callback(ml, microlink_state_cb, NULL);
            lcd_status_set_microlink(ml, device_name);
            ESP_ERROR_CHECK(microlink_start(ml));
        } else {
            ESP_LOGE("MICROLINK", "microlink_init failed, continuing without tailnet");
        }
    }

#if (USE_MDNS == 1)
    mdns_setup();
#endif


#if (USE_OTA == 1)
    co_handle_t handle;
    co_config_t config = {
        .thread_name = "corsacOTA",
        .stack_size = 3192,
        .thread_prio = 8,
        .listen_port = 3241,
        .max_listen_num = 2,
        .wait_timeout_sec = 60,
        .wait_timeout_usec = 0,
    };

    corsacOTA_init(&handle, &config);
#endif

    // Specify the usbip server task
#if (USE_TCP_NETCONN == 1)
    xTaskCreatePinnedToCore(tcp_netconn_task, "tcp_server", 4096, NULL, 14, NULL, DAP_TASK_AFFINITY);
#else // BSD style
    xTaskCreatePinnedToCore(tcp_server_task, "tcp_server", 4096, NULL, 14, NULL,
                            DAP_TASK_AFFINITY);
#endif

    // DAP handle task
    xTaskCreatePinnedToCore(DAP_Thread, "DAP_Task", 2048, NULL, 10, &kDAPTaskHandle,
                            DAP_TASK_AFFINITY);

#if defined CONFIG_IDF_TARGET_ESP8266
    #define UART_BRIDGE_TASK_STACK_SIZE 1024
#else
    #define UART_BRIDGE_TASK_STACK_SIZE 4096
#endif

    //// FIXME: potential stack overflow
#if (USE_UART_BRIDGE == 1)
    xTaskCreate(uart_bridge_task, "uart_server", UART_BRIDGE_TASK_STACK_SIZE, NULL, 2, NULL);
#endif
}
