#ifndef __WIFI_APP_H__
#define __WIFI_APP_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_wifi.h"

// Maximum number of APs returned by wifi_app_scan().
#define WIFI_APP_MAX_SCAN_RESULTS 20

typedef struct {
    bool connected;
    char ssid[33];
    char ip[16];
    int rssi;
} wifi_app_status_t;

void wifi_app_init(void);

// Credentials are persisted in NVS.
esp_err_t wifi_app_save_credentials(const char *ssid, const char *password);
esp_err_t wifi_app_load_credentials(char *ssid, size_t ssid_size,
                                    char *password, size_t password_size);
esp_err_t wifi_app_forget_credentials(void);

int wifi_app_scan(wifi_ap_record_t *out, int max_count);
esp_err_t wifi_app_connect(const char *ssid, const char *password, uint32_t timeout_ms);
bool wifi_app_is_connected(void);
void wifi_app_get_status(wifi_app_status_t *status);

#endif
