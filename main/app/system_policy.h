#ifndef MAIN_APP_SYSTEM_POLICY_H
#define MAIN_APP_SYSTEM_POLICY_H

#include "esp_err.h"
#include "stdbool.h"

esp_err_t app_system_init(void);
bool app_system_resumed_from_sleep(void);

#endif
