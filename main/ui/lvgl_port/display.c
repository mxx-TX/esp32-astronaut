#include "ui/lvgl_port/display.h"
#include "bsp/board.h"
#include "bsp/lcd.h"
#include "bsp/touch.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "ui.display";
static lv_display_t *s_disp = NULL;

esp_err_t ui_display_init(void)
{
    const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    esp_err_t ret = lvgl_port_init(&lvgl_cfg);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "lvgl port init fail: 0x%x", ret); return ret; }

    const uint16_t w = BSP_BOARD_LCD_WIDTH;
    const uint16_t h = BSP_BOARD_LCD_HEIGHT;
    esp_lcd_panel_io_handle_t io = bsp_lcd_io();
    esp_lcd_panel_handle_t panel = bsp_lcd_panel();
    esp_lcd_touch_handle_t touch_dev = bsp_touch_handle();

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
       .panel_handle = panel,
        .buffer_size = w * 12,
       .double_buffer = false,
        .hres = w,
        .vres = h,
        .monochrome = false,
        .rotation = { .swap_xy = false, .mirror_x = false, .mirror_y = false },
#if LVGL_VERSION_MAJOR >= 9
        .color_format = LV_COLOR_FORMAT_RGB565,
#endif
        .flags = { .swap_bytes = true, .buff_dma = true },
    };

    s_disp = lvgl_port_add_disp(&disp_cfg);
    if (s_disp == NULL) { ESP_LOGE(TAG, "lvgl add disp fail"); return ESP_FAIL; }

    if (touch_dev) {
        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = s_disp,
            .handle = touch_dev,
        };
        lv_indev_t *indev = lvgl_port_add_touch(&touch_cfg);
        if (indev == NULL) { ESP_LOGW(TAG, "lvgl add touch fail (continue)"); }
    }

    ESP_LOGI(TAG, "LVGL port init ok, %ux%u", w, h);
    return ESP_OK;
}

esp_err_t ui_display_set_backlight(uint8_t pct)
{
    return bsp_lcd_set_backlight(pct);
}

