#include "net_cancel.h"

#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "esp_http_client.h"

#define NET_CANCEL_HANDLES 4

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_cancel = false;
static esp_http_client_handle_t s_handles[NET_CANCEL_HANDLES];

void net_cancel_reset(void)
{
    portENTER_CRITICAL(&s_mux);
    s_cancel = false;
    for (int i = 0; i < NET_CANCEL_HANDLES; i++) {
        s_handles[i] = NULL;
    }
    portEXIT_CRITICAL(&s_mux);
}

void net_cancel_request(void)
{
    esp_http_client_handle_t handles[NET_CANCEL_HANDLES];

    portENTER_CRITICAL(&s_mux);
    s_cancel = true;
    for (int i = 0; i < NET_CANCEL_HANDLES; i++) {
        handles[i] = s_handles[i];
    }
    portEXIT_CRITICAL(&s_mux);

    // Cancel outside the critical section: the HTTP client takes locks.
    for (int i = 0; i < NET_CANCEL_HANDLES; i++) {
        if (handles[i] != NULL) {
            esp_http_client_cancel_request(handles[i]);
        }
    }
}

bool net_cancel_requested(void)
{
    return s_cancel;
}

void net_cancel_set_handle(esp_http_client_handle_t client)
{
    if (client == NULL) {
        return;
    }

    bool cancel_now;

    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < NET_CANCEL_HANDLES; i++) {
        if (s_handles[i] == NULL) {
            s_handles[i] = client;
            break;
        }
    }
    cancel_now = s_cancel;
    portEXIT_CRITICAL(&s_mux);

    if (cancel_now) {
        esp_http_client_cancel_request(client);
    }
}

void net_cancel_clear_handle(esp_http_client_handle_t client)
{
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < NET_CANCEL_HANDLES; i++) {
        if (s_handles[i] == client) {
            s_handles[i] = NULL;
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
}
