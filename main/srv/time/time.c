#include "srv/time/time.h"
#include "srv/event/event.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include <time.h>

static const char *TAG = "srv.time";
static bool s_synced = false;

void srv_time_format_time(char *buf, size_t len)
{
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    strftime(buf, len, "%H:%M", t);
}

void srv_time_format_date(char *buf, size_t len)
{
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    strftime(buf, len, "%Y/%m/%d", t);
}

void srv_time_format_weekday(char *buf, size_t len)
{
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    strftime(buf, len, "%A", t);
}

bool srv_time_is_synced(void)
{
    return s_synced;
}

static void time_sync_cb(struct timeval *tv)
{
    (void)tv;
    s_synced = true;
    ESP_LOGI(TAG, "NTP time synced");
}

static void on_network_up(srv_event_id_t id, void *data, void *ctx)
{
    (void)id;
    (void)data;
    (void)ctx;
    esp_err_t ret = esp_netif_sntp_start();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SNTP start failed: %s", esp_err_to_name(ret));
    }
}

esp_err_t srv_time_init(void)
{
    setenv("TZ", "CST-8", 1);
    tzset();

    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    config.sync_cb = time_sync_cb;
    config.start = false;
    esp_err_t ret = esp_netif_sntp_init(&config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SNTP init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    return srv_event_subscribe(SRV_EVENT_NETWORK_UP, on_network_up, NULL);
}

esp_err_t srv_time_start(void)
{
    return ESP_OK;
}
