#ifndef MAIN_SRV_AI_ACTIVATION_H
#define MAIN_SRV_AI_ACTIVATION_H

#include "esp_err.h"
#include "srv/ai/ai.h"
#include <stddef.h>

typedef enum {
    SRV_AI_ACTIVATION_IDLE = 0,
    SRV_AI_ACTIVATION_WAITING_NETWORK,
    SRV_AI_ACTIVATION_REQUESTING,
    SRV_AI_ACTIVATION_REQUIRED,
    SRV_AI_ACTIVATION_READY,
    SRV_AI_ACTIVATION_ERROR,
} srv_ai_activation_state_t;

esp_err_t srv_ai_activation_init(void);
esp_err_t srv_ai_activation_start(void);
void srv_ai_activation_stop(void);
srv_ai_activation_state_t srv_ai_activation_get_state(void);
esp_err_t srv_ai_activation_get_code(char *out, size_t len);
esp_err_t srv_ai_activation_get_message(char *out, size_t len);
void srv_ai_activation_note_connection_failure(srv_ai_error_t error);

#endif
