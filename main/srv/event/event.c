#include "event.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include <stdlib.h>

//事件基ID
ESP_EVENT_DEFINE_BASE(APP_EVENT);   

static const char *TAG = "srv.event";
static esp_event_loop_handle_t s_loop;

typedef struct event_subscription {
    srv_event_id_t id;
    srv_event_callback_t handler;
    void *ctx;
    esp_event_handler_instance_t instance;
    struct event_subscription *next;
} event_subscription_t;

static event_subscription_t *s_subscriptions;

//底层分发中转回调 统一包装
static void event_dispatch(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)base;
    event_subscription_t *sub = arg;
    if (sub->handler != NULL) { sub->handler(id, data, sub->ctx); }
}

esp_err_t srv_event_init(void)
{
    if (s_loop != NULL) { return ESP_OK; }
    const esp_event_loop_args_t args = {
        .queue_size = 32,
        .task_name = "app_events",
        .task_priority = 5,
        .task_stack_size = 4096,
        .task_core_id = tskNO_AFFINITY,
    };
    esp_err_t ret = esp_event_loop_create(&args, &s_loop);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "loop create: %s", esp_err_to_name(ret)); }
    return ret;
}

esp_err_t srv_event_deinit(void)
{
    if (s_loop == NULL) { return ESP_OK; }
    while (s_subscriptions != NULL) {
        event_subscription_t *sub = s_subscriptions;
        s_subscriptions = sub->next;
        esp_event_handler_instance_unregister_with(
            s_loop, APP_EVENT, sub->id, sub->instance);
        free(sub);
    }
    esp_err_t ret = esp_event_loop_delete(s_loop);
    if (ret == ESP_OK) { s_loop = NULL; }
    return ret;
}

esp_err_t srv_event_post(srv_event_id_t id, void *data)
{
    if (s_loop == NULL) { return ESP_ERR_INVALID_STATE; }
    (void)data;
    return esp_event_post_to(s_loop, APP_EVENT, id, NULL, 0, 0);
}

esp_err_t srv_event_subscribe(srv_event_id_t id, srv_event_callback_t handler, void *ctx)
{
    if (s_loop == NULL) { return ESP_ERR_INVALID_STATE; }
    if (handler == NULL) { return ESP_ERR_INVALID_ARG; }
    event_subscription_t *sub = calloc(1, sizeof(*sub));
    if (sub == NULL) { return ESP_ERR_NO_MEM; }
    sub->id = id;
    sub->handler = handler;
    sub->ctx = ctx;
    esp_err_t ret = esp_event_handler_instance_register_with(s_loop, APP_EVENT, id, event_dispatch, sub, &sub->instance);
    if (ret != ESP_OK) { free(sub); return ret; }
    sub->next = s_subscriptions;
    s_subscriptions = sub;
    return ESP_OK;
}

esp_err_t srv_event_unsubscribe(srv_event_id_t id, srv_event_callback_t handler)
{
    if (s_loop == NULL) { return ESP_OK; }
    event_subscription_t **link = &s_subscriptions;
    while (*link != NULL) {
        event_subscription_t *sub = *link;
        if (sub->id == id && sub->handler == handler) {
            *link = sub->next;
            esp_event_handler_instance_unregister_with(
                s_loop, APP_EVENT, id, sub->instance);
            free(sub);
            return ESP_OK;
        }
        link = &sub->next;
    }
    return ESP_ERR_NOT_FOUND;
}
