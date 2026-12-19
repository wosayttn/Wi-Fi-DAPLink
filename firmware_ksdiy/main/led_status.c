#include "main/led_status.h"
#include "main/lcd_status.h"
#include "main/uart_bridge.h"

#include "sdkconfig.h"

#if defined(CONFIG_IDF_TARGET_ESP32S3)

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "LED_STATUS";

#define LED_GPIO            38   /* KSDIY ESP32S3 SP onboard WS2812 */
#define LED_BRIGHTNESS      32   /* of 255; keep it easy on the eyes */
#define LED_TICK_MS         20
#define BREATHE_PERIOD_MS   1600
#define TRAFFIC_FLASH_MS    40
#define TRAFFIC_THROTTLE_MS 90 /* flash < throttle: phase color stays visible */
#define PHASE_TIMEOUT_MS    30000
#define LINK_BLINK_PERIOD_MS 2400
#define LINK_BLINK_ON_MS     300

typedef struct {
    uint8_t r, g, b;
} rgb_t;

static const rgb_t COLOR_OFF     = {0, 0, 0};
static const rgb_t COLOR_ERASE   = {LED_BRIGHTNESS, 0, 0};              /* red */
static const rgb_t COLOR_PROGRAM = {LED_BRIGHTNESS, LED_BRIGHTNESS * 3 / 4, 0}; /* yellow */
static const rgb_t COLOR_VERIFY  = {0, 0, LED_BRIGHTNESS};              /* blue */
static const rgb_t COLOR_TRAFFIC = {0, LED_BRIGHTNESS, LED_BRIGHTNESS}; /* cyan */
static const rgb_t COLOR_LINK    = {LED_BRIGHTNESS * 3 / 4, 0, LED_BRIGHTNESS}; /* purple */

static rmt_channel_handle_t s_rmt_chan = NULL;
static rmt_encoder_handle_t s_rmt_encoder = NULL;

static volatile led_phase_t s_phase = LED_PHASE_IDLE;
static volatile TickType_t s_phase_set_tick = 0;
static volatile bool s_link_connected = false;
static volatile TickType_t s_traffic_until = 0;
static volatile TickType_t s_traffic_last = 0;

static void led_write(rgb_t c)
{
    if (!s_rmt_chan || !s_rmt_encoder) {
        return;
    }
    /* WS2812 wire order is GRB, MSB first. */
    uint8_t grb[3] = {c.g, c.r, c.b};
    rmt_transmit_config_t tx_config = {
        .loop_count = 0,
        .flags.eot_level = 0,
    };
    if (rmt_transmit(s_rmt_chan, s_rmt_encoder, grb, sizeof(grb),
                     &tx_config) == ESP_OK) {
        /* 24 bits at 800 kHz = 30 us; the idle-low gap until the next
         * tick (>20 ms) far exceeds the WS2812 reset time. */
        rmt_tx_wait_all_done(s_rmt_chan, pdMS_TO_TICKS(100));
    }
}

static rgb_t scale(rgb_t c, uint32_t num, uint32_t den)
{
    rgb_t out = {
        (uint8_t)(c.r * num / den),
        (uint8_t)(c.g * num / den),
        (uint8_t)(c.b * num / den),
    };
    return out;
}

/* Triangle-wave breathing scale, 40..255 over BREATHE_PERIOD_MS. */
static rgb_t breathe(rgb_t c, uint32_t now_ms)
{
    uint32_t t = now_ms % BREATHE_PERIOD_MS;
    uint32_t half = BREATHE_PERIOD_MS / 2;
    uint32_t tri = (t < half) ? t : (BREATHE_PERIOD_MS - t);
    uint32_t level = 40 + (215 * tri / half);
    return scale(c, level, 255);
}

static void led_task(void *arg)
{
    rgb_t shown = {1, 1, 1}; /* force first write */
    while (1) {
        TickType_t now = xTaskGetTickCount();
        uint32_t now_ms = now * portTICK_PERIOD_MS;

        led_phase_t phase = s_phase;
        if (phase != LED_PHASE_IDLE &&
            (now - s_phase_set_tick) > pdMS_TO_TICKS(PHASE_TIMEOUT_MS)) {
            s_phase = LED_PHASE_IDLE;
            phase = LED_PHASE_IDLE;
            lcd_status_set_phase(LED_PHASE_IDLE);
            ESP_LOGW(TAG, "phase timed out, back to idle");
        }

        rgb_t color;
        if ((int32_t)(s_traffic_until - now) > 0) {
            /* Traffic flash overlays everything, incl. phase color. */
            color = COLOR_TRAFFIC;
        } else if (phase == LED_PHASE_ERASE) {
            color = breathe(COLOR_ERASE, now_ms);
        } else if (phase == LED_PHASE_PROGRAM) {
            color = breathe(COLOR_PROGRAM, now_ms);
        } else if (phase == LED_PHASE_VERIFY) {
            color = breathe(COLOR_VERIFY, now_ms);
        } else if (!s_link_connected) {
            color = (now_ms % LINK_BLINK_PERIOD_MS) < LINK_BLINK_ON_MS
                        ? COLOR_LINK
                        : COLOR_OFF;
        } else {
            color = COLOR_OFF;
        }

        if (color.r != shown.r || color.g != shown.g || color.b != shown.b) {
            led_write(color);
            shown = color;
        }
        vTaskDelay(pdMS_TO_TICKS(LED_TICK_MS));
    }
}

void led_status_init(void)
{
    rmt_tx_channel_config_t chan_config = {
        .gpio_num = LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000, /* 0.1 us tick */
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
    };
    if (rmt_new_tx_channel(&chan_config, &s_rmt_chan) != ESP_OK) {
        ESP_LOGW(TAG, "RMT channel init failed, LED disabled");
        s_rmt_chan = NULL;
        return;
    }

    /* WS2812: bit0 = 0.3 us high + 0.9 us low,
     *         bit1 = 0.9 us high + 0.3 us low. */
    rmt_bytes_encoder_config_t enc_config = {
        .bit0 = {.duration0 = 3, .level0 = 1, .duration1 = 9, .level1 = 0},
        .bit1 = {.duration0 = 9, .level0 = 1, .duration1 = 3, .level1 = 0},
        .flags.msb_first = 1,
    };
    if (rmt_new_bytes_encoder(&enc_config, &s_rmt_encoder) != ESP_OK ||
        rmt_enable(s_rmt_chan) != ESP_OK) {
        ESP_LOGW(TAG, "RMT encoder/enable failed, LED disabled");
        s_rmt_chan = NULL;
        s_rmt_encoder = NULL;
        return;
    }

    led_write(COLOR_OFF);
    xTaskCreate(led_task, "led_status", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "WS2812 status LED on GPIO%d", LED_GPIO);
}

void led_status_set_phase(led_phase_t phase)
{
    if (phase > LED_PHASE_VERIFY) {
        phase = LED_PHASE_IDLE;
    }
    if (phase == LED_PHASE_ERASE && s_phase != LED_PHASE_ERASE) {
        /* New flashing run: UART counts restart from zero so the
         * LCD shows this image's output size. */
        uart_bridge_reset_counts();
    }
    s_phase = phase;
    s_phase_set_tick = xTaskGetTickCount();
    lcd_status_set_phase(phase);
    if (phase == LED_PHASE_IDLE) {
        lcd_status_set_progress(-1);
    }
}

void led_status_traffic_pulse(void)
{
    TickType_t now = xTaskGetTickCount();
    if ((now - s_traffic_last) < pdMS_TO_TICKS(TRAFFIC_THROTTLE_MS)) {
        return; /* merge bursts */
    }
    s_traffic_last = now;
    s_traffic_until = now + pdMS_TO_TICKS(TRAFFIC_FLASH_MS);
}

void led_status_set_link_state(bool connected)
{
    s_link_connected = connected;
    lcd_status_set_link_state(connected);
}

#else /* no onboard WS2812 on this target */

void led_status_init(void) {}
void led_status_set_phase(led_phase_t phase) { (void)phase; }
void led_status_traffic_pulse(void) {}
void led_status_set_link_state(bool connected) { (void)connected; }

#endif
