idf_component_register(SRCS "main.c" "led/led.c" "camera/camera.c" "lcd.c" "ui.c" "wifi_app.c" "time_app.c" "net_cancel.c" "text_sanitize.c" "ai_client.c" "ai_app.c" "ai_settings.c" "tool_app.c" "timer_app.c" "weather_app.c" "audio_app.c" "deepseek_voice.c" "deepseek_ocr.c" "deepseek_vision.c" "file_upload.c" "ota_app.c" "ota_cloud.c" "voice_assistant.c" "font_cjk_16.c"
                    INCLUDE_DIRS "." "led" "camera"
                    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_psram esp_http_client esp_http_server esp-tls mbedtls spiffs lwip esp_driver_gpio esp_driver_i2s app_update
                    EMBED_TXTFILES "certs/globalsign_r3.pem")
