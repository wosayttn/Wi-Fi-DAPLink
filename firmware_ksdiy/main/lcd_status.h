#ifndef __LCD_STATUS_H__
#define __LCD_STATUS_H__

#include <stdbool.h>

#include "main/led_status.h"
struct microlink_s;
typedef struct microlink_s microlink_t;

/*
 * ST7789 status display on the KSDIY ESP32S3 SP board.
 *
 *   DC = GPIO9, CS = GPIO10, CLK = GPIO12, MOSI = GPIO11,
 *   BLK = GPIO46, RST not routed (software reset).
 *
 * The panel runs on SPI3 so it never contends with the DAP SPI
 * engine on SPI2. It mirrors the WS2812 status: flashing phase
 * and MicroLink link state.
 *
 * Panel geometry is a guess until verified on hardware: the
 * common ST7789 panel on boards like this is 240x320. If the
 * image is shifted or cropped, adjust LCD_H_RES / LCD_V_RES /
 * offsets in lcd_status.c (240x280 panels need a 20 px offset).
 */

/* Start the LCD task. Call once from app_main. */
void lcd_status_init(void);

/* Mirror of led_status_set_phase(). Safe from any task. */
void lcd_status_set_phase(led_phase_t phase);

/* Mirror of led_status_set_link_state(). Safe from any task. */
void lcd_status_set_link_state(bool connected);

/* Flashing progress 0..100 announced by the host (vendor command
 * EL_VENDOR_LED_PHASE payload byte 2). -1 hides the bar. */
void lcd_status_set_progress(int percent);

/* Hand over the MicroLink handle and device name so the LCD can
 * show the tailnet IP and name. Call once after microlink_init. */
void lcd_status_set_microlink(microlink_t *ml, const char *device_name);

#endif /* __LCD_STATUS_H__ */
