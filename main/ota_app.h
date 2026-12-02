#ifndef __OTA_APP_H__
#define __OTA_APP_H__

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_http_server.h"

/*
 * OTA support: the firmware image is uploaded from a browser to the built-in
 * web server and written into the inactive OTA slot, then the boot partition
 * is switched and the chip reboots.
 */

typedef void (*ota_app_progress_cb_t)(int percent);

/* Must be called once at boot, after NVS init. */
void ota_app_init(void);

/*
 * Marks the running image valid when it booted for the first time after an
 * OTA update.  Without this call the bootloader rolls back to the previous
 * image after a few seconds (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE).
 */
void ota_app_confirm_boot(void);

/* Version string of the running image, e.g. "1.0.0". */
const char *ota_app_version(void);

/* Label of the partition the firmware is running from ("ota_0" / "ota_1"). */
const char *ota_app_partition_name(void);

/* Registers /ota and /ota/upload on an already started httpd instance. */
esp_err_t ota_app_register_http(httpd_handle_t server);

void ota_app_set_progress_cb(ota_app_progress_cb_t cb);

bool ota_app_busy(void);

/* Low level streaming API, used by the upload handler. */
esp_err_t ota_app_begin(size_t image_size);
esp_err_t ota_app_write(const void *data, size_t len);
esp_err_t ota_app_end(void);
void ota_app_abort(void);
void ota_app_request_reboot(void);

#endif
