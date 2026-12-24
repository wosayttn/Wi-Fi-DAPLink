#include "main/wifi_cli.h"
#include "main/wifi_handle.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "driver/uart.h"

#define WIFI_CLI_UART      UART_NUM_0
#define WIFI_CLI_LINE_MAX  192

/* Tokenize a command line into up to max_args tokens, supporting
 * single- and double-quoted arguments (for SSIDs/passwords with spaces). */
static int split_args(char *line, char *argv[], int max_args)
{
    int argc = 0;
    char *p = line;

    while (*p && argc < max_args) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        char quote = 0;
        if (*p == '"' || *p == '\'') {
            quote = *p++;
        }
        char *dst = p;
        argv[argc++] = dst;
        while (*p) {
            if (quote) {
                if (*p == '\\' && p[1] != '\0') {
                    p++;
                    *dst++ = *p++;
                    continue;
                }
                if (*p == quote) {
                    p++;
                    break;
                }
            } else {
                if (isspace((unsigned char)*p)) {
                    p++;
                    break;
                }
            }
            *dst++ = *p++;
        }
        *dst = '\0';
    }
    return argc;
}

static void handle_line(char *line)
{
    char *argv[6] = {0};
    int argc = split_args(line, argv, 6);
    if (argc == 0) {
        return;
    }

    if (strcmp(argv[0], "ping") == 0) {
        printf("OK pong\r\n");
        fflush(stdout);
        return;
    }

    if (strcmp(argv[0], "reboot") == 0) {
        printf("OK rebooting\r\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
        return;
    }

    if (strcmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0) {
        printf("OK commands: wifi set <ssid> [password] | wifi show | wifi clear | reboot | ping\r\n");
        fflush(stdout);
        return;
    }

    if (strcmp(argv[0], "wifi") == 0 && argc >= 2) {
        if (strcmp(argv[1], "set") == 0) {
            if (argc < 3 || argv[2][0] == '\0') {
                printf("ERR usage: wifi set <ssid> [password]\r\n");
                fflush(stdout);
                return;
            }
            const char *ssid = argv[2];
            const char *pass = (argc >= 4) ? argv[3] : "";
            if (strlen(ssid) > 32 || strlen(pass) > 64) {
                printf("ERR ssid max 32 chars, password max 64 chars\r\n");
                fflush(stdout);
                return;
            }
            esp_err_t err = dap_wifi_nvs_set(ssid, pass);
            if (err == ESP_OK) {
                printf("OK wifi saved ssid=%s pass=%s\r\n",
                       ssid, pass[0] ? "set" : "empty");
            } else {
                printf("ERR nvs save failed err=%d\r\n", (int)err);
            }
            fflush(stdout);
            return;
        }

        if (strcmp(argv[1], "show") == 0) {
            char ssid[33] = {0};
            char ip[24] = {0};
            bool has_pass = false;
            bool from_nvs = false;
            dap_wifi_get_status(ssid, sizeof(ssid), &has_pass, &from_nvs,
                                ip, sizeof(ip));
            printf("OK wifi source=%s ssid=%s pass=%s ip=%s\r\n",
                   from_nvs ? "nvs" : "default",
                   ssid[0] ? ssid : "(none)",
                   has_pass ? "set" : "empty",
                   ip[0] ? ip : "disconnected");
            fflush(stdout);
            return;
        }

        if (strcmp(argv[1], "clear") == 0) {
            esp_err_t err = dap_wifi_nvs_clear();
            if (err == ESP_OK) {
                printf("OK wifi cleared\r\n");
            } else {
                printf("ERR nvs clear failed err=%d\r\n", (int)err);
            }
            fflush(stdout);
            return;
        }
    }

    printf("ERR unknown command (try: help)\r\n");
    fflush(stdout);
}

static void wifi_cli_task(void *pvParameters)
{
    (void)pvParameters;

    if (!uart_is_driver_installed(WIFI_CLI_UART)) {
        uart_driver_install(WIFI_CLI_UART, 512, 0, 0, NULL, 0);
    }

    char line[WIFI_CLI_LINE_MAX];
    size_t pos = 0;

    for (;;) {
        uint8_t ch = 0;
        int n = uart_read_bytes(WIFI_CLI_UART, &ch, 1, pdMS_TO_TICKS(200));
        if (n <= 0) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (pos > 0) {
                line[pos] = '\0';
                handle_line(line);
                pos = 0;
            }
            continue;
        }
        if (ch == 0x08 || ch == 0x7F) {
            if (pos > 0) {
                pos--;
            }
            continue;
        }
        if (pos + 1 < sizeof(line) && ch >= 0x20 && ch < 0x7F) {
            line[pos++] = (char)ch;
        }
    }
}

void wifi_cli_start(void)
{
    xTaskCreate(wifi_cli_task, "wifi_cli", 3072, NULL, 3, NULL);
}
