#ifndef __LED_STATUS_H__
#define __LED_STATUS_H__

#include <stdbool.h>
#include <stdint.h>

/*
 * Onboard WS2812 RGB LED (KSDIY ESP32S3 SP, GPIO38) status indication.
 *
 *   phase erase   : red breathing
 *   phase program : yellow breathing
 *   phase verify  : blue breathing
 *   traffic       : cyan short flash, overlaid on the phase color
 *   idle + MicroLink connected     : off
 *   idle + MicroLink not connected : purple slow blink
 *
 * Priority: phase color > traffic flash > link state > off
 * (traffic flash overlays the phase color while active).
 * A non-idle phase auto-expires to idle after 30 s without refresh,
 * so a host that disconnects mid-flash cannot leave the LED stuck.
 *
 * The board cannot tell erase/program/verify apart on SWD; the host
 * announces the phase via elaphureLink vendor command type 0x04
 * (see components/elaphureLink/elaphureLink_protocol.h).
 */

typedef enum {
    LED_PHASE_IDLE = 0,
    LED_PHASE_ERASE = 1,
    LED_PHASE_PROGRAM = 2,
    LED_PHASE_VERIFY = 3,
} led_phase_t;

/* Start the LED task. Call once from app_main. No-op on targets
 * without the onboard WS2812 (anything but ESP32-S3). */
void led_status_init(void);

/* Set the flashing phase (host-announced). Refreshes the 30 s
 * auto-expire timer for non-idle phases. */
void led_status_set_phase(led_phase_t phase);

/* Note DAP / UART-bridge traffic: cyan flash for ~40 ms.
 * Internally throttled (calls within 90 ms are merged, so the phase
 * color remains visible between flashes), safe to call per packet
 * from any task. */
void led_status_traffic_pulse(void);

/* MicroLink link state: true only when CONNECTED to the tailnet. */
void led_status_set_link_state(bool connected);

#endif /* __LED_STATUS_H__ */
