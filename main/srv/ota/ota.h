#ifndef MAIN_SRV_OTA_H
#define MAIN_SRV_OTA_H
#include "esp_err.h"

esp_err_t srv_ota_start(const char *url);
esp_err_t srv_ota_rollback(void);
esp_err_t srv_ota_init(void);

#endif
