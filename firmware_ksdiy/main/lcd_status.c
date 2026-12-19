#include "main/lcd_status.h"

#include "sdkconfig.h"

#if defined(CONFIG_IDF_TARGET_ESP32S3)

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "microlink.h"
#include "main/lcd_font.h"
#include "main/lcd_font_big.h"
#include "main/uart_bridge.h"

static const char *TAG = "LCD_STATUS";

/* KSDIY ESP32S3 SP silkscreen: DC IO9, CS IO10, CLK IO12,
 * MOSI IO11, BLK IO46. No RST line is routed to the panel. */
#define LCD_PIN_DC   9
#define LCD_PIN_CS   10
#define LCD_PIN_CLK  12
#define LCD_PIN_MOSI 11
#define LCD_PIN_BLK  46

#define LCD_H_RES    240
#define LCD_V_RES    240
#define LCD_X_OFFSET 0
#define LCD_Y_OFFSET 0
#define LCD_PCLK_HZ  (40 * 1000 * 1000)

/* Framebuffer is little-endian uint16 and SPI sends the low byte
 * first, so the panel must be told data_endian=LITTLE (RAMCTL);
 * with BIG every color is byte-swapped (verified from photos:
 * BG purple, FG green, LINK blue). Invert ON is this IPS
 * panel's normal polarity, not an extra inversion. */
#define RGB565(r, g, b) \
    ((uint16_t)(((r) & 0xF8) << 8 | ((g) & 0xFC) << 3 | (b) >> 3))
#define COLOR_BG      RGB565(0x10, 0x14, 0x1C)
#define COLOR_FG      RGB565(0xE8, 0xEC, 0xF2)
#define COLOR_DIM     RGB565(0x8A, 0x94, 0xA6)
#define COLOR_ERASE   RGB565(0xFF, 0x00, 0x00) /* LED red */
#define COLOR_PROGRAM RGB565(0xFF, 0xBF, 0x00) /* LED yellow */
#define COLOR_VERIFY  RGB565(0x00, 0x00, 0xFF) /* LED blue */
#define COLOR_LINK    RGB565(0x30, 0xC0, 0x60)
#define COLOR_WAIT    RGB565(0xA0, 0x50, 0xC0)

static esp_lcd_panel_handle_t s_panel = NULL;
static uint16_t *s_fb = NULL;
static volatile led_phase_t s_phase = LED_PHASE_IDLE;
static volatile bool s_link_connected = false;
static volatile bool s_dirty = true;
static volatile int s_progress = -1;
static microlink_t *s_ml = NULL;
static char s_device_name[32] = "-";

static void fb_fill(uint16_t color)
{
    for (int i = 0; i < LCD_H_RES * LCD_V_RES; i++) {
        s_fb[i] = color;
    }
}

static void fb_rect(int x, int y, int w, int h, uint16_t color)
{
    for (int yy = y; yy < y + h && yy < LCD_V_RES; yy++) {
        for (int xx = x; xx < x + w && xx < LCD_H_RES; xx++) {
            if (xx >= 0 && yy >= 0) {
                s_fb[yy * LCD_H_RES + xx] = color;
            }
        }
    }
}

static void fb_text(int x, int y, const char *str, uint16_t color, int scale)
{
    for (const char *p = str; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 32 || c > 126) {
            c = '?';
        }
        const uint16_t *glyph = lcd_font[c - 32];
        for (int row = 0; row < LCD_FONT_H; row++) {
            for (int col = 0; col < LCD_FONT_W; col++) {
                if (glyph[row] & (1u << (15 - col))) {
                    fb_rect(x + col * scale, y + row * scale,
                            scale, scale, color);
                }
            }
        }
        x += LCD_FONT_W * scale;
    }
}

static void fb_text_centered(int y, const char *str, uint16_t color)
{
    int w = (int)strlen(str) * LCD_FONT_W;
    fb_text((LCD_H_RES - w) / 2, y, str, color, 1);
}

static void fb_text_big_centered(int y, const char *str, uint16_t color)
{
    int w = (int)strlen(str) * LCD_FONT_BIG_W;
    int x = (LCD_H_RES - w) / 2;
    for (const char *p = str; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 32 || c > 126) {
            c = '?';
        }
        const uint16_t *glyph = lcd_font_big[c - 32];
        for (int row = 0; row < LCD_FONT_BIG_H; row++) {
            for (int col = 0; col < LCD_FONT_BIG_W; col++) {
                if (glyph[row] & (1u << (15 - col))) {
                    fb_rect(x + col, y + row, 1, 1, color);
                }
            }
        }
        x += LCD_FONT_BIG_W;
    }
}

static void render(void)
{
    static const char *phase_name[] = {"IDLE", "ERASE", "PROGRAM", "VERIFY"};
    static const uint16_t phase_color[] = {
        COLOR_DIM, COLOR_ERASE, COLOR_PROGRAM, COLOR_VERIFY};
    char line[40];

    led_phase_t phase = s_phase;
    if (phase > LED_PHASE_VERIFY) {
        phase = LED_PHASE_IDLE;
    }

    fb_fill(COLOR_BG);

    /* NTP date/time (Asia/Taipei), "--" until first sync. */
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    if (tm_now.tm_year > 120) {
        strftime(line, sizeof(line), "%Y-%m-%d %H:%M:%S", &tm_now);
    } else {
        snprintf(line, sizeof(line), "----/--/-- --:--:--");
    }
    fb_text_centered(8, line, COLOR_FG);
    fb_text_big_centered(30, s_device_name, COLOR_FG);

    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip_info = {0};
    if (sta && esp_netif_get_ip_info(sta, &ip_info) == ESP_OK &&
        ip_info.ip.addr != 0) {
        snprintf(line, sizeof(line), "WIFI " IPSTR, IP2STR(&ip_info.ip));
    } else {
        snprintf(line, sizeof(line), "WIFI -");
    }
    fb_text_centered(58, line, COLOR_FG);

    uint32_t vpn_ip = s_ml ? microlink_get_vpn_ip(s_ml) : 0;
    if (vpn_ip != 0) {
        char ip_str[16];
        microlink_ip_to_str(vpn_ip, ip_str);
        snprintf(line, sizeof(line), "TAIL %s", ip_str);
    } else {
        snprintf(line, sizeof(line), "TAIL -");
    }
    fb_text_centered(80, line, COLOR_FG);

    int64_t up_s = esp_timer_get_time() / 1000000;
    snprintf(line, sizeof(line), "UP %lldd %02lld:%02lld:%02lld",
             (long long)(up_s / 86400), (long long)(up_s / 3600 % 24),
             (long long)(up_s / 60 % 60), (long long)(up_s % 60));
    fb_text_centered(102, line, COLOR_DIM);

    if (s_progress < 0) {
        uint32_t uart_rx = 0, uart_tx = 0;
        uart_bridge_get_counts(&uart_rx, &uart_tx);
        snprintf(line, sizeof(line), "UART RX %lu TX %lu",
                 (unsigned long)uart_rx, (unsigned long)uart_tx);
        fb_text_centered(124, line, COLOR_DIM);
    }

    /* Flashing progress bar (host-announced percent). */
    if (s_progress >= 0) {
        int pct = s_progress > 100 ? 100 : s_progress;
        snprintf(line, sizeof(line), "FLASH %d%%", pct);
        fb_text_centered(LCD_V_RES - 108, line, COLOR_FG);
        fb_rect(16, LCD_V_RES - 90, LCD_H_RES - 32, 10, COLOR_DIM);
        fb_rect(16, LCD_V_RES - 90, (LCD_H_RES - 32) * pct / 100, 10,
                phase_color[phase]);
    }

    /* Status blocks pinned to the bottom. */
    fb_rect(16, LCD_V_RES - 76, LCD_H_RES - 32, 32, phase_color[phase]);
    snprintf(line, sizeof(line), "PHASE %s", phase_name[phase]);
    fb_text(24, LCD_V_RES - 68, line, COLOR_FG, 1);

    fb_rect(16, LCD_V_RES - 40, LCD_H_RES - 32, 32,
            s_link_connected ? COLOR_LINK : COLOR_WAIT);
    fb_text(24, LCD_V_RES - 32,
            s_link_connected ? "LINK CONNECTED" : "LINK WAITING",
            COLOR_FG, 1);

    /* Framebuffer lives in PSRAM, which SPI DMA cannot read; esp_lcd
     * copies through an internal priv buffer sized to the transfer,
     * so a full-frame draw fails to allocate. Send 20-row strips. */
    for (int y = 0; y < LCD_V_RES; y += 20) {
        int rows = (LCD_V_RES - y > 20) ? 20 : LCD_V_RES - y;
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_H_RES, y + rows,
                                  s_fb + y * LCD_H_RES);
    }
}

static void lcd_task(void *arg)
{
    (void)arg;
    while (1) {
        /* 1 s tick keeps clock/uptime current; state changes
         * set s_dirty for an immediate redraw. */
        s_dirty = false;
        render();
        for (int i = 0; i < 10 && !s_dirty; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

void lcd_status_init(void)
{
    gpio_config_t blk = {
        .pin_bit_mask = 1ULL << LCD_PIN_BLK,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&blk);
    gpio_set_level(LCD_PIN_BLK, 1);

    spi_bus_config_t bus = {
        .sclk_io_num = LCD_PIN_CLK,
        .mosi_io_num = LCD_PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * LCD_V_RES * 2,
    };
    /* SPI3: the DAP engine owns SPI2 (GPSPI2) directly. */
    if (spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGW(TAG, "SPI3 init failed, LCD disabled");
        return;
    }

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = LCD_PIN_DC,
        .cs_gpio_num = LCD_PIN_CS,
        .pclk_hz = LCD_PCLK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST,
                                 &io_config, &io) != ESP_OK) {
        ESP_LOGW(TAG, "panel IO init failed, LCD disabled");
        return;
    }

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = -1, /* not routed; software reset */
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE,
        .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_st7789(io, &panel_config, &s_panel) != ESP_OK) {
        ESP_LOGW(TAG, "ST7789 init failed, LCD disabled");
        s_panel = NULL;
        return;
    }

    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true); /* IPS panel */
    esp_lcd_panel_set_gap(s_panel, LCD_X_OFFSET, LCD_Y_OFFSET);
    esp_lcd_panel_disp_on_off(s_panel, true);

    s_fb = heap_caps_malloc(LCD_H_RES * LCD_V_RES * sizeof(uint16_t),
                            MALLOC_CAP_SPIRAM);
    if (!s_fb) {
        ESP_LOGW(TAG, "framebuffer alloc failed, LCD disabled");
        s_panel = NULL;
        return;
    }

    /* NTP for the clock line; SNTP retries until Wi-Fi is up. */
    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_config_t sntp_config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        2, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com"));
    if (esp_netif_sntp_init(&sntp_config) == ESP_OK) {
        esp_netif_sntp_start();
    } else {
        ESP_LOGW(TAG, "SNTP init failed, clock will stay unsynced");
    }

    xTaskCreate(lcd_task, "lcd_status", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "ST7789 status LCD on SPI3 (CLK=%d MOSI=%d CS=%d DC=%d)",
             LCD_PIN_CLK, LCD_PIN_MOSI, LCD_PIN_CS, LCD_PIN_DC);
}

void lcd_status_set_phase(led_phase_t phase)
{
    if (phase != s_phase) {
        s_phase = phase;
        s_dirty = true;
    }
}

void lcd_status_set_link_state(bool connected)
{
    if (connected != s_link_connected) {
        s_link_connected = connected;
        s_dirty = true;
    }
}

void lcd_status_set_progress(int percent)
{
    if (percent != s_progress) {
        s_progress = percent;
        s_dirty = true;
    }
}

void lcd_status_set_microlink(microlink_t *ml, const char *device_name)
{
    s_ml = ml;
    if (device_name) {
        strlcpy(s_device_name, device_name, sizeof(s_device_name));
    }
    s_dirty = true;
}

#else /* no ST7789 on this target */

void lcd_status_init(void) {}
void lcd_status_set_phase(led_phase_t phase) { (void)phase; }
void lcd_status_set_link_state(bool connected) { (void)connected; }
void lcd_status_set_progress(int percent)
{
    if (percent != s_progress) {
        s_progress = percent;
        s_dirty = true;
    }
}

void lcd_status_set_progress(int percent) { (void)percent; }
void lcd_status_set_microlink(microlink_t *ml, const char *device_name)
{
    (void)ml;
    (void)device_name;
}

#endif
