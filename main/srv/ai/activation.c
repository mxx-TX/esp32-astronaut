#include "srv/ai/activation.h"
#include "srv/ai/ai.h"
#include "srv/ai/identity.h"
#include "srv/event/event.h"
#include "srv/storage/storage.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_crt_bundle.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CONFIG_SRV_AI_OTA_URL
#define CONFIG_SRV_AI_OTA_URL "https://api.tenclass.net/xiaozhi/ota/"
#endif

#define ACTIVATION_CODE_RETRY_MS       3000
#define ACTIVATION_ERROR_RETRY_MS      5000
#define ACTIVATION_RESPONSE_MAX        4096
#define ACTIVATION_CODE_MAX            32
#define ACTIVATION_MESSAGE_MAX         96

static const char *TAG = "srv.ai.activation";
static const char *NVS_WS_URL = "ai_ws_url";
static const char *NVS_ENDPOINT_SOURCE = "ai_endpoint_source";

typedef struct {
    char data[ACTIVATION_RESPONSE_MAX];
    size_t len;
    bool overflow;
} http_response_t;

static TaskHandle_t s_task;
static SemaphoreHandle_t s_state_lock;
static srv_ai_activation_state_t s_state = SRV_AI_ACTIVATION_IDLE;
static char s_code[ACTIVATION_CODE_MAX];
static char s_message[ACTIVATION_MESSAGE_MAX];
static atomic_bool s_enabled;
static atomic_bool s_network_up;
static atomic_bool s_force_refresh;
static atomic_bool s_clear_endpoint_pending;
static int s_connection_failures;
static bool s_required_notified;

static void set_state(srv_ai_activation_state_t state, const char *message)
{
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    s_state = state;
    if (message != NULL) {
        strlcpy(s_message, message, sizeof(s_message));
    }
    xSemaphoreGive(s_state_lock);
}

static bool endpoint_configured(void)
{
    char url[256] = {0};
    size_t len = sizeof(url);
    if (srv_storage_nvs_get_str(NVS_WS_URL, url, &len) == ESP_OK &&
        len > 1 && url[0] != '\0') {
        return true;
    }
    return strlen(CONFIG_SRV_AI_DEFAULT_WS_URL) > 0;
}

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    http_response_t *response = evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || response == NULL) {
        return ESP_OK;
    }
    if (response->len + (size_t)evt->data_len >= sizeof(response->data)) {
        response->overflow = true;
        return ESP_OK;
    }
    memcpy(response->data + response->len, evt->data, (size_t)evt->data_len);
    response->len += (size_t)evt->data_len;
    response->data[response->len] = '\0';
    return ESP_OK;
}

static cJSON *build_device_info(void)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    const esp_app_desc_t *app = esp_app_get_description();
    const char *uuid = srv_ai_identity_get_uuid();
    const char *mac = srv_ai_identity_get_mac();
    uint32_t flash_size = 0;
    (void)esp_flash_get_size(NULL, &flash_size);

    cJSON_AddStringToObject(root, "uuid", uuid);
    cJSON_AddNumberToObject(root, "version", 2);
    cJSON_AddNumberToObject(root, "psram_size", esp_psram_get_size());
    cJSON_AddStringToObject(root, "chip_model_name", "esp32s3");
    cJSON_AddNumberToObject(root, "flash_size", flash_size);
    cJSON_AddStringToObject(root, "mac_address", mac);
    cJSON_AddNumberToObject(root, "minimum_free_heap_size",
        esp_get_minimum_free_heap_size());

    cJSON *application = cJSON_AddObjectToObject(root, "application");
    cJSON_AddStringToObject(application, "compile_time", app->date);
    cJSON_AddStringToObject(application, "version", app->version);
    cJSON_AddStringToObject(application, "name", app->project_name);
    cJSON_AddStringToObject(application, "idf_version", app->idf_ver);
    cJSON_AddStringToObject(application, "elf_sha256",
        esp_app_get_elf_sha256_str());

    cJSON *board = cJSON_AddObjectToObject(root, "board");
    cJSON_AddNumberToObject(board, "chanel", 2);
    cJSON_AddStringToObject(board, "mac", mac);
    cJSON_AddStringToObject(board, "name", "esp-vocat");
    cJSON_AddStringToObject(board, "type", "esp-vocat");

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    cJSON *chip_info = cJSON_AddObjectToObject(root, "chip_info");
    cJSON_AddNumberToObject(chip_info, "model", chip.model);
    cJSON_AddNumberToObject(chip_info, "features", chip.features);
    cJSON_AddNumberToObject(chip_info, "cores", chip.cores);
    cJSON_AddNumberToObject(chip_info, "revision", chip.revision);

    cJSON *partitions = cJSON_AddArrayToObject(root, "partition_table");
    esp_partition_iterator_t it = esp_partition_find(
        ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    while (it != NULL) {
        const esp_partition_t *part = esp_partition_get(it);
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddNumberToObject(entry, "address", part->address);
        cJSON_AddNumberToObject(entry, "size", part->size);
        cJSON_AddNumberToObject(entry, "type", part->type);
        cJSON_AddNumberToObject(entry, "subtype", part->subtype);
        cJSON_AddStringToObject(entry, "label", part->label);
        cJSON_AddItemToArray(partitions, entry);
        it = esp_partition_next(it);
    }
    esp_partition_iterator_release(it);

    const esp_partition_t *running = esp_ota_get_running_partition();
    cJSON *ota = cJSON_AddObjectToObject(root, "ota");
    if (running != NULL) {
        cJSON_AddStringToObject(ota, "label", running->label);
    }
    return root;
}

static esp_err_t request_activation(char *code, size_t code_len,
                                    char *message, size_t message_len,
                                    char *ws_url, size_t ws_url_len,
                                    char *ws_token, size_t ws_token_len)
{
    cJSON *body_json = build_device_info();
    if (body_json == NULL) {
        return ESP_ERR_NO_MEM;
    }
    char *body = cJSON_PrintUnformatted(body_json);
    cJSON_Delete(body_json);
    if (body == NULL) {
        return ESP_ERR_NO_MEM;
    }

    http_response_t *response = heap_caps_calloc(1, sizeof(*response),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (response == NULL) {
        cJSON_free(body);
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_config_t config = {
        .url = CONFIG_SRV_AI_OTA_URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .event_handler = http_event_handler,
        .user_data = response,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        heap_caps_free(response);
        cJSON_free(body);
        return ESP_ERR_NO_MEM;
    }

    const esp_app_desc_t *app = esp_app_get_description();
    char user_agent[64];
    snprintf(user_agent, sizeof(user_agent), "esp-vocat/%s", app->version);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "Client-Id",
        srv_ai_identity_get_uuid());
    esp_http_client_set_header(client, "Device-Id",
        srv_ai_identity_get_mac());
    esp_http_client_set_header(client, "Accept-Language", "zh-CN");
    esp_http_client_set_header(client, "User-Agent", user_agent);
    esp_http_client_set_post_field(client, body, (int)strlen(body));

    esp_err_t ret = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    cJSON_free(body);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "OTA request failed: %s", esp_err_to_name(ret));
        heap_caps_free(response);
        return ret;
    }
    if (status != 200) {
        ESP_LOGW(TAG, "OTA HTTP status %d", status);
        heap_caps_free(response);
        return ESP_FAIL;
    }
    if (response->overflow) {
        ESP_LOGW(TAG, "OTA response too large");
        heap_caps_free(response);
        return ESP_ERR_INVALID_SIZE;
    }

    cJSON *root = cJSON_Parse(response->data);
    heap_caps_free(response);
    if (root == NULL) {
        ESP_LOGW(TAG, "OTA response is not valid JSON");
        return ESP_ERR_INVALID_RESPONSE;
    }

    code[0] = '\0';
    message[0] = '\0';
    ws_url[0] = '\0';
    ws_token[0] = '\0';

    const cJSON *activation = cJSON_GetObjectItem(root, "activation");
    if (cJSON_IsObject(activation)) {
        const cJSON *value = cJSON_GetObjectItem(activation, "code");
        if (cJSON_IsString(value)) {
            strlcpy(code, value->valuestring, code_len);
        }
        value = cJSON_GetObjectItem(activation, "message");
        if (cJSON_IsString(value)) {
            strlcpy(message, value->valuestring, message_len);
        }
    }
    const cJSON *websocket = cJSON_GetObjectItem(root, "websocket");
    if (cJSON_IsObject(websocket)) {
        const cJSON *value = cJSON_GetObjectItem(websocket, "url");
        if (cJSON_IsString(value)) {
            strlcpy(ws_url, value->valuestring, ws_url_len);
        }
        value = cJSON_GetObjectItem(websocket, "token");
        if (cJSON_IsString(value)) {
            strlcpy(ws_token, value->valuestring, ws_token_len);
        }
    }
    cJSON_Delete(root);
    return ESP_OK;
}

static uint32_t activation_step(void)
{
    set_state(SRV_AI_ACTIVATION_REQUESTING, "正在连接小智服务");
    char code[ACTIVATION_CODE_MAX] = {0};
    char message[ACTIVATION_MESSAGE_MAX] = {0};
    char ws_url[256] = {0};
    char ws_token[192] = {0};
    esp_err_t ret = request_activation(code, sizeof(code),
        message, sizeof(message), ws_url, sizeof(ws_url), ws_token, sizeof(ws_token));
    if (ret != ESP_OK) {
        set_state(SRV_AI_ACTIVATION_ERROR, "小智服务请求失败，稍后重试");
        (void)srv_event_post(SRV_EVENT_AI_SERVICE_ERROR, NULL);
        return ACTIVATION_ERROR_RETRY_MS;
    }
    if (ws_url[0] != '\0') {
        ret = srv_ai_set_endpoint(ws_url, ws_token);
        if (ret == ESP_OK) {
            ret = srv_storage_nvs_set_str(NVS_ENDPOINT_SOURCE, "ota");
        }
        if (ret == ESP_OK) {
            s_required_notified = false;
            set_state(SRV_AI_ACTIVATION_READY, "小智服务已就绪");
            (void)srv_event_post(SRV_EVENT_AI_SERVICE_READY, NULL);
            return 0;
        }
        set_state(SRV_AI_ACTIVATION_ERROR, "保存小智服务配置失败");
        (void)srv_event_post(SRV_EVENT_AI_SERVICE_ERROR, NULL);
        return ACTIVATION_ERROR_RETRY_MS;
    }
    if (code[0] != '\0') {
        bool changed = false;
        xSemaphoreTake(s_state_lock, portMAX_DELAY);
        if (strcmp(s_code, code) != 0) {
            strlcpy(s_code, code, sizeof(s_code));
            changed = true;
        }
        strlcpy(s_message, message[0] != '\0' ? message : "请在小智控制台输入激活码",
            sizeof(s_message));
        s_state = SRV_AI_ACTIVATION_REQUIRED;
        xSemaphoreGive(s_state_lock);
        if (changed) {
            ESP_LOGI(TAG, "activation code: %s", code);
        }
        if (changed || !s_required_notified) {
            (void)srv_event_post(SRV_EVENT_AI_ACTIVATION_REQUIRED, NULL);
            s_required_notified = true;
        }
        return ACTIVATION_CODE_RETRY_MS;
    }
    set_state(SRV_AI_ACTIVATION_ERROR, "小智服务未返回激活码或连接配置");
    (void)srv_event_post(SRV_EVENT_AI_SERVICE_ERROR, NULL);
    return ACTIVATION_ERROR_RETRY_MS;
}

static void activation_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!atomic_load(&s_enabled)) {
            set_state(SRV_AI_ACTIVATION_IDLE, "未启用小智服务");
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!atomic_load(&s_network_up)) {
            set_state(SRV_AI_ACTIVATION_WAITING_NETWORK, "请先配置 Wi-Fi");
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (atomic_exchange(&s_clear_endpoint_pending, false)) {
            (void)srv_ai_clear_endpoint();
        }
        if (atomic_exchange(&s_force_refresh, false) && endpoint_configured()) {
            (void)srv_ai_clear_endpoint();
        }
        if (endpoint_configured()) {
            if (srv_ai_activation_get_state() != SRV_AI_ACTIVATION_READY) {
                set_state(SRV_AI_ACTIVATION_READY, "小智服务已就绪");
                (void)srv_event_post(SRV_EVENT_AI_SERVICE_READY, NULL);
            }
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        uint32_t retry_ms = activation_step();
        if (retry_ms == 0) {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        } else {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(retry_ms));
        }
    }
}

static void network_event_handler(srv_event_id_t id, void *data, void *ctx)
{
    (void)data;
    (void)ctx;
    if (id == SRV_EVENT_NETWORK_UP) {
        atomic_store(&s_network_up, true);
    } else if (id == SRV_EVENT_NETWORK_DOWN) {
        atomic_store(&s_network_up, false);
        s_required_notified = false;
        xSemaphoreTake(s_state_lock, portMAX_DELAY);
        s_code[0] = '\0';
        xSemaphoreGive(s_state_lock);
        set_state(SRV_AI_ACTIVATION_WAITING_NETWORK, "请先配置 Wi-Fi");
    }
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

esp_err_t srv_ai_activation_init(void)
{
    if (s_task != NULL) {
        return ESP_OK;
    }
    s_state_lock = xSemaphoreCreateMutex();
    if (s_state_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t ret = srv_event_subscribe(
        SRV_EVENT_NETWORK_UP, network_event_handler, NULL);
    if (ret == ESP_OK) {
        ret = srv_event_subscribe(
            SRV_EVENT_NETWORK_DOWN, network_event_handler, NULL);
    }
    if (ret != ESP_OK) {
        vSemaphoreDelete(s_state_lock);
        s_state_lock = NULL;
        return ret;
    }
    if (xTaskCreateWithCaps(activation_task, "ai_activation", 8192, NULL, 3,
            &s_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        vSemaphoreDelete(s_state_lock);
        s_state_lock = NULL;
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t srv_ai_activation_start(void)
{
    if (s_task == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_enabled, true);
    atomic_store(&s_force_refresh, false);
    s_required_notified = false;
    xTaskNotifyGive(s_task);
    return ESP_OK;
}

void srv_ai_activation_stop(void)
{
    atomic_store(&s_enabled, false);
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

srv_ai_activation_state_t srv_ai_activation_get_state(void)
{
    if (s_state_lock == NULL) {
        return s_state;
    }
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    srv_ai_activation_state_t state = s_state;
    xSemaphoreGive(s_state_lock);
    return state;
}

esp_err_t srv_ai_activation_get_code(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_state_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    if (s_code[0] == '\0') {
        xSemaphoreGive(s_state_lock);
        return ESP_ERR_NOT_FOUND;
    }
    strlcpy(out, s_code, len);
    xSemaphoreGive(s_state_lock);
    return ESP_OK;
}

esp_err_t srv_ai_activation_get_message(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_state_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    strlcpy(out, s_message, len);
    xSemaphoreGive(s_state_lock);
    return ESP_OK;
}

void srv_ai_activation_note_connection_failure(srv_ai_error_t error)
{
    if (error != SRV_AI_ERROR_CONNECTION &&
        error != SRV_AI_ERROR_HANDSHAKE_TIMEOUT &&
        error != SRV_AI_ERROR_UNSUPPORTED_PARAMS) {
        return;
    }
    char source[16] = {0};
    size_t len = sizeof(source);
    if (srv_storage_nvs_get_str(NVS_ENDPOINT_SOURCE, source, &len) != ESP_OK ||
        strcmp(source, "ota") != 0) {
        return;
    }
    s_connection_failures++;
    if (s_connection_failures < 2) {
        return;
    }
    s_connection_failures = 0;
    ESP_LOGW(TAG, "OTA endpoint failed twice, refreshing activation");
    atomic_store(&s_clear_endpoint_pending, true);
    atomic_store(&s_force_refresh, true);
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}
