#include "srv/ota/ota.h"
#include "srv/http/http.h"
#include "srv/storage/storage.h"
#include "srv/event/event.h"
#include "srv/power/power.h"
#include "esp_log.h"
#include "esp_https_ota.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#ifndef CONFIG_SRV_OTA_VERSION_URL
#define CONFIG_SRV_OTA_VERSION_URL ""
#endif

static const char *TAG = "srv.ota";
static const char *NVS_KEY_LVER = "update_version";
static bool s_checking;

static int parse_version(const char *v)
{
    int a = 0, b = 0, c = 0;
    sscanf(v, "%d.%d.%d", &a, &b, &c);
    return a * 10000 + b * 100 + c;
}

esp_err_t srv_ota_start(const char *url)
{
    esp_http_client_config_t http_cfg = {
        .url = url,
        .timeout_ms = 10000,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t ota_cfg = { .http_config = &http_cfg };

    ESP_LOGI(TAG, "starting OTA from: %s", url);
    esp_err_t ret = esp_https_ota(&ota_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "OTA failed: 0x%x", ret);
        return ret;
    }
    ESP_LOGI(TAG, "OTA success, rebooting...");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

esp_err_t srv_ota_rollback(void)
{
    ESP_LOGW(TAG, "rollback to previous version");
    esp_ota_mark_app_invalid_rollback_and_reboot();
    return ESP_OK;
}

static void on_network_up(void)
{
    if (CONFIG_SRV_OTA_VERSION_URL[0] == '\0') {
        return;
    }

    char resp[512];
    size_t len = 0;

    esp_err_t ret = srv_http_download(
        CONFIG_SRV_OTA_VERSION_URL, (uint8_t *)resp, &len, sizeof(resp) - 1);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "check version fail: 0x%x", ret);
        return;
    }
    resp[len] = 0;

    const char *json = resp;
    while (*json == ' ' || *json == '\r' || *json == '\n' || *json == '\t') {
        json++;
    }
    if (*json != '{') {
        ESP_LOGD(TAG, "version endpoint returned non-JSON, skipped");
        return;
    }
    ESP_LOGD(TAG, "version response: %s", json);

    char *p = strstr((char *)json, "\"version\":\"");
    char *q = strstr((char *)json, "\"url\":\"");
    if (!p || !q) {
        ESP_LOGW(TAG, "bad version response");
        return;
    }

    p += 10;
    char *end = strchr(p, '"');
    if (!end) return;
    *end = 0;

    int new_ver = parse_version(p);
    if (new_ver == 0) { ESP_LOGW(TAG, "bad version: %s", p); return; }

    const esp_app_desc_t *app = esp_app_get_description();
    int cur_ver = parse_version(app->version);
    ESP_LOGI(TAG, "cur=%s(%d) new=%s(%d)", app->version, cur_ver, p, new_ver);

    char saved[16] = {0};
    size_t slen = sizeof(saved);
    srv_storage_nvs_get_str(NVS_KEY_LVER, saved, &slen);
    if (new_ver <= parse_version(saved)) { ESP_LOGI(TAG, "already updated"); return; }
    if (new_ver <= cur_ver) { ESP_LOGI(TAG, "no newer version"); return; }

    q += 6;
    end = strchr(q, '"');
    if (!end) return;
    *end = 0;

    ESP_LOGI(TAG, "new version %s found, start OTA...", p);
    ret = srv_ota_start(q);
    if (ret == ESP_OK) {
        srv_storage_nvs_set_str(NVS_KEY_LVER, p);
    } else {
        ESP_LOGE(TAG, "OTA failed: 0x%x", ret);
    }
}

static void ota_check_task(void *arg)
{
    (void)arg;
    (void)srv_power_busy_acquire(SRV_POWER_BUSY_OTA);
    on_network_up();
    srv_power_busy_release(SRV_POWER_BUSY_OTA);
    s_checking = false;
    vTaskDelete(NULL);
}

static void net_event_handler(srv_event_id_t id, void *data, void *ctx)
{
    (void)data; (void)ctx;
    if (id == SRV_EVENT_NETWORK_UP && !s_checking &&
        CONFIG_SRV_OTA_VERSION_URL[0] != '\0') {
        ESP_LOGI(TAG, "network up, check update...");
        s_checking = true;
        if (xTaskCreate(ota_check_task, "ota_check", 8192, NULL, 2, NULL) != pdPASS) {
            s_checking = false;
            ESP_LOGE(TAG, "cannot create OTA task");
        }
    }
}

esp_err_t srv_ota_init(void)
{
    esp_err_t ret = esp_ota_mark_app_valid_cancel_rollback();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) { return ret; }
    if (CONFIG_SRV_OTA_VERSION_URL[0] == '\0') {
        ESP_LOGI(TAG, "automatic firmware version check disabled");
        return ESP_OK;
    }
    return srv_event_subscribe(SRV_EVENT_NETWORK_UP, net_event_handler, NULL);
}

