#include "srv/network/wifi.h"
#include "srv/event/event.h"
#include "srv/storage/storage.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network_provisioning/manager.h"
#if CONFIG_APP_PROV_TRANSPORT_SOFTAP
#include "network_provisioning/scheme_softap.h"
#else
#include "network_provisioning/scheme_ble.h"
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "srv.wifi";
static bool s_connected;
static bool s_provisioning;
static bool s_manager_ready;
static atomic_bool s_reconnect_pending;
static char s_service_name[16];
static char s_pop[10];
static int s_prov_retries;

#if !CONFIG_APP_PROV_TRANSPORT_SOFTAP
static uint8_t s_prov_service_uuid[] = {
    0xb4, 0xdf, 0x5a, 0x1c, 0x3f, 0x6b, 0xf4, 0xbf,
    0xea, 0x4a, 0x82, 0x03, 0x04, 0x90, 0x1a, 0x02,
};
#endif

static bool migrate_legacy_credentials(void)
{
    char ssid[33] = {0};
    char password[65] = {0};
    size_t ssid_len = sizeof(ssid);
    size_t password_len = sizeof(password);
    if (srv_storage_nvs_get_str("wifi_ssid", ssid, &ssid_len) != ESP_OK ||
        ssid[0] == '\0') {
        return false;
    }
    (void)srv_storage_nvs_get_str(
        "wifi_pass", password, &password_len);
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, password, sizeof(cfg.sta.password));
    if (esp_wifi_set_storage(WIFI_STORAGE_FLASH) != ESP_OK ||
        esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK) {
        ESP_LOGW(TAG, "legacy Wi-Fi credential migration failed");
        return false;
    }
    ESP_LOGI(TAG, "migrated legacy Wi-Fi credentials to official storage");
    return true;
}

static void make_provisioning_identity(void)
{
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        mac[3] = 1;
        mac[4] = 2;
        mac[5] = 3;
    }
    snprintf(s_service_name, sizeof(s_service_name), "PROV_%02X%02X%02X",
        mac[3], mac[4], mac[5]);
    snprintf(s_pop, sizeof(s_pop), "%02X%02X%02X%02X",
        mac[2], mac[3], mac[4], mac[5]);
}

static void reconnect_task(void *arg)
{
    const uint32_t delay_ms = (uintptr_t)arg;
    if (delay_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    if (!s_provisioning) {
        esp_wifi_connect();
    }
    atomic_store(&s_reconnect_pending, false);
    vTaskDelete(NULL);
}

static void schedule_reconnect(uint32_t delay_ms)
{
    if (atomic_exchange(&s_reconnect_pending, true)) {
        return;
    }
    if (xTaskCreate(reconnect_task, "wifi_reconnect", 3072,
            (void *)(uintptr_t)delay_ms, 4, NULL) != pdPASS) {
        atomic_store(&s_reconnect_pending, false);
    }
}

#if !CONFIG_APP_PROV_TRANSPORT_SOFTAP
static void ble_transport_event_handler(void *arg, esp_event_base_t base,
                                        int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;
    if (id == PROTOCOMM_TRANSPORT_BLE_CONNECTED) {
        ESP_LOGI(TAG, "BLE transport connected");
    } else if (id == PROTOCOMM_TRANSPORT_BLE_DISCONNECTED) {
        ESP_LOGI(TAG, "BLE transport disconnected");
    }
}

static void security_event_handler(void *arg, esp_event_base_t base,
                                   int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;
    if (id == PROTOCOMM_SECURITY_SESSION_SETUP_OK) {
        ESP_LOGI(TAG, "BLE provisioning session established");
    } else if (id == PROTOCOMM_SECURITY_SESSION_INVALID_SECURITY_PARAMS ||
               id == PROTOCOMM_SECURITY_SESSION_CREDENTIALS_MISMATCH) {
        ESP_LOGW(TAG, "BLE provisioning security mismatch");
    }
}
#endif

static void provisioning_event_handler(void *arg, esp_event_base_t base,
                                        int32_t id, void *data)
{
    (void)arg;
    (void)base;
    switch (id) {
    case NETWORK_PROV_START:
        s_provisioning = true;
        srv_event_post(SRV_EVENT_WIFI_PROV_STARTED, NULL);
        break;
    case NETWORK_PROV_WIFI_CRED_FAIL:
        ESP_LOGW(TAG, "provisioning connection failed");
        s_prov_retries++;
        if (s_prov_retries >= 5) {
            ESP_LOGW(TAG, "resetting provisioning state after 5 failures");
            (void)network_prov_mgr_reset_wifi_sm_state_on_failure();
            s_prov_retries = 0;
        }
        srv_event_post(SRV_EVENT_NETWORK_DOWN, NULL);
        break;
    case NETWORK_PROV_WIFI_CRED_SUCCESS:
        ESP_LOGI(TAG, "Wi-Fi credentials accepted");
        s_prov_retries = 0;
        break;
    case NETWORK_PROV_END:
        s_provisioning = false;
        srv_event_post(SRV_EVENT_WIFI_PROV_STOPPED, NULL);
        break;
    default:
        break;
    }
    (void)data;
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (!s_provisioning) {
            schedule_reconnect(0);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        s_connected = false;
        srv_event_post(SRV_EVENT_WIFI_DISCONNECTED, NULL);
        srv_event_post(SRV_EVENT_NETWORK_DOWN, NULL);
        ESP_LOGW(TAG, "station disconnected, reason=%d",
            event == NULL ? -1 : event->reason);
        if (!s_provisioning) {
            srv_event_post(SRV_EVENT_WIFI_CONNECTING, NULL);
            schedule_reconnect(1000);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_connected = true;
        s_provisioning = false;
        srv_event_post(SRV_EVENT_WIFI_CONNECTED, NULL);
        srv_event_post(SRV_EVENT_NETWORK_UP, NULL);
        ESP_LOGI(TAG, "station obtained an IPv4 address");
    }
}

esp_err_t srv_wifi_init(void)
{
    make_provisioning_identity();

    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    if (esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") == NULL &&
        esp_netif_create_default_wifi_sta() == NULL) {
        return ESP_ERR_NO_MEM;
    }
#if CONFIG_APP_PROV_TRANSPORT_SOFTAP
    if (esp_netif_get_handle_from_ifkey("WIFI_AP_DEF") == NULL &&
        esp_netif_create_default_wifi_ap() == NULL) {
        return ESP_ERR_NO_MEM;
    }
#endif

    const wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&wifi_cfg);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
        wifi_event_handler, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
        wifi_event_handler, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID,
        provisioning_event_handler, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
#if !CONFIG_APP_PROV_TRANSPORT_SOFTAP
    ret = esp_event_handler_register(PROTOCOMM_TRANSPORT_BLE_EVENT,
        ESP_EVENT_ANY_ID, ble_transport_event_handler, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_event_handler_register(PROTOCOMM_SECURITY_SESSION_EVENT,
        ESP_EVENT_ANY_ID, security_event_handler, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
#endif

    const network_prov_mgr_config_t prov_cfg = {
#if CONFIG_APP_PROV_TRANSPORT_SOFTAP
        .scheme = network_prov_scheme_softap,
        .scheme_event_handler = NETWORK_PROV_EVENT_HANDLER_NONE,
#else
        .scheme = network_prov_scheme_ble,
        .scheme_event_handler =
            NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BTDM,
#endif
    };
    ret = network_prov_mgr_init(prov_cfg);
    if (ret != ESP_OK) {
        return ret;
    }
    s_manager_ready = true;
    return esp_wifi_set_mode(WIFI_MODE_STA);
}

esp_err_t srv_wifi_start(void)
{
    if (!s_manager_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    bool provisioned = false;
    esp_err_t ret = network_prov_mgr_is_wifi_provisioned(&provisioned);
    if (ret != ESP_OK) {
        return ret;
    }
    if (!provisioned && migrate_legacy_credentials()) {
        ret = network_prov_mgr_is_wifi_provisioned(&provisioned);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    if (!provisioned) {
#if CONFIG_APP_PROV_TRANSPORT_SOFTAP
        s_provisioning = true;
        ESP_LOGI(TAG, "starting official SoftAP provisioning: SSID=%s",
            s_service_name);
        ret = network_prov_mgr_start_provisioning(
            NETWORK_PROV_SECURITY_1, s_pop, s_service_name, s_pop);
#else
        ret = network_prov_scheme_ble_set_service_uuid(s_prov_service_uuid);
        if (ret != ESP_OK) {
            return ret;
        }
        s_provisioning = true;
        ESP_LOGI(TAG, "starting official BLE provisioning: %s", s_service_name);
        ret = network_prov_mgr_start_provisioning(
            NETWORK_PROV_SECURITY_0, NULL, s_service_name, NULL);
#endif
        if (ret != ESP_OK) {
            s_provisioning = false;
        }
        return ret;
    }

    return esp_wifi_start();
}

esp_err_t srv_wifi_stop(void)
{
    s_connected = false;
    return esp_wifi_stop();
}

bool srv_wifi_is_connected(void)
{
    return s_connected;
}

const char *srv_wifi_get_prov_service_name(void)
{
    return s_service_name;
}

const char *srv_wifi_get_prov_pop(void)
{
    return s_pop;
}

esp_err_t srv_wifi_reset_provisioning(void)
{
    if (!s_manager_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    return network_prov_mgr_reset_wifi_provisioning();
}

esp_err_t srv_wifi_get_ip(char *out, size_t len)
{
    if (out == NULL || len < 16) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_netif_ip_info_t info;
    esp_err_t ret = esp_netif_get_ip_info(netif, &info);
    if (ret != ESP_OK || info.ip.addr == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_ip4addr_ntoa(&info.ip, out, len) != NULL
        ? ESP_OK : ESP_FAIL;
}
