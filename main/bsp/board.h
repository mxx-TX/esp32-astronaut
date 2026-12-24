#ifndef MAIN_BSP_BSP_BOARD_H
#define MAIN_BSP_BSP_BOARD_H

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/sdmmc_host.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#define BSP_BOARD_LCD_SPI_HOST       SPI2_HOST
#define BSP_BOARD_LCD_MOSI_GPIO      46
#define BSP_BOARD_LCD_MISO_GPIO      13
#define BSP_BOARD_LCD_SCLK_GPIO      18
#define BSP_BOARD_LCD_QUADWP_GPIO    11
#define BSP_BOARD_LCD_QUADHD_GPIO    12
#define BSP_BOARD_LCD_DC_GPIO        45
#define BSP_BOARD_LCD_CS_GPIO        14
#define BSP_BOARD_LCD_RST_GPIO       3
#define BSP_BOARD_LCD_BL_GPIO        44
#define BSP_BOARD_POWER_CTRL_GPIO    9
#define BSP_BOARD_LCD_BL_TIMER       LEDC_TIMER_0
#define BSP_BOARD_LCD_BL_CHANNEL     LEDC_CHANNEL_0
#define BSP_BOARD_LCD_WIDTH          360
#define BSP_BOARD_LCD_HEIGHT         360
#define BSP_BOARD_LCD_SPI_HZ         (40 * 1000 * 1000)
#define BSP_BOARD_LCD_BL_PWM_HZ      5000

#define BSP_BOARD_I2C_PORT           I2C_NUM_0
#define BSP_BOARD_I2C_SCL_GPIO       1
#define BSP_BOARD_I2C_SDA_GPIO       2
#define BSP_BOARD_I2C_SPEED_HZ       100000

#define BSP_BOARD_TOUCH_ADDR         0x15
#define BSP_BOARD_TOUCH_INT_GPIO     10
#define BSP_BOARD_TOUCH_RST_GPIO     GPIO_NUM_NC    

#define BSP_BOARD_ES8311_ADDR        0x18
#define BSP_BOARD_ES7210_ADDR        0x40
#define BSP_BOARD_I2S_PORT           I2S_NUM_0
#define BSP_BOARD_I2S_MCLK_GPIO      42
#define BSP_BOARD_I2S_BCLK_GPIO      40
#define BSP_BOARD_I2S_WS_GPIO        39 
#define BSP_BOARD_I2S_DOUT_GPIO      41
#define BSP_BOARD_I2S_DIN_GPIO       15
#define BSP_BOARD_AUDIO_SAMPLE_RATE  16000
#define BSP_BOARD_PA_EN_GPIO         4

#define BSP_BOARD_SD_SLOT            SDMMC_HOST_SLOT_1  //​GPIO Matrix User's
#define BSP_BOARD_SD_CLK_GPIO        16
#define BSP_BOARD_SD_CMD_GPIO        38
#define BSP_BOARD_SD_D0_GPIO         17
#define BSP_BOARD_SD_MOUNT_POINT     "/sdcard"

#define BSP_BOARD_LED_GPIO           43

esp_err_t bsp_board_init(void);
esp_err_t bsp_board_deinit(void);
i2c_master_bus_handle_t bsp_board_i2c(void);
esp_err_t bsp_board_led_set(bool on);
esp_err_t bsp_board_led_toggle(void);

#endif
