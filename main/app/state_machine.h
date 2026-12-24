#ifndef MAIN_APP_STATE_MACHINE_H
#define MAIN_APP_STATE_MACHINE_H

#include "app/contracts/app_events.h"
#include "esp_err.h"

typedef enum {
    APP_STATE_BOOT,
    APP_STATE_IDLE,
    APP_STATE_LISTENING,
    APP_STATE_THINKING,
    APP_STATE_SPEAKING,
} app_state_t;

esp_err_t app_state_machine_init(void);
esp_err_t app_state_machine_stop(void);
app_state_t app_state_machine_get_state(void);
esp_err_t app_state_machine_post_event(app_event_t event);

#endif
