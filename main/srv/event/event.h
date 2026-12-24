#ifndef MAIN_SRV_EVENT_H
#define MAIN_SRV_EVENT_H

#include "esp_err.h"
#include "esp_event.h"
#include <stddef.h>
#include <stdint.h>

ESP_EVENT_DECLARE_BASE(APP_EVENT);

typedef enum {
    SRV_EVENT_WIFI_CONNECTED,
    SRV_EVENT_WIFI_DISCONNECTED,
    SRV_EVENT_NETWORK_UP,
    SRV_EVENT_NETWORK_DOWN,
    SRV_EVENT_WIFI_PROV_STARTED,
    SRV_EVENT_WIFI_PROV_STOPPED,
    SRV_EVENT_WIFI_CONNECTING,
    SRV_EVENT_PM_IDLE,
    SRV_EVENT_PM_SLEEP,
    SRV_EVENT_PM_WAKE,
    SRV_EVENT_PM_DEEP_SLEEP,
    SRV_EVENT_APP_CHANGED,
    SRV_EVENT_AI_ACTIVATION_REQUIRED,
    SRV_EVENT_AI_SERVICE_READY,
    SRV_EVENT_AI_SERVICE_ERROR,
    SRV_EVENT_USER = 100,
} srv_event_id_t;

typedef void (*srv_event_callback_t)(srv_event_id_t id, void *data, void *ctx);

esp_err_t srv_event_init(void);
esp_err_t srv_event_deinit(void);

/*
    事件在应用事件任务中异步执行。控制事件只携带枚举；需要保存的数据由接收者
    从拥有它的模块读取。这样可以避免把栈上字符串等临时地址传过任务边界。
 */
esp_err_t srv_event_post(srv_event_id_t id, void *data);
esp_err_t srv_event_subscribe(srv_event_id_t id, srv_event_callback_t handler, void *ctx);
esp_err_t srv_event_unsubscribe(srv_event_id_t id, srv_event_callback_t handler);

#endif
