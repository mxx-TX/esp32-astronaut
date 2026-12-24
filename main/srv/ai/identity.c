#include "srv/ai/identity.h"
#include "srv/storage/storage.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define IDENTITY_NVS_KEY "ai_device_uuid"

static const char *TAG = "srv.ai.identity";
static char s_uuid[37];
static char s_mac[18];
static bool s_ready;

static bool uuid_valid(const char *uuid, size_t len)
{
    if (len != sizeof(s_uuid) || uuid == NULL) {
        return false;
    }
    for (size_t i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (uuid[i] != '-') {
                return false;
            }
        } else if (!((uuid[i] >= '0' && uuid[i] <= '9') ||
                     (uuid[i] >= 'a' && uuid[i] <= 'f'))) {
            return false;
        }
    }
    return uuid[36] == '\0';
}

static void generate_uuid(char *out, size_t len)
{
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    bytes[6] = (uint8_t)((bytes[6] & 0x0f) | 0x40);
    bytes[8] = (uint8_t)((bytes[8] & 0x3f) | 0x80);
    snprintf(out, len,
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
        "%02x%02x%02x%02x%02x%02x",
        bytes[0], bytes[1], bytes[2], bytes[3],
        bytes[4], bytes[5], bytes[6], bytes[7],
        bytes[8], bytes[9], bytes[10], bytes[11],
        bytes[12], bytes[13], bytes[14], bytes[15]);
}

esp_err_t srv_ai_identity_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    size_t len = sizeof(s_uuid);
    esp_err_t ret = srv_storage_nvs_get_str(IDENTITY_NVS_KEY, s_uuid, &len);
    if (ret != ESP_OK || !uuid_valid(s_uuid, len)) {
        generate_uuid(s_uuid, sizeof(s_uuid));
        ret = srv_storage_nvs_set_str(IDENTITY_NVS_KEY, s_uuid);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "store device UUID failed: %s", esp_err_to_name(ret));
            return ret;
        }
        ESP_LOGI(TAG, "generated device UUID: %s", s_uuid);
    }

    uint8_t mac[6] = {0};
    ret = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "read STA MAC failed: %s", esp_err_to_name(ret));
        return ret;
    }
    snprintf(s_mac, sizeof(s_mac), "%02x:%02x:%02x:%02x:%02x:%02x",
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    s_ready = true;
    return ESP_OK;
}

const char *srv_ai_identity_get_uuid(void)
{
    if (!s_ready) {
        (void)srv_ai_identity_init();
    }
    return s_uuid;
}

const char *srv_ai_identity_get_mac(void)
{
    if (!s_ready) {
        (void)srv_ai_identity_init();
    }
    return s_mac;
}
