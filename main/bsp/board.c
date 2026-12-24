#include "board.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "bsp.board";
static i2c_master_bus_handle_t s_i2c_bus;
static bool s_led_on;

/* 供电 I2C总线 led初始化 */
esp_err_t bsp_board_init(void)
{
    /* V1.0：GPIO9 是 POWER_CTRL，低电平保持系统供电。 */
    const gpio_config_t power_ctrl = {
        .pin_bit_mask = 1ULL << BSP_BOARD_POWER_CTRL_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t ret = gpio_config(&power_ctrl);
    if (ret != ESP_OK) { return ret; }
    ret = gpio_set_level(BSP_BOARD_POWER_CTRL_GPIO, 0);
    if (ret != ESP_OK) { return ret; }

    if (s_i2c_bus == NULL) {
        const i2c_master_bus_config_t cfg = {
            .i2c_port = BSP_BOARD_I2C_PORT,
            .sda_io_num = BSP_BOARD_I2C_SDA_GPIO,
            .scl_io_num = BSP_BOARD_I2C_SCL_GPIO,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = false,
        };
        
        ret = i2c_new_master_bus(&cfg, &s_i2c_bus);
        if (ret != ESP_OK) { return ret; }
    }

    const gpio_config_t led = {
        .pin_bit_mask = 1ULL << BSP_BOARD_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    ret = gpio_config(&led);
    if (ret == ESP_OK) { ret = bsp_board_led_set(false); }
    if (ret != ESP_OK) {
        (void)bsp_board_deinit();
        return ret;
    }
    ESP_LOGI(TAG, "board ready");
    return ESP_OK;
}

esp_err_t bsp_board_deinit(void)
{
    esp_err_t ret = ESP_OK;
    if (s_i2c_bus != NULL) {
        ret = i2c_del_master_bus(s_i2c_bus);
        if (ret == ESP_OK) { s_i2c_bus = NULL; }
    }
    return ret;
}

i2c_master_bus_handle_t bsp_board_i2c(void)
{
    return s_i2c_bus;
}

esp_err_t bsp_board_led_set(bool on)
{
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_BOARD_LED_GPIO, on), TAG, "LED set");   /* 日志是两行报错 ①TAG: 文件名+行数：fmt ②TAG: 错误类型 */
    s_led_on = on;
    return ESP_OK;
}

esp_err_t bsp_board_led_toggle(void)
{
    return bsp_board_led_set(!s_led_on);
}
