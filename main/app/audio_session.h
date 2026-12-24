#ifndef APP_PIPELINE_H
#define APP_PIPELINE_H
#include "esp_err.h"
esp_err_t app_audio_session_init(void);
esp_err_t app_audio_session_deinit(void);
esp_err_t app_audio_session_start_wake_word(void);
esp_err_t app_audio_session_start_listen(void);
esp_err_t app_audio_session_send_audio(const uint8_t *data, size_t len);
#endif
