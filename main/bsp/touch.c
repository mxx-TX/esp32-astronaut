#include "board.h"
#include "touch.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_log.h"

static const char *TAG = "bsp.touch";
static esp_lcd_touch_handle_t s_touch;
static esp_lcd_panel_io_handle_t s_io;

esp_err_t bsp_touch_init(void)

{
    if (s_touch != NULL) { return ESP_OK; }
    if (bsp_board_i2c() == NULL) { return ESP_ERR_INVALID_STATE; }

    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    io_cfg.dev_addr = BSP_BOARD_TOUCH_ADDR;
    io_cfg.scl_speed_hz = BSP_BOARD_I2C_SPEED_HZ;
    esp_err_t ret = esp_lcd_new_panel_io_i2c(bsp_board_i2c(), &io_cfg, &s_io);
    if (ret != ESP_OK) { return ret; }

    const esp_lcd_touch_config_t cfg = {
        .x_max = BSP_BOARD_LCD_WIDTH,
        .y_max = BSP_BOARD_LCD_HEIGHT,
        .rst_gpio_num = BSP_BOARD_TOUCH_RST_GPIO,
        .int_gpio_num = BSP_BOARD_TOUCH_INT_GPIO,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    ret = esp_lcd_touch_new_i2c_cst816s(s_io, &cfg, &s_touch);
    if (ret != ESP_OK) {
        esp_lcd_panel_io_del(s_io);
        s_io = NULL;
        ESP_LOGE(TAG, "CST816S init: %s", esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGI(TAG, "CST816S ready");
    return ESP_OK;
}

esp_lcd_touch_handle_t bsp_touch_handle(void)
{
    return s_touch;
}

esp_err_t bsp_touch_deinit(void)
{
    if (s_touch == NULL) { return ESP_OK; }
    esp_err_t ret = esp_lcd_touch_del(s_touch);
    s_touch = NULL;
    esp_err_t io_ret = esp_lcd_panel_io_del(s_io);
    s_io = NULL;
    return ret != ESP_OK ? ret : io_ret;
}


