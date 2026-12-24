#ifndef SVC_TIME_H
#define SVC_TIME_H
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

void srv_time_format_time(char *buf, size_t len);
void srv_time_format_date(char *buf, size_t len);
void srv_time_format_weekday(char *buf, size_t len);
bool srv_time_is_synced(void);

esp_err_t srv_time_init(void);
esp_err_t srv_time_start(void);

#endif
