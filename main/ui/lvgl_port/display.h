#ifndef MAIN_UI_LVGL_PORT_DISPLAY_H
#define MAIN_UI_LVGL_PORT_DISPLAY_H
#include "esp_err.h"
#include <stdint.h>

esp_err_t ui_display_init(void);
esp_err_t ui_display_set_backlight(uint8_t pct);
#endif
