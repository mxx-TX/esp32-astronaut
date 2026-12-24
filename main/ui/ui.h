#ifndef MAIN_UI_UI_H
#define MAIN_UI_UI_H

#include "esp_err.h"
#include <stdint.h>

esp_err_t ui_start(void);
esp_err_t ui_stop(void);
esp_err_t ui_show_message(const char *message, uint32_t timeout_ms);
esp_err_t ui_hide_message(void);
esp_err_t ui_show_qr(const char *service_name, const char *pop);

#endif
