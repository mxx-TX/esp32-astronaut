#ifndef MAIN_BSP_LCD_H
#define MAIN_BSP_LCD_H

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

esp_err_t bsp_lcd_init(void);
esp_err_t bsp_lcd_deinit(void);
esp_err_t bsp_lcd_set_backlight(uint8_t percent);
esp_lcd_panel_io_handle_t bsp_lcd_io(void);
esp_lcd_panel_handle_t bsp_lcd_panel(void);

#endif
