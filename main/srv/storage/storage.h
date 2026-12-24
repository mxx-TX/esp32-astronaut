#ifndef SVC_STORAGE_H
#define SVC_STORAGE_H
#include "esp_err.h"
#include <stddef.h>
#include <stdbool.h>
esp_err_t srv_storage_nvs_set_str(const char *key, const char *val);
esp_err_t srv_storage_nvs_get_str(const char *key, char *out, size_t *len);
esp_err_t srv_storage_sd_write(const char *path, const uint8_t *data, size_t len);
esp_err_t srv_storage_sd_read(const char *path, uint8_t *out, size_t *len, size_t max);
bool srv_storage_sd_exists(const char *path);

esp_err_t srv_storage_init(void);

#endif
