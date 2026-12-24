#ifndef MAIN_BSP_TOUCH_H
#define MAIN_BSP_TOUCH_H

#include "esp_err.h"
#include "esp_lcd_touch.h"
#include <stdint.h>

esp_err_t bsp_touch_init(void);
esp_err_t bsp_touch_deinit(void);
esp_lcd_touch_handle_t bsp_touch_handle(void);

#endif
