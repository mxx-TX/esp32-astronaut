#ifndef MAIN_SRV_AI_AI_H
#define MAIN_SRV_AI_AI_H

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    SRV_AI_TEXT_STT,
    SRV_AI_TEXT_LLM,
    SRV_AI_TEXT_TTS,
} srv_ai_text_source_t;

typedef void (*srv_ai_text_cb_t)(srv_ai_text_source_t source,
                                 const char *text, void *ctx);
typedef void (*srv_ai_state_cb_t)(bool speaking, void *ctx);
typedef enum {
    SRV_AI_ERROR_NONE = 0,
    SRV_AI_ERROR_CONNECTION,
    SRV_AI_ERROR_DISCONNECTED,
    SRV_AI_ERROR_HANDSHAKE_TIMEOUT,
    SRV_AI_ERROR_UNSUPPORTED_PARAMS,
    SRV_AI_ERROR_PROTOCOL,
} srv_ai_error_t;
typedef void (*srv_ai_error_cb_t)(srv_ai_error_t error,
                                  const char *message, void *ctx);

typedef struct {
    srv_ai_text_cb_t text;
    srv_ai_state_cb_t state;
    srv_ai_error_cb_t error;
} srv_ai_callbacks_t;

esp_err_t srv_ai_init(const srv_ai_callbacks_t *callbacks, void *ctx);
esp_err_t srv_ai_deinit(void);
esp_err_t srv_ai_prepare(void);
esp_err_t srv_ai_start_session(void);
esp_err_t srv_ai_begin_listening(void);
esp_err_t srv_ai_stop_session(void);
esp_err_t srv_ai_stop_listening(void);
void srv_ai_clear_active_session(void);
esp_err_t srv_ai_abort_speaking(const char *reason);
bool srv_ai_is_session_active(void);
bool srv_ai_is_speaking(void);

/* Feed mono signed 16-bit PCM at 16 kHz. Audio is framed internally for Opus. */
esp_err_t srv_ai_send_pcm(const void *pcm, size_t len);

esp_err_t srv_ai_set_endpoint(const char *url, const char *token);
esp_err_t srv_ai_clear_endpoint(void);

#endif
