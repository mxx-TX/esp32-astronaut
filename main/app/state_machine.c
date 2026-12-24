#include "app/state_machine.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "srv/event/event.h"
#include <stdatomic.h>

static const char *TAG = "app.state";
static QueueHandle_t s_queue;
static TaskHandle_t s_task;
static atomic_int s_state = APP_STATE_BOOT;

static void transition(app_event_t event)
{
    app_state_t state = atomic_load(&s_state);
    app_state_t next = state;

    switch (state) {
    case APP_STATE_BOOT:
        if (event == APP_EVT_BOOT_DONE) { next = APP_STATE_IDLE; }
        break;
    case APP_STATE_IDLE:
        if (event == APP_EVT_WAKE_WORD || event == APP_EVT_TOUCH) {
            next = APP_STATE_LISTENING;
        }
        break;
    case APP_STATE_LISTENING:
        if (event == APP_EVT_ASR_DONE) { next = APP_STATE_THINKING; }
        else if (event == APP_EVT_TIMEOUT) { next = APP_STATE_IDLE; }
        break;
    case APP_STATE_THINKING:
        if (event == APP_EVT_LLM_DONE) { next = APP_STATE_SPEAKING; }
        else if (event == APP_EVT_TIMEOUT) { next = APP_STATE_IDLE; }
        break;
    case APP_STATE_SPEAKING:
        if (event == APP_EVT_WAKE_WORD || event == APP_EVT_TOUCH) {
            next = APP_STATE_LISTENING;
        } else if (event == APP_EVT_TTS_DONE || event == APP_EVT_TIMEOUT) {
            next = APP_STATE_IDLE;
        }
        break;
    default:
        break;
    }

    if (next != state) {
        atomic_store(&s_state, next);
        ESP_LOGI(TAG, "state %d -> %d", state, next);
        esp_err_t ret = srv_event_post(SRV_EVENT_APP_CHANGED, NULL);
        if (ret != ESP_OK) { ESP_LOGW(TAG, "state notification dropped: %s", esp_err_to_name(ret)); }
    }
}

static void state_task(void *arg)
{
    (void)arg;
    app_event_t event;
    for (;;) {
        if (xQueueReceive(s_queue, &event, portMAX_DELAY) != pdPASS) {
            continue;
        }
        transition(event);
    }
}

esp_err_t app_state_machine_init(void)
{
    if (s_queue != NULL) { return ESP_OK; }
    s_queue = xQueueCreate(16, sizeof(app_event_t));
    if (s_queue == NULL) { return ESP_ERR_NO_MEM; }
    atomic_store(&s_state, APP_STATE_BOOT);
    if (xTaskCreate(state_task, "app_state", 3072, NULL, 5, &s_task) != pdPASS) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t app_state_machine_stop(void)
{
    if (s_task != NULL) {
        vTaskDelete(s_task);
        s_task = NULL;
    }
    if (s_queue != NULL) {
        vQueueDelete(s_queue);
        s_queue = NULL;
    }
    return ESP_OK;
}

app_state_t app_state_machine_get_state(void)
{
    return atomic_load(&s_state);
}

esp_err_t app_state_machine_post_event(app_event_t event)
{
    if (s_queue == NULL) { return ESP_ERR_INVALID_STATE; }
    return xQueueSend(s_queue, &event, pdMS_TO_TICKS(100)) == pdPASS
        ? ESP_OK : ESP_ERR_TIMEOUT;
}
