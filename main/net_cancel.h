#ifndef __NET_CANCEL_H__
#define __NET_CANCEL_H__

#include <stdbool.h>
#include "esp_http_client.h"

// Cooperative cancellation shared by every HTTP request in the app.  A long
// request can be aborted from the UI thread by calling net_cancel_request().
void net_cancel_reset(void);
void net_cancel_request(void);
bool net_cancel_requested(void);

// Register / unregister the HTTP client that should be aborted.
void net_cancel_set_handle(esp_http_client_handle_t client);
void net_cancel_clear_handle(esp_http_client_handle_t client);

#endif
