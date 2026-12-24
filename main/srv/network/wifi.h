#ifndef MAIN_SRV_NETWORK_WIFI_H
#define MAIN_SRV_NETWORK_WIFI_H

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

esp_err_t srv_wifi_init(void);
esp_err_t srv_wifi_start(void);
esp_err_t srv_wifi_stop(void);
bool srv_wifi_is_connected(void);
esp_err_t srv_wifi_get_ip(char *out, size_t len);

const char *srv_wifi_get_prov_service_name(void);
const char *srv_wifi_get_prov_pop(void);
esp_err_t srv_wifi_reset_provisioning(void);

#endif
