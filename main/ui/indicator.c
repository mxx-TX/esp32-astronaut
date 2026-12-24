#include "ui/indicator.h"
#include "bsp/board.h"
#include "led_indicator.h"
#include "led_indicator_blink_default.h"
#include "led_indicator_gpio.h"
#include "srv/event/event.h"

static led_indicator_handle_t s_led;
static void on_deep_sleep(srv_event_id_t id, void *data, void *ctx);

esp_err_t ui_indicator_init(void)
{
    const led_indicator_config_t cfg = {
        .blink_lists = default_led_indicator_blink_lists,
        .blink_list_num = BLINK_MAX,
    };
    const led_indicator_gpio_config_t gpio = {
        .is_active_level_high = true,
        .gpio_num = BSP_BOARD_LED_GPIO,
    };
    esp_err_t ret = led_indicator_new_gpio_device(&cfg, &gpio, &s_led);
    if (ret == ESP_OK) {
        ret = led_indicator_set_on_off(s_led, false);
    }
    if (ret == ESP_OK) {
        ret = srv_event_subscribe(
            SRV_EVENT_PM_DEEP_SLEEP, on_deep_sleep, NULL);
    }
    return ret;
}

esp_err_t ui_indicator_set(ui_indicator_mode_t mode)
{
    if (s_led == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    switch (mode) {
    case UI_INDICATOR_OFF:
        led_indicator_stop(s_led, BLINK_CONNECTING);
        led_indicator_stop(s_led, BLINK_RECONNECTING);
        return led_indicator_set_on_off(s_led, false);
    case UI_INDICATOR_ON:
        return led_indicator_set_on_off(s_led, true);
    case UI_INDICATOR_SLOW:
        return led_indicator_start(s_led, BLINK_CONNECTING);
    case UI_INDICATOR_FAST:
        return led_indicator_start(s_led, BLINK_RECONNECTING);
    case UI_INDICATOR_BREATHE:
        return led_indicator_start(s_led, BLINK_PROVISIONING);
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

static void on_deep_sleep(srv_event_id_t id, void *data, void *ctx)
{
    (void)id;
    (void)data;
    (void)ctx;
    (void)ui_indicator_set(UI_INDICATOR_OFF);
}

