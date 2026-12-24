#ifndef _WIFI_CLI_H_
#define _WIFI_CLI_H_

/* Start lightweight UART0 console CLI task for NVS Wi-Fi provisioning.
 * Commands:
 *   wifi set <ssid> [password]
 *   wifi show
 *   wifi clear
 *   reboot
 *   ping
 *   help
 */
void wifi_cli_start(void);

#endif
