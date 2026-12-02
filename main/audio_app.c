#include "audio_app.h"

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/i2s_pdm.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "ui.h"

static const char *TAG = "audio";

#define AUDIO_SAMPLE_RATE      16000
#define RECORD_MAX_SAMPLES     160000
#define RECORD_BUF_BYTES       (RECORD_MAX_SAMPLES * 2)
#define BEEP_SAMPLES           8000
#define TONE_MAX_SAMPLES       8000

#define MIC_CLK_GPIO           GPIO_NUM_40
#define MIC_DATA_GPIO          GPIO_NUM_39
#define AMP_BCLK_GPIO          GPIO_NUM_19
#define AMP_LRCLK_GPIO         GPIO_NUM_20
#define AMP_DIN_GPIO           GPIO_NUM_38

#define AUDIO_NVS_NAMESPACE    "audio_cfg"
#define AUDIO_NVS_KEY_VOLUME   "vol"

static i2s_chan_handle_t s_rx = NULL;
static i2s_chan_handle_t s_tx = NULL;

static volatile bool s_ready = false;
static volatile bool s_busy = false;
static volatile bool s_playing = false;
static volatile bool s_stop_playback = false;
static volatile bool s_recording = false;
static volatile uint32_t s_record_samples = 0;
static int16_t *s_record_buf = NULL;
static SemaphoreHandle_t s_record_done = NULL;

static uint32_t s_tx_rate = AUDIO_SAMPLE_RATE;
static int s_volume = 60;

static int16_t apply_volume(int16_t sample)
{
    int32_t v = (int32_t)sample * s_volume / 100;
    if (v > 32767) {
        v = 32767;
    }
    if (v < -32768) {
        v = -32768;
    }
    return (int16_t)v;
}

static esp_err_t write_all(const void *data, size_t len)
{
    const uint8_t *p = data;

    while (len > 0) {
        size_t written = 0;
        esp_err_t err = i2s_channel_write(s_tx, p, len, &written, 1000);
        if (err != ESP_OK) {
            return err;
        }
        if (written == 0) {
            return ESP_ERR_TIMEOUT;
        }
        p += written;
        len -= written;
    }

    return ESP_OK;
}

static void load_volume(void)
{
    nvs_handle_t handle;
    if (nvs_open(AUDIO_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }

    uint8_t value = 60;
    if (nvs_get_u8(handle, AUDIO_NVS_KEY_VOLUME, &value) == ESP_OK) {
        if (value > 100) {
            value = 100;
        }
        s_volume = value;
    }
    nvs_close(handle);
}

void audio_app_set_volume(int volume)
{
    if (volume < 0) {
        volume = 0;
    }
    if (volume > 100) {
        volume = 100;
    }
    s_volume = volume;
}

int audio_app_get_volume(void)
{
    return s_volume;
}

void audio_app_save_volume(void)
{
    nvs_handle_t handle;
    if (nvs_open(AUDIO_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }

    nvs_set_u8(handle, AUDIO_NVS_KEY_VOLUME, (uint8_t)s_volume);
    nvs_commit(handle);
    nvs_close(handle);
}

void audio_app_stop(void)
{
    s_stop_playback = true;
}

static void play_tone(void)
{
    s_stop_playback = false;

    int16_t buf[512 * 2];
    int i = 0;
    while (i <= TONE_MAX_SAMPLES - 1 && !s_stop_playback) {
        int chunk = TONE_MAX_SAMPLES - i;
        if (i <= TONE_MAX_SAMPLES - 513) {
            chunk = 512;
        }
        if (chunk > 512) {
            chunk = 512;
        }

        for (int j = 0; j < chunk; j++) {
            float t = (float)(i + j);
            float phase = t * (2.0f * (float)M_PI * 1000.0f) / (float)AUDIO_SAMPLE_RATE;
            int16_t sample = (int16_t)(sinf(phase) * 5000.0f);
            sample = apply_volume(sample);
            buf[j * 2] = sample;
            buf[j * 2 + 1] = sample;
        }

        write_all(buf, (size_t)chunk * 4);
        i += chunk;
    }
}

static void audio_test_task(void *arg)
{
    (void)arg;

    int16_t *buf = heap_caps_malloc(96000, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        ui_audio_status("内存不足，测试失败");
        s_busy = false;
        vTaskDelete(NULL);
        return;
    }

    ui_audio_status("播放测试音...");
    audio_app_set_tx_rate(16000);
    i2s_channel_enable(s_tx);
    play_tone();
    i2s_channel_disable(s_tx);

    ui_audio_status("请说话，录音 3 秒...");
    i2s_channel_enable(s_rx);

    size_t total = 0;
    while (total < 96000) {
        size_t want = 96000 - total;
        if (want > 512) {
            want = 512;
        }
        size_t bytes = 0;
        esp_err_t err = i2s_channel_read(s_rx, (uint8_t *)buf + total, want, &bytes, 1000);
        if (err != ESP_OK || bytes == 0) {
            ESP_LOGW(TAG, "read stopped after %u bytes: %s\n",
                     (unsigned)total, esp_err_to_name(err));
            break;
        }
        total += bytes;
    }
    i2s_channel_disable(s_rx);

    size_t samples = total / 2;
    if (samples < 800) {
        ui_audio_status("录音数据太少，请检查麦克风连接");
        free(buf);
        s_busy = false;
        vTaskDelete(NULL);
        return;
    }

    int16_t peak = 0;
    for (size_t i = 0; i < samples; i++) {
        int16_t v = buf[i];
        if (v < 0) {
            v = (int16_t)-v;
        }
        if (v > peak) {
            peak = v;
        }
    }
    ESP_LOGI(TAG, "recorded %u samples, peak=%d\n", (unsigned)samples, peak);

    ui_audio_status("回放中...");
    audio_app_set_tx_rate(16000);
    s_stop_playback = false;
    i2s_channel_enable(s_tx);

    size_t done = 0;
    while (done < samples && !s_stop_playback) {
        size_t chunk = samples - done;
        if (chunk > 256) {
            chunk = 256;
        }

        int16_t out[256 * 2];
        for (size_t j = 0; j < chunk; j++) {
            int16_t v = apply_volume(buf[done + j]);
            out[j * 2] = v;
            out[j * 2 + 1] = v;
        }
        write_all(out, chunk * 4);
        done += chunk;
    }

    i2s_channel_disable(s_tx);

    if (s_stop_playback) {
        ui_audio_status("已取消");
    } else {
        ui_audio_status("测试完成");
    }

    free(buf);
    s_busy = false;
    vTaskDelete(NULL);
}

void audio_app_beep(void)
{
    int16_t *buf = heap_caps_malloc(BEEP_SAMPLES * sizeof(int16_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return;
    }

    for (int i = 0; i < BEEP_SAMPLES; i++) {
        float phase = (float)i * (2.0f * (float)M_PI * 1000.0f) / (float)AUDIO_SAMPLE_RATE;
        buf[i] = (int16_t)(sinf(phase) * 5000.0f);
    }

    audio_app_play_mono(buf, BEEP_SAMPLES);
    free(buf);
}

static void record_task(void *arg)
{
    (void)arg;

    while (s_recording && s_record_samples < RECORD_MAX_SAMPLES) {
        size_t remaining = (RECORD_MAX_SAMPLES - s_record_samples) * 2;
        size_t want = remaining < 2048 ? remaining : 2048;
        size_t bytes_read = 0;

        esp_err_t err = i2s_channel_read(s_rx,
                                         (uint8_t *)s_record_buf + s_record_samples * 2,
                                         want, &bytes_read, 100);
        if (err == ESP_OK && bytes_read > 0) {
            s_record_samples += bytes_read / 2;
        }
    }

    i2s_channel_disable(s_rx);
    s_recording = false;
    xSemaphoreGive(s_record_done);
    vTaskDelete(NULL);
}

bool audio_app_record_start(void)
{
    if (!s_ready || s_busy || s_playing || s_recording) {
        return false;
    }

    s_record_buf = heap_caps_malloc(RECORD_BUF_BYTES,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_record_buf == NULL) {
        return false;
    }

    s_record_samples = 0;
    s_recording = true;
    xSemaphoreTake(s_record_done, 0);

    i2s_channel_disable(s_rx);
    i2s_channel_enable(s_rx);

    BaseType_t ret = xTaskCreatePinnedToCore(record_task, "audio_rec", 4096,
                                             NULL, 5, NULL, tskNO_AFFINITY);
    if (ret != pdPASS) {
        s_recording = false;
        i2s_channel_disable(s_rx);
        free(s_record_buf);
        s_record_buf = NULL;
        return false;
    }

    return true;
}

int16_t *audio_app_record_stop(size_t *samples)
{
    if (samples != NULL) {
        *samples = 0;
    }

    if (s_record_buf == NULL) {
        return NULL;
    }

    s_recording = false;
    xSemaphoreTake(s_record_done, pdMS_TO_TICKS(200));

    int16_t *buf = s_record_buf;
    s_record_buf = NULL;
    if (samples != NULL) {
        *samples = s_record_samples;
    }
    s_record_samples = 0;

    return buf;
}

void audio_app_set_tx_rate(uint32_t sample_rate)
{
    if (!s_ready || sample_rate == s_tx_rate) {
        return;
    }

    i2s_channel_disable(s_tx);

    i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    esp_err_t err = i2s_channel_reconfig_std_clock(s_tx, &clk_cfg);
    if (err == ESP_OK) {
        s_tx_rate = sample_rate;
    } else {
        ESP_LOGW(TAG, "reconfig TX rate %u failed: %s\n",
                 (unsigned)sample_rate, esp_err_to_name(err));
    }
}

bool audio_app_stream_begin(uint32_t sample_rate)
{
    if (!s_ready || s_busy || s_recording) {
        return false;
    }

    audio_app_set_tx_rate(sample_rate);
    s_stop_playback = false;
    s_playing = true;
    i2s_channel_enable(s_tx);

    return true;
}

bool audio_app_stream_write(const int16_t *pcm, size_t samples)
{
    if (!s_playing || pcm == NULL || samples == 0) {
        return false;
    }

    size_t done = 0;
    while (done < samples) {
        size_t chunk = samples - done;
        if (chunk > 256) {
            chunk = 256;
        }

        int16_t out[256 * 2];
        for (size_t i = 0; i < chunk; i++) {
            int16_t v = apply_volume(pcm[done + i]);
            out[i * 2] = v;
            out[i * 2 + 1] = v;
        }

        if (write_all(out, chunk * 4) != ESP_OK) {
            return false;
        }

        done += chunk;
    }

    return !s_stop_playback;
}

void audio_app_stream_end(void)
{
    if (s_playing) {
        i2s_channel_disable(s_tx);
        s_playing = false;
    }
}

bool audio_app_play_mono_rate(const int16_t *pcm, size_t samples, uint32_t sample_rate)
{
    if (pcm == NULL || samples == 0) {
        return false;
    }
    if (!audio_app_stream_begin(sample_rate)) {
        return false;
    }

    bool ok = audio_app_stream_write(pcm, samples);
    audio_app_stream_end();
    return ok;
}

bool audio_app_play_mono(const int16_t *pcm, size_t samples)
{
    return audio_app_play_mono_rate(pcm, samples, AUDIO_SAMPLE_RATE);
}

void audio_app_init(void)
{
    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&rx_chan_cfg, NULL, &s_rx));

    i2s_pdm_rx_config_t pdm_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                   I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .clk = MIC_CLK_GPIO,
            .din = MIC_DATA_GPIO,
            .invert_flags = {
                .clk_inv = false,
            },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_pdm_rx_mode(s_rx, &pdm_cfg));

    i2s_chan_config_t tx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&tx_chan_cfg, &s_tx, NULL));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = AMP_BCLK_GPIO,
            .ws = AMP_LRCLK_GPIO,
            .dout = AMP_DIN_GPIO,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_tx, &std_cfg));

    s_record_done = xSemaphoreCreateBinary();
    assert(s_record_done);

    load_volume();
    s_ready = true;

    ESP_LOGI(TAG, "I2S ready: mic CLK=%d DATA=%d, amp BCLK=%d LRCLK=%d DIN=%d\n",
             MIC_CLK_GPIO, MIC_DATA_GPIO, AMP_BCLK_GPIO, AMP_LRCLK_GPIO, AMP_DIN_GPIO);
}

bool audio_app_start_test(void)
{
    if (!s_ready || s_busy || s_playing || s_recording) {
        return false;
    }

    s_busy = true;

    BaseType_t ret = xTaskCreatePinnedToCore(audio_test_task, "audio_test", 6144,
                                             NULL, 5, NULL, tskNO_AFFINITY);
    if (ret != pdPASS) {
        s_busy = false;
        return false;
    }

    return true;
}
