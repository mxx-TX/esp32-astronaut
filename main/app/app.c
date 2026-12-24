#include "app/app.h"
#include "app/audio_session.h"
#include "app/state_machine.h"
#include "app/system_policy.h"
#include "bsp/audio.h"
#include "bsp/board.h"
#include "bsp/lcd.h"
#include "bsp/sdcard.h"
#include "bsp/touch.h"
#include "srv/audio/audio.h"
#include "srv/ai/activation.h"
#include "srv/ai/identity.h"
#include "srv/event/event.h"
#include "srv/http/http.h"
#include "srv/network/wifi.h"
#include "srv/power/power.h"
#include "srv/storage/storage.h"
#include "srv/time/time.h"
#include "srv/ota/ota.h"
#include "ui/indicator.h"
#include "ui/lvgl_port/display.h"
#include "ui/ui.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "app";
static bool s_wifi_connected_shown;
static bool s_wifi_ever_connected;
static bool s_wifi_disconnect_shown;

static void on_wifi_view_event(srv_event_id_t id, void *data, void *ctx);
static void on_ai_view_event(srv_event_id_t id, void *data, void *ctx);

static void log_heap(const char *stage)
{
    ESP_LOGI(TAG,
        "%s: internal=%u/%u, psram=%u/%u, dma=%u/%u",
        stage,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
}

static esp_err_t subscribe_network_view_events(void)
{
    esp_err_t ret = srv_event_subscribe(
        SRV_EVENT_NETWORK_UP, on_wifi_view_event, NULL);
    if (ret == ESP_OK) {
        ret = srv_event_subscribe(
            SRV_EVENT_NETWORK_DOWN, on_wifi_view_event, NULL);
    }
    if (ret == ESP_OK) {
        ret = srv_event_subscribe(
            SRV_EVENT_WIFI_PROV_STARTED, on_wifi_view_event, NULL);
    }
    if (ret == ESP_OK) {
        ret = srv_event_subscribe(
            SRV_EVENT_WIFI_PROV_STOPPED, on_wifi_view_event, NULL);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "network view event subscribe: %s",
            esp_err_to_name(ret));
    }
    return ret;
}

static esp_err_t subscribe_ai_view_events(void)
{
    esp_err_t ret = srv_event_subscribe(
        SRV_EVENT_AI_ACTIVATION_REQUIRED, on_ai_view_event, NULL);
    if (ret == ESP_OK) {
        ret = srv_event_subscribe(
            SRV_EVENT_AI_SERVICE_READY, on_ai_view_event, NULL);
    }
    if (ret == ESP_OK) {
        ret = srv_event_subscribe(
            SRV_EVENT_AI_SERVICE_ERROR, on_ai_view_event, NULL);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AI view event subscribe: %s", esp_err_to_name(ret));
    }
    return ret;
}

static void on_wifi_view_event(srv_event_id_t id, void *data, void *ctx)
{
    (void)data; (void)ctx;
    if (id == SRV_EVENT_NETWORK_UP) {
        s_wifi_ever_connected = true;
        s_wifi_disconnect_shown = false;
        if (!s_wifi_connected_shown) {
            char ip[16] = "unknown";
            if (srv_wifi_get_ip(ip, sizeof(ip)) != ESP_OK) {
                strlcpy(ip, "unknown", sizeof(ip));
            }
            char text[32];
            snprintf(text, sizeof(text), "WiFi connected\n%s", ip);
            (void)ui_show_message(text, 2000);
            s_wifi_connected_shown = true;
        }
    } else if (id == SRV_EVENT_NETWORK_DOWN) {
        if (s_wifi_ever_connected && !s_wifi_disconnect_shown) {
            (void)ui_show_message("WiFi disconnected", 2000);
            s_wifi_disconnect_shown = true;
        }
    } else if (id == SRV_EVENT_WIFI_PROV_STARTED) {
        (void)ui_show_provisioning(srv_wifi_get_prov_service_name(),
            srv_wifi_get_prov_pop());
    } else if (id == SRV_EVENT_WIFI_PROV_STOPPED) {
        (void)ui_hide_message();
    }
}

static void on_ai_view_event(srv_event_id_t id, void *data, void *ctx)
{
    (void)data;
    (void)ctx;
    if (id == SRV_EVENT_AI_ACTIVATION_REQUIRED) {
        char code[32] = {0};
        if (srv_ai_activation_get_code(code, sizeof(code)) == ESP_OK) {
            char text[64];
            snprintf(text, sizeof(text), "小智激活码\n%s", code);
            (void)ui_show_message(text, 0);
        }
    } else if (id == SRV_EVENT_AI_SERVICE_READY) {
        (void)ui_hide_message();
    } else if (id == SRV_EVENT_AI_SERVICE_ERROR) {
        char message[96] = {0};
        (void)srv_ai_activation_get_message(message, sizeof(message));
        if (message[0] != '\0') {
            (void)ui_show_message(message, 5000);
        }
    }
}

static esp_err_t init_nvs(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ret = nvs_flash_erase();
        if (ret == ESP_OK) { ret = nvs_flash_init(); }
    }
    return ret;
}

static esp_err_t app_init(void)
{
    esp_err_t ret = init_nvs();
    if (ret != ESP_OK) { return ret; }
    ret = srv_event_init();
    if (ret != ESP_OK) { return ret; }
    ret = bsp_board_init();
    if (ret != ESP_OK) { return ret; }

    ret = bsp_lcd_init();
    if (ret != ESP_OK) { return ret; }
    ret = bsp_touch_init();
    if (ret != ESP_OK) { ESP_LOGW(TAG, "touch disabled: %s", esp_err_to_name(ret)); }
    ret = bsp_audio_init();
    if (ret != ESP_OK) { ESP_LOGW(TAG, "audio disabled: %s", esp_err_to_name(ret)); }
    ret = bsp_sdcard_init();
    if (ret != ESP_OK) { ESP_LOGW(TAG, "SD card disabled: %s", esp_err_to_name(ret)); }
    log_heap("after bsp");

    ret = srv_storage_init();
    if (ret != ESP_OK) { return ret; }
    ret = srv_ai_identity_init();
    if (ret != ESP_OK) { return ret; }
    ret = ui_display_init();
    if (ret != ESP_OK) { return ret; }
    ret = ui_indicator_init();
    if (ret != ESP_OK) { return ret; }
    ret = srv_audio_init();
    if (ret != ESP_OK) { return ret; }
    ret = srv_wifi_init();
    if (ret != ESP_OK) { return ret; }
    log_heap("after wifi init");
    ret = srv_http_init();
    if (ret != ESP_OK) { return ret; }
    ret = srv_ota_init();
    if (ret != ESP_OK) { return ret; }
    ret = srv_time_init();
    if (ret != ESP_OK) { return ret; }
    ret = srv_power_init();
    if (ret != ESP_OK) { return ret; }
    ret = app_state_machine_init();
    if (ret != ESP_OK) { return ret; }
    ret = srv_ai_activation_init();
    if (ret != ESP_OK) { return ret; }

    ret = subscribe_network_view_events();
    if (ret != ESP_OK) { return ret; }
    ret = subscribe_ai_view_events();
    if (ret != ESP_OK) { return ret; }
    log_heap("before ui start");

    return app_system_init();
}

static esp_err_t app_start(void)
{
    esp_err_t ret = ui_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ui start: %s", esp_err_to_name(ret));
        return ret;
    }
    log_heap("after ui start");
    ret = srv_power_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "power start: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = srv_time_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "time start: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = app_audio_session_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "audio session init: %s", esp_err_to_name(ret));
        return ret;
    }
    log_heap("after audio session");
    ret = srv_wifi_start();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "network start: %s", esp_err_to_name(ret));
    }
    ret = srv_ai_activation_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AI activation start: %s", esp_err_to_name(ret));
        return ret;
    }
    log_heap("after services start");
    (void)app_state_machine_post_event(APP_EVT_BOOT_DONE);
    return ESP_OK;
}

void app_run(void)
{
    esp_err_t ret = app_init();
    if (ret == ESP_OK) { ret = app_start(); }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "startup failed: %s", esp_err_to_name(ret));
        log_heap("after failure");
    }
    ESP_LOGI(TAG, "application %s", ret == ESP_OK ? "ready" : "stopped");
    for (;;) { vTaskDelay(pdMS_TO_TICKS(1000)); }
}
