#ifndef MAIN_BSP_AUDIO_H
#define MAIN_BSP_AUDIO_H

#include "esp_err.h"
#include "driver/i2s_std.h"
#include <stdbool.h>
#include <stddef.h>

typedef void (*bsp_audio_playback_cb_t)(
    const int16_t *pcm, size_t frames, void *ctx);

esp_err_t bsp_audio_init(void);
esp_err_t bsp_audio_deinit(void);
esp_err_t bsp_audio_set_volume(int vol_percent);
esp_err_t bsp_audio_set_mic_gain(int gain_db);
esp_err_t bsp_audio_set_mute(bool mute);

esp_err_t bsp_audio_write(const uint8_t *data, size_t len);
esp_err_t bsp_audio_read(uint8_t *data, size_t len);
void bsp_audio_set_playback_callback(bsp_audio_playback_cb_t callback, void *ctx);

#endif
