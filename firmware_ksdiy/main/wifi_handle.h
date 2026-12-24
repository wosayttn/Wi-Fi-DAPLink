#ifndef _WIFI_HANDLE_H_
#define _WIFI_HANDLE_H_

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

void wifi_init(void);

/* NVS-backed Wi-Fi credentials (namespace "wifi_cfg", keys "ssid"/"pass").
 * Stored independently from MicroLink's NVS keys so app updates at 0x10000
 * preserve both Wi-Fi and Tailscale credentials. */
bool dap_wifi_nvs_get(char *ssid, size_t ssid_len, char *pass, size_t pass_len);
esp_err_t dap_wifi_nvs_set(const char *ssid, const char *pass);
esp_err_t dap_wifi_nvs_clear(void);
void dap_wifi_get_status(char *ssid_out, size_t ssid_len,
                         bool *has_pass_out, bool *from_nvs_out,
                         char *ip_out, size_t ip_len);

#endif
