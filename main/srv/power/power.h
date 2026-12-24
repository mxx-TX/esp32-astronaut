#ifndef MAIN_SRV_POWER_H
#define MAIN_SRV_POWER_H

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SRV_POWER_BUSY_AUDIO = 1U << 0,
    SRV_POWER_BUSY_AI_SESSION = 1U << 1,
    SRV_POWER_BUSY_OTA = 1U << 2,
} srv_power_busy_t;

esp_err_t srv_power_init(void);
esp_err_t srv_power_start(void);
void srv_power_activity(void);
void srv_power_request_deep_sleep(void);
esp_err_t srv_power_busy_acquire(srv_power_busy_t reason);
void srv_power_busy_release(srv_power_busy_t reason);
bool srv_power_is_sleeping(void);

#endif
