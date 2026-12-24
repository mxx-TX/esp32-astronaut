#ifndef SVC_AUDIO_H
#define SVC_AUDIO_H
#include "esp_err.h"
#include <stddef.h>
esp_err_t srv_audio_play(const uint8_t *data, size_t len, uint32_t timeout_ms);
esp_err_t srv_audio_record(uint8_t *buf, size_t len, uint32_t timeout_ms);
esp_err_t srv_audio_set_vol(int pct);

esp_err_t srv_audio_init(void);

#endif
