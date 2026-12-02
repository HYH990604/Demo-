#include "wifi_app.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "wifi_app";

// Event group bits.
#define WIFI_CONNECTED_BIT      BIT0
#define WIFI_DISCONNECTED_BIT   BIT1
#define WIFI_ALL_BITS           (WIFI_CONNECTED_BIT | WIFI_DISCONNECTED_BIT)

#define WIFI_NVS_NAMESPACE      "wifi_cfg"
#define WIFI_NVS_KEY_SSID       "ssid"
#define WIFI_NVS_KEY_PASSWORD   "password"

static EventGroupHandle_t s_wifi_event_group = NULL;
static SemaphoreHandle_t s_connect_mutex = NULL;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static wifi_app_status_t s_status;

static void publish_status(void)
{
    portENTER_CRITICAL(&s_status_mux);
    s_status.connected = false;
    s_status.ip[0] = '\0';
    s_status.rssi = 0;
    portEXIT_CRITICAL(&s_status_mux);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        publish_status();
        xEventGroupSetBits(s_wifi_event_group, WIFI_DISCONNECTED_BIT);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        wifi_ap_record_t info;
        memset(&info, 0, sizeof(info));
        esp_err_t err = esp_wifi_sta_get_ap_info(&info);

        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        const uint8_t *ip = (const uint8_t *)&event->ip_info.ip;

        portENTER_CRITICAL(&s_status_mux);
        s_status.connected = true;
        snprintf(s_status.ip, sizeof(s_status.ip), "%d.%d.%d.%d",
                 ip[0], ip[1], ip[2], ip[3]);
        s_status.rssi = (err == ESP_OK) ? info.rssi : 0;
        portEXIT_CRITICAL(&s_status_mux);

        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

esp_err_t wifi_app_save_credentials(const char *ssid, const char *password)
{
    nvs_handle_t handle;

    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    // Avoid pointless flash wear when the credentials did not change.
    char old_ssid[33];
    char old_password[65];
    memset(old_ssid, 0, sizeof(old_ssid));
    memset(old_password, 0, sizeof(old_password));

    size_t len = sizeof(old_ssid);
    esp_err_t get_ssid = nvs_get_str(handle, WIFI_NVS_KEY_SSID, old_ssid, &len);
    if (get_ssid == ESP_OK) {
        len = sizeof(old_password);
        esp_err_t get_password = nvs_get_str(handle, WIFI_NVS_KEY_PASSWORD, old_password, &len);
        if (get_password == ESP_OK &&
            strcmp(old_ssid, ssid) == 0 &&
            strcmp(old_password, password) == 0) {
            nvs_close(handle);
            return ESP_OK;
        }
    }

    err = nvs_set_str(handle, WIFI_NVS_KEY_SSID, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, WIFI_NVS_KEY_PASSWORD, password);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "WiFi credentials saved for %s\n", ssid);
    } else {
        ESP_LOGE(TAG, "Failed to save WiFi credentials: %s\n", esp_err_to_name(err));
    }

    return err;
}

esp_err_t wifi_app_load_credentials(char *ssid, size_t ssid_size,
                                    char *password, size_t password_size)
{
    nvs_handle_t handle;

    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t len = ssid_size;
        err = nvs_get_str(handle, WIFI_NVS_KEY_SSID, ssid, &len);
        if (err == ESP_OK) {
            len = password_size;
            err = nvs_get_str(handle, WIFI_NVS_KEY_PASSWORD, password, &len);
        }
        nvs_close(handle);

        if (err != ESP_OK) {
            ssid[0] = '\0';
            password[0] = '\0';
        }
    }

    return err;
}

esp_err_t wifi_app_forget_credentials(void)
{
    nvs_handle_t handle;

    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        nvs_erase_key(handle, WIFI_NVS_KEY_SSID);
        nvs_erase_key(handle, WIFI_NVS_KEY_PASSWORD);
        err = nvs_commit(handle);
        nvs_close(handle);
    }

    return err;
}

static void wifi_auto_connect_task(void *arg)
{
    (void)arg;

    while (1) {
        if (!wifi_app_is_connected()) {
            char ssid[33];
            char password[65];

            if (wifi_app_load_credentials(ssid, sizeof(ssid),
                                          password, sizeof(password)) == ESP_OK) {
                ESP_LOGI(TAG, "Auto-connecting to saved network: %s\n", ssid);
                wifi_app_connect(ssid, password, 15000);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void wifi_app_init(void)
{
    s_wifi_event_group = xEventGroupCreate();
    s_connect_mutex = xSemaphoreCreateMutex();
    assert(s_wifi_event_group && s_connect_mutex);

    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    xTaskCreatePinnedToCore(wifi_auto_connect_task, "wifi_auto", 4096, NULL, 3,
                            NULL, tskNO_AFFINITY);
}

int wifi_app_scan(wifi_ap_record_t *out, int max_count)
{
    uint16_t ap_num = 0;

    if (esp_wifi_scan_start(NULL, true) != ESP_OK) {
        return 0;
    }

    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&ap_num));

    if (ap_num == 0) {
        return 0;
    }

    if (ap_num > max_count) {
        ap_num = max_count;
    }

    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_records(&ap_num, out));
    return ap_num;
}

esp_err_t wifi_app_connect(const char *ssid, const char *password, uint32_t timeout_ms)
{
    if (s_connect_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_connect_mutex, portMAX_DELAY);

    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, ssid, sizeof(wifi_cfg.sta.ssid) - 1);
    strncpy((char *)wifi_cfg.sta.password, password, sizeof(wifi_cfg.sta.password) - 1);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));

    portENTER_CRITICAL(&s_status_mux);
    strncpy(s_status.ssid, ssid, sizeof(s_status.ssid) - 1);
    s_status.ssid[sizeof(s_status.ssid) - 1] = '\0';
    portEXIT_CRITICAL(&s_status_mux);

    xEventGroupClearBits(s_wifi_event_group, WIFI_ALL_BITS);

    esp_wifi_start();

    ESP_LOGI(TAG, "Connecting to %s\n", ssid);

    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_connect failed: 0x%x\n", err);
        xSemaphoreGive(s_connect_mutex);
        return err;
    }

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group, WIFI_ALL_BITS,
                                           pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(timeout_ms));

    if (bits & WIFI_CONNECTED_BIT) {
        if (wifi_app_save_credentials(ssid, password) != ESP_OK) {
            ESP_LOGW(TAG, "Connected but could not save credentials\n");
        }
        ESP_LOGI(TAG, "Connected to %s\n", ssid);
        xSemaphoreGive(s_connect_mutex);
        return ESP_OK;
    }

    ESP_LOGW(TAG, "Failed to connect to %s\n", ssid);
    xSemaphoreGive(s_connect_mutex);
    return ESP_FAIL;
}

bool wifi_app_is_connected(void)
{
    portENTER_CRITICAL(&s_status_mux);
    bool connected = s_status.connected;
    portEXIT_CRITICAL(&s_status_mux);
    return connected;
}

void wifi_app_get_status(wifi_app_status_t *status)
{
    if (status == NULL) {
        return;
    }

    portENTER_CRITICAL(&s_status_mux);
    memcpy(status, &s_status, sizeof(s_status));
    portEXIT_CRITICAL(&s_status_mux);
}
