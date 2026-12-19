#ifndef _UART_BRIDGE_H_
#define _UART_BRIDGE_H_


void uart_bridge_init();
void uart_bridge_task(void *arg);
void uart_bridge_close();
#include <stdint.h>
/* Cumulative bridge byte counts since boot: RX = target -> TCP,
 * TX = TCP -> target. */
void uart_bridge_get_counts(uint32_t *rx_bytes, uint32_t *tx_bytes);
void uart_bridge_reset_counts(void);


#endif