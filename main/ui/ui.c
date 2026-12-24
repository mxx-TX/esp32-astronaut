#include "ui/ui.h"
#include "ui/fonts/ui_font_ai_zh_16.h"
#include "ui/lvgl_port/display.h"
#include "ui/generated/ui.h"
#include "srv/event/event.h"
#include "srv/time/time.h"
#include "esp_lvgl_port.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    UI_ACTION_MESSAGE,
    UI_ACTION_HIDE,
    UI_ACTION_PROVISIONING,
    UI_ACTION_TIME,
    UI_ACTION_NETWORK_UP,
    UI_ACTION_NETWORK_DOWN,
    UI_ACTION_BACKLIGHT_IDLE,
    UI_ACTION_BACKLIGHT_SLEEP,
    UI_ACTION_BACKLIGHT_WAKE,
} ui_action_t;

typedef struct {
    ui_action_t action;
    uint32_t timeout_ms;
    char text[160];
} ui_message_t;

static QueueHandle_t s_queue;
static TaskHandle_t s_task;
static lv_obj_t *s_popup;
static lv_obj_t *s_qr_overlay;
static TickType_t s_popup_deadline;
static const char *TAG = "ui";

static esp_err_t enqueue(const ui_message_t *message)
{
    if (s_queue == NULL) { return ESP_ERR_INVALID_STATE; }
    return xQueueSend(s_queue, message, pdMS_TO_TICKS(50)) == pdPASS
        ? ESP_OK : ESP_ERR_TIMEOUT;
}

static void clear_qr_overlay(void)
{
    if (s_qr_overlay != NULL) {
        lv_obj_delete(s_qr_overlay);
        s_qr_overlay = NULL;
    }
}

static void on_power_event(srv_event_id_t id, void *data, void *ctx)
{
    (void)data; (void)ctx;
    ui_message_t message = {0};
    if (id == SRV_EVENT_PM_IDLE) { message.action = UI_ACTION_BACKLIGHT_IDLE; }
    else if (id == SRV_EVENT_PM_SLEEP || id == SRV_EVENT_PM_DEEP_SLEEP) {
        message.action = UI_ACTION_BACKLIGHT_SLEEP;
    } else if (id == SRV_EVENT_PM_WAKE) {
        message.action = UI_ACTION_BACKLIGHT_WAKE;
    } else {
        return;
    }
    enqueue(&message);
}


static void draw_message(const char *text)
{
    clear_qr_overlay();
    if (s_popup != NULL) { lv_obj_delete(s_popup); }
    s_popup = lv_label_create(lv_screen_active());
    lv_label_set_text(s_popup, text);
    lv_obj_set_width(s_popup, 320);
    lv_label_set_long_mode(s_popup, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_popup, &ui_font_ai_zh_16, 0);
    lv_obj_set_style_text_align(s_popup, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(s_popup, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_popup, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_popup, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_pad_all(s_popup, 10, 0);
    lv_obj_align(s_popup, LV_ALIGN_TOP_MID, 0, 50);
}

static void draw_qr_overlay(const char *payload)
{
    if (s_popup != NULL) {
        lv_obj_delete(s_popup);
        s_popup = NULL;
    }
    clear_qr_overlay();

    s_qr_overlay = lv_obj_create(lv_screen_active());
    lv_obj_remove_flag(s_qr_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_qr_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_qr_overlay, 260, 300);
    lv_obj_center(s_qr_overlay);
    lv_obj_set_style_bg_opa(s_qr_overlay, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_qr_overlay, 0, 0);
    lv_obj_set_style_pad_all(s_qr_overlay, 0, 0);

    lv_obj_t *qr = lv_qrcode_create(s_qr_overlay);
    lv_obj_remove_flag(qr, LV_OBJ_FLAG_CLICKABLE);
    lv_qrcode_set_size(qr, 200);
    lv_qrcode_set_dark_color(qr, lv_color_black());
    lv_qrcode_set_light_color(qr, lv_color_white());
    lv_obj_align(qr, LV_ALIGN_TOP_MID, 0, 22);
    lv_result_t res = lv_qrcode_update(qr, payload, strlen(payload));
    if (res != LV_RESULT_OK) {
        ESP_LOGE(TAG, "QR code generate failed: %d", (int)res);
    }

    lv_obj_t *hint = lv_label_create(s_qr_overlay);
    lv_label_set_text(hint, "Scan QR");
    lv_obj_set_style_text_color(hint, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void draw_time(void)
{
    char buf[64];
    srv_time_format_time(buf, sizeof(buf));
    lv_label_set_text(ui_HomeLabelTime, buf);
    srv_time_format_date(buf, sizeof(buf));
    lv_label_set_text(ui_HomeLabelData, buf);
    srv_time_format_weekday(buf, sizeof(buf));
    lv_label_set_text(ui_HomeLabelweekday, buf);
}

static void ui_task(void *arg)
{
    (void)arg;
    ui_message_t message;
    for (;;) {
        TickType_t wait = pdMS_TO_TICKS(1000);
        if (s_popup != NULL) {
            TickType_t now = xTaskGetTickCount();
            TickType_t remaining = s_popup_deadline > now ? s_popup_deadline - now : 0;
            if (remaining < wait) { wait = remaining; }
        }
        bool has_message = xQueueReceive(s_queue, &message, wait) == pdPASS;
        if (!lvgl_port_lock(portMAX_DELAY)) {
            ESP_LOGE(TAG, "LVGL lock failed");
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (has_message) {
            switch (message.action) {
            case UI_ACTION_MESSAGE:
                draw_message(message.text);
                s_popup_deadline = message.timeout_ms == 0
                    ? (TickType_t)-1
                    : xTaskGetTickCount() + pdMS_TO_TICKS(message.timeout_ms);
                break;
            case UI_ACTION_HIDE:
                if (s_popup != NULL) {
                    lv_obj_delete(s_popup);
                    s_popup = NULL;
                }
                clear_qr_overlay();
                break;
            case UI_ACTION_PROVISIONING:
                draw_qr_overlay(message.text);
                break;
            case UI_ACTION_TIME:
                draw_time();
                break;
            case UI_ACTION_NETWORK_UP:
                draw_message("WiFi connected");
                draw_time();
                break;
            case UI_ACTION_NETWORK_DOWN:
                draw_message("WiFi disconnected");
                break;
            case UI_ACTION_BACKLIGHT_IDLE:
                (void)ui_display_set_backlight(5);
                break;
            case UI_ACTION_BACKLIGHT_SLEEP:
                (void)ui_display_set_backlight(0);
                break;
            case UI_ACTION_BACKLIGHT_WAKE:
                (void)ui_display_set_backlight(100);
                break;
            default:
                break;
            }
        } else {
            if (s_popup != NULL && xTaskGetTickCount() >= s_popup_deadline) {
                lv_obj_delete(s_popup);
                s_popup = NULL;
            }
            draw_time();
        }
        lvgl_port_unlock();
    }
}

esp_err_t ui_start(void)
{
    if (s_task != NULL) { return ESP_OK; }
    s_queue = xQueueCreate(8, sizeof(ui_message_t));
    if (s_queue == NULL) { return ESP_ERR_NO_MEM; }

    if (!lvgl_port_lock(portMAX_DELAY)) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_TIMEOUT;
    }
    ui_init();
    lvgl_port_unlock();

    esp_err_t ret = srv_event_subscribe(SRV_EVENT_PM_IDLE, on_power_event, NULL);
    if (ret == ESP_OK) { ret = srv_event_subscribe(SRV_EVENT_PM_SLEEP, on_power_event, NULL); }
    if (ret == ESP_OK) { ret = srv_event_subscribe(SRV_EVENT_PM_DEEP_SLEEP, on_power_event, NULL); }
    if (ret == ESP_OK) { ret = srv_event_subscribe(SRV_EVENT_PM_WAKE, on_power_event, NULL); }
    if (ret != ESP_OK) {
        ESP_LOGE("ui", "power event subscribe failed: %s", esp_err_to_name(ret));
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ret;
    }
    if (xTaskCreatePinnedToCoreWithCaps(ui_task, "ui", 6144, NULL, 4,
            &s_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE("ui", "ui task create failed");
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ui_show_message(const char *message, uint32_t timeout_ms)
{
    if (message == NULL) { return ESP_ERR_INVALID_ARG; }
    ui_message_t command = {
        .action = UI_ACTION_MESSAGE,
        .timeout_ms = timeout_ms,
    };
    strlcpy(command.text, message, sizeof(command.text));
    return enqueue(&command);
}

esp_err_t ui_hide_message(void)
{
    const ui_message_t command = { .action = UI_ACTION_HIDE };
    return enqueue(&command);
}

esp_err_t ui_show_qr(const char *service_name, const char *pop)
{
    if (service_name == NULL || pop == NULL) { return ESP_ERR_INVALID_ARG; }
    ui_message_t command = { .action = UI_ACTION_PROVISIONING };
#if CONFIG_APP_PROV_TRANSPORT_SOFTAP
    snprintf(command.text, sizeof(command.text),
        "{\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\","
        "\"transport\":\"softap\"}",
        service_name, pop);
#else
    snprintf(command.text, sizeof(command.text),
        "{\"ver\":\"v1\",\"name\":\"%s\",\"transport\":\"ble\"}",
        service_name);
#endif
    ESP_LOGI(TAG, "provisioning QR payload: %s", command.text);
    return enqueue(&command);
}

esp_err_t ui_stop(void)
{
    if (s_task != NULL) {
        vTaskDeleteWithCaps(s_task);
        s_task = NULL;
    }
    srv_event_unsubscribe(SRV_EVENT_PM_IDLE, on_power_event);
    srv_event_unsubscribe(SRV_EVENT_PM_SLEEP, on_power_event);
    srv_event_unsubscribe(SRV_EVENT_PM_DEEP_SLEEP, on_power_event);
    srv_event_unsubscribe(SRV_EVENT_PM_WAKE, on_power_event);
    if (s_queue != NULL) {
        vQueueDelete(s_queue);
        s_queue = NULL;
    }
    return ESP_OK;
}
