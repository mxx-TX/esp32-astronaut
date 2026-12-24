#include "srv/ai/ai.h"
#include "srv/ai/identity.h"
#include "bsp/audio.h"
#include "srv/storage/storage.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "esp_opus_dec.h"
#include "esp_opus_enc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define AI_SAMPLE_RATE        16000
#define AI_MAX_DOWNLINK_RATE  24000
#define AI_FRAME_MS           60
#define AI_FRAME_SAMPLES      (AI_SAMPLE_RATE * AI_FRAME_MS / 1000)
#define AI_FRAME_PCM_BYTES    (AI_FRAME_SAMPLES * sizeof(int16_t))
#define AI_OPUS_BUFFER_BYTES  1024
#define AI_PCM_QUEUE_FRAMES   96
#define AI_RX_QUEUE_FRAMES    8
#define AI_RX_FRAME_MAX       1536
#define AI_HANDSHAKE_TIMEOUT_MS 10000
#define AI_SEND_TIMEOUT_MS    2000
#define AI_SESSION_ID_MAX     64
#define AI_RX_TEXT_MAX        4096
#define AI_RX_AUDIO_FRAME_MAX 4096

#ifndef CONFIG_SRV_AI_DEFAULT_WS_URL
#define CONFIG_SRV_AI_DEFAULT_WS_URL ""
#endif
#ifndef CONFIG_SRV_AI_DEFAULT_TOKEN
#define CONFIG_SRV_AI_DEFAULT_TOKEN ""
#endif
#ifndef CONFIG_SRV_AI_ALLOW_INSECURE_WS
#define CONFIG_SRV_AI_ALLOW_INSECURE_WS 0
#endif

typedef enum {
    AI_LINK_DISCONNECTED,
    AI_LINK_CONNECTING,
    AI_LINK_HANDSHAKING,
    AI_LINK_IDLE,
    AI_LINK_WAITING_COMMAND,
    AI_LINK_LISTENING,
    AI_LINK_SPEAKING,
} ai_link_state_t;

typedef struct {
    uint16_t len;
    uint8_t data[AI_RX_FRAME_MAX];
} ai_rx_frame_t;

static const char *TAG = "srv.ai";
static const char *NVS_URL = "ai_ws_url";
static const char *NVS_TOKEN = "ai_token";
static const char *NVS_SOURCE = "ai_endpoint_source";
static const char *WAKE_WORD_TEXT = "你好小智";

static esp_websocket_client_handle_t s_client;
static char *s_url;
static char *s_token;
static char s_headers[512];
static void *s_encoder;
static void *s_decoder;
static int s_decoder_rate = AI_SAMPLE_RATE;
static srv_ai_callbacks_t s_callbacks;
static void *s_callback_ctx;
static atomic_int s_state = AI_LINK_DISCONNECTED;
static atomic_bool s_pending_listen;
static atomic_bool s_begin_pending;
static atomic_bool s_hello_ok;
static atomic_bool s_handshake_timed_out;
static atomic_bool s_error_reported;
static atomic_bool s_fail_pending;
static atomic_bool s_stop_pending;
static atomic_bool s_user_session;
static atomic_int s_epoch;
static esp_err_t s_fail_err;
static srv_ai_error_t s_fail_code;
static char s_fail_msg[64];
static char s_session_id[AI_SESSION_ID_MAX];

static SemaphoreHandle_t s_client_lock;
static SemaphoreHandle_t s_pcm_lock;
static SemaphoreHandle_t s_session_lock;
static SemaphoreHandle_t s_decoder_lock;
static SemaphoreHandle_t s_rx_queue_lock;
static TaskHandle_t s_tx_task;
static TaskHandle_t s_rx_task;
static esp_timer_handle_t s_handshake_timer;

static uint8_t *s_pcm_ring;
static uint8_t *s_tx_pcm;
static uint8_t *s_tx_encoded;
static size_t s_pcm_head;
static size_t s_pcm_tail;
static size_t s_pcm_count;
static ai_rx_frame_t *s_rx_frames;
static ai_rx_frame_t *s_rx_work;
static size_t s_rx_head;
static size_t s_rx_tail;
static size_t s_rx_count;
static char *s_rx_text;
static uint8_t *s_rx_audio;
static size_t s_rx_text_len;
static size_t s_rx_audio_len;
static bool s_rx_is_audio;
static int16_t *s_decode_pcm;
static int16_t *s_stereo_pcm;
static size_t s_decode_pcm_cap;
static size_t s_stereo_pcm_cap;
static int64_t s_pcm_drop_log_ms;

static ai_link_state_t ai_state_get(void)
{
    return (ai_link_state_t)atomic_load(&s_state);
}

static void ai_state_set(ai_link_state_t state)
{
    atomic_store(&s_state, (int)state);
}

static void notify_speaking(void)
{
    if (s_callbacks.state != NULL) {
        s_callbacks.state(ai_state_get() == AI_LINK_SPEAKING, s_callback_ctx);
    }
}

static void notify_text(srv_ai_text_source_t source, const char *text)
{
    if (text != NULL && s_callbacks.text != NULL) {
        s_callbacks.text(source, text, s_callback_ctx);
    }
}

static void notify_error(srv_ai_error_t error, const char *message)
{
    if (s_callbacks.error != NULL) {
        s_callbacks.error(error, message, s_callback_ctx);
    }
}

static void *alloc_psram(size_t size)
{
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void clear_session_id(void)
{
    if (s_session_lock == NULL) {
        s_session_id[0] = '\0';
        return;
    }
    xSemaphoreTake(s_session_lock, portMAX_DELAY);
    s_session_id[0] = '\0';
    xSemaphoreGive(s_session_lock);
}

static void set_session_id(const char *session_id)
{
    xSemaphoreTake(s_session_lock, portMAX_DELAY);
    if (session_id != NULL) {
        strlcpy(s_session_id, session_id, sizeof(s_session_id));
    } else {
        s_session_id[0] = '\0';
    }
    xSemaphoreGive(s_session_lock);
}

static void get_session_id(char *out, size_t len)
{
    out[0] = '\0';
    if (s_session_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_session_lock, portMAX_DELAY);
    strlcpy(out, s_session_id, len);
    xSemaphoreGive(s_session_lock);
}

static void add_session_id(cJSON *root)
{
    char session_id[AI_SESSION_ID_MAX] = {0};
    get_session_id(session_id, sizeof(session_id));
    if (session_id[0] != '\0') {
        cJSON_AddStringToObject(root, "session_id", session_id);
    }
}

static void send_json(cJSON *root)
{
    if (root == NULL) {
        return;
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) {
        return;
    }
    if (s_client_lock == NULL) {
        cJSON_free(json);
        return;
    }
    xSemaphoreTake(s_client_lock, portMAX_DELAY);
    esp_websocket_client_handle_t client = s_client;
    if (client != NULL && esp_websocket_client_is_connected(client)) {
        int result = esp_websocket_client_send_text(
            client, json, strlen(json), pdMS_TO_TICKS(2000));
        if (result < 0) {
            ESP_LOGW(TAG, "protocol message send failed");
        }
    }
    xSemaphoreGive(s_client_lock);
    cJSON_free(json);
}

static void send_hello(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "hello");
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddStringToObject(root, "transport", "websocket");
    cJSON *audio = cJSON_AddObjectToObject(root, "audio_params");
    cJSON_AddStringToObject(audio, "format", "opus");
    cJSON_AddNumberToObject(audio, "sample_rate", AI_SAMPLE_RATE);
    cJSON_AddNumberToObject(audio, "channels", 1);
    cJSON_AddNumberToObject(audio, "frame_duration", AI_FRAME_MS);
    send_json(root);
}

static void send_listen(bool start)
{
    cJSON *root = cJSON_CreateObject();
    add_session_id(root);
    cJSON_AddStringToObject(root, "type", "listen");
    cJSON_AddStringToObject(root, "state", start ? "start" : "stop");
    cJSON_AddStringToObject(root, "mode", "manual");
    send_json(root);
}

static void send_listen_detect(const char *text)
{
    cJSON *root = cJSON_CreateObject();
    add_session_id(root);
    cJSON_AddStringToObject(root, "type", "listen");
    cJSON_AddStringToObject(root, "state", "detect");
    cJSON_AddStringToObject(root, "text",
        text != NULL && text[0] != '\0' ? text : WAKE_WORD_TEXT);
    send_json(root);
}

static void send_abort(const char *reason)
{
    cJSON *root = cJSON_CreateObject();
    add_session_id(root);
    cJSON_AddStringToObject(root, "type", "abort");
    if (reason != NULL && reason[0] != '\0') {
        cJSON_AddStringToObject(root, "reason", reason);
    }
    send_json(root);
}

static void stop_handshake_timer(void)
{
    if (s_handshake_timer != NULL) {
        (void)esp_timer_stop(s_handshake_timer);
    }
}

static void handshake_timer_cb(void *arg)
{
    (void)arg;
    atomic_store(&s_handshake_timed_out, true);
    if (s_tx_task != NULL) {
        xTaskNotifyGive(s_tx_task);
    }
}

static void start_handshake_timer(void)
{
    stop_handshake_timer();
    atomic_store(&s_handshake_timed_out, false);
    if (s_handshake_timer != NULL) {
        (void)esp_timer_start_once(s_handshake_timer,
            (uint64_t)AI_HANDSHAKE_TIMEOUT_MS * 1000);
    }
}

static void flush_pcm_queue(void)
{
    if (s_pcm_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_pcm_lock, portMAX_DELAY);
    s_pcm_head = 0;
    s_pcm_tail = 0;
    s_pcm_count = 0;
    xSemaphoreGive(s_pcm_lock);
}

static void flush_rx_queue(void)
{
    if (s_rx_queue_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_rx_queue_lock, portMAX_DELAY);
    s_rx_head = 0;
    s_rx_tail = 0;
    s_rx_count = 0;
    xSemaphoreGive(s_rx_queue_lock);
}

static void close_decoder(void)
{
    if (s_decoder != NULL) {
        (void)esp_opus_dec_close(s_decoder);
        s_decoder = NULL;
    }
}

static esp_err_t open_decoder(int sample_rate)
{
    esp_opus_dec_cfg_t cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
    cfg.sample_rate = sample_rate;
    cfg.channel = 1;
    cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_60_MS;
    cfg.self_delimited = false;
    cfg.enable_plc = true;
    if (esp_opus_dec_open(&cfg, sizeof(cfg), &s_decoder) != ESP_AUDIO_ERR_OK) {
        s_decoder = NULL;
        return ESP_FAIL;
    }
    s_decoder_rate = sample_rate;
    return ESP_OK;
}

static esp_err_t configure_decoder_rate(int sample_rate)
{
    if (s_decoder != NULL && s_decoder_rate == sample_rate) {
        return ESP_OK;
    }
    close_decoder();
    return open_decoder(sample_rate);
}

static void destroy_client(void)
{
    esp_websocket_client_handle_t client = NULL;
    if (s_client_lock != NULL) {
        xSemaphoreTake(s_client_lock, portMAX_DELAY);
        client = s_client;
        s_client = NULL;
        xSemaphoreGive(s_client_lock);
    } else {
        client = s_client;
        s_client = NULL;
    }
    if (client != NULL) {
        (void)esp_websocket_client_stop(client);
        (void)esp_websocket_client_destroy(client);
    }
}

static void report_error_once(srv_ai_error_t error, const char *message)
{
    if (error == SRV_AI_ERROR_NONE) {
        return;
    }
    if (!atomic_exchange(&s_error_reported, true)) {
        notify_error(error, message);
    }
}

static void fail_session(esp_err_t err, srv_ai_error_t code, const char *message)
{
    (void)err;
    stop_handshake_timer();
    ai_state_set(AI_LINK_DISCONNECTED);
    atomic_store(&s_pending_listen, false);
    atomic_store(&s_begin_pending, false);
    atomic_store(&s_stop_pending, false);
    atomic_store(&s_user_session, false);
    atomic_store(&s_hello_ok, false);
    clear_session_id();
    flush_pcm_queue();
    flush_rx_queue();
    atomic_fetch_add(&s_epoch, 1);
    notify_speaking();
    report_error_once(code, message);
}

static void request_protocol_failure(esp_err_t err, srv_ai_error_t code,
                                     const char *message)
{
    s_fail_err = err;
    s_fail_code = code;
    strlcpy(s_fail_msg, message, sizeof(s_fail_msg));
    ai_state_set(AI_LINK_DISCONNECTED);
    atomic_store(&s_fail_pending, true);
    if (s_tx_task != NULL) {
        xTaskNotifyGive(s_tx_task);
    }
}

static bool process_tx_control(void)
{
    if (atomic_exchange(&s_fail_pending, false)) {
        fail_session(s_fail_err, s_fail_code, s_fail_msg);
        destroy_client();
        return true;
    }
    if (atomic_exchange(&s_handshake_timed_out, false) &&
        ai_state_get() == AI_LINK_HANDSHAKING) {
        fail_session(ESP_ERR_TIMEOUT, SRV_AI_ERROR_HANDSHAKE_TIMEOUT,
            "AI 握手超时");
        destroy_client();
        return true;
    }
    return false;
}

static int parse_audio_params(const cJSON *audio, int *sample_rate)
{
    if (audio == NULL) {
        *sample_rate = AI_SAMPLE_RATE;
        return 0;
    }
    if (!cJSON_IsObject(audio)) {
        return -1;
    }
    const cJSON *format = cJSON_GetObjectItem(audio, "format");
    const cJSON *channels = cJSON_GetObjectItem(audio, "channels");
    const cJSON *frame = cJSON_GetObjectItem(audio, "frame_duration");
    const cJSON *rate = cJSON_GetObjectItem(audio, "sample_rate");
    if (!cJSON_IsString(format) || strcmp(format->valuestring, "opus") != 0 ||
        !cJSON_IsNumber(channels) || channels->valueint != 1 ||
        !cJSON_IsNumber(frame) || frame->valueint != AI_FRAME_MS ||
        !cJSON_IsNumber(rate) ||
        (rate->valueint != 16000 && rate->valueint != 24000)) {
        return -1;
    }
    *sample_rate = rate->valueint;
    return 0;
}

static void process_hello(const cJSON *root)
{
    if (ai_state_get() != AI_LINK_HANDSHAKING) {
        return;
    }
    const cJSON *transport = cJSON_GetObjectItem(root, "transport");
    if (transport != NULL &&
        (!cJSON_IsString(transport) ||
         strcmp(transport->valuestring, "websocket") != 0)) {
        request_protocol_failure(ESP_ERR_INVALID_RESPONSE,
            SRV_AI_ERROR_UNSUPPORTED_PARAMS, "AI 握手传输类型不支持");
        return;
    }
    int sample_rate = AI_SAMPLE_RATE;
    if (parse_audio_params(cJSON_GetObjectItem(root, "audio_params"),
            &sample_rate) != 0) {
        request_protocol_failure(ESP_ERR_INVALID_RESPONSE,
            SRV_AI_ERROR_UNSUPPORTED_PARAMS, "AI 音频参数不支持");
        return;
    }
    const cJSON *session = cJSON_GetObjectItem(root, "session_id");
    if (session != NULL && !cJSON_IsString(session)) {
        request_protocol_failure(ESP_ERR_INVALID_RESPONSE,
            SRV_AI_ERROR_PROTOCOL, "AI session_id 无效");
        return;
    }
    set_session_id(cJSON_IsString(session) ? session->valuestring : NULL);

    xSemaphoreTake(s_decoder_lock, portMAX_DELAY);
    esp_err_t ret = configure_decoder_rate(sample_rate);
    xSemaphoreGive(s_decoder_lock);
    if (ret != ESP_OK) {
        request_protocol_failure(ESP_ERR_INVALID_RESPONSE,
            SRV_AI_ERROR_UNSUPPORTED_PARAMS, "AI 解码器配置失败");
        return;
    }
    stop_handshake_timer();
    atomic_store(&s_hello_ok, true);
    atomic_store(&s_error_reported, false);
    flush_rx_queue();
    atomic_fetch_add(&s_epoch, 1);
    const bool wake_pending = atomic_exchange(&s_pending_listen, false);
    const bool begin_pending = atomic_exchange(&s_begin_pending, false);
    if (wake_pending) {
        ai_state_set(AI_LINK_WAITING_COMMAND);
        send_listen_detect(WAKE_WORD_TEXT);
        if (begin_pending) {
            ai_state_set(AI_LINK_LISTENING);
            send_listen(true);
            if (s_tx_task != NULL) {
                xTaskNotifyGive(s_tx_task);
            }
        }
    } else {
        flush_pcm_queue();
        ai_state_set(AI_LINK_IDLE);
    }
    ESP_LOGI(TAG, "server hello accepted, downlink=%dHz", sample_rate);
}

static void process_text(const char *text, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(text, len);
    if (root == NULL) {
        ESP_LOGW(TAG, "invalid protocol JSON");
        return;
    }
    const cJSON *type = cJSON_GetObjectItem(root, "type");
    if (!cJSON_IsString(type)) {
        ESP_LOGW(TAG, "protocol message missing type");
        cJSON_Delete(root);
        return;
    }
    if (strcmp(type->valuestring, "hello") == 0) {
        process_hello(root);
        cJSON_Delete(root);
        return;
    }

    const cJSON *session = cJSON_GetObjectItem(root, "session_id");
    if (cJSON_IsString(session) && session->valuestring[0] != '\0') {
        char current[AI_SESSION_ID_MAX] = {0};
        get_session_id(current, sizeof(current));
        if (current[0] != '\0' && strcmp(current, session->valuestring) != 0) {
            ESP_LOGD(TAG, "ignored message from old session");
            cJSON_Delete(root);
            return;
        }
    }

    const cJSON *state = cJSON_GetObjectItem(root, "state");
    const cJSON *text_obj = cJSON_GetObjectItem(root, "text");
    if (strcmp(type->valuestring, "stt") == 0 && cJSON_IsString(text_obj)) {
        notify_text(SRV_AI_TEXT_STT, text_obj->valuestring);
    } else if (strcmp(type->valuestring, "llm") == 0) {
        const cJSON *emotion = cJSON_GetObjectItem(root, "emotion");
        const char *value = cJSON_IsString(text_obj) ? text_obj->valuestring :
            (cJSON_IsString(emotion) ? emotion->valuestring : NULL);
        if (value != NULL) {
            notify_text(SRV_AI_TEXT_LLM, value);
        }
    } else if (strcmp(type->valuestring, "tts") == 0 &&
               cJSON_IsString(state)) {
        if (strcmp(state->valuestring, "start") == 0) {
            atomic_store(&s_stop_pending, false);
            ai_state_set(AI_LINK_SPEAKING);
            notify_speaking();
        } else if (strcmp(state->valuestring, "stop") == 0) {
            atomic_store(&s_stop_pending, false);
            atomic_store(&s_user_session, false);
            ai_state_set(AI_LINK_IDLE);
            notify_speaking();
        } else if (strcmp(state->valuestring, "sentence_start") == 0 &&
                   cJSON_IsString(text_obj)) {
            notify_text(SRV_AI_TEXT_TTS, text_obj->valuestring);
        }
    }
    cJSON_Delete(root);
}

static void enqueue_rx_audio(const uint8_t *data, size_t len)
{
    if (ai_state_get() != AI_LINK_SPEAKING || len == 0 ||
        len > AI_RX_FRAME_MAX) {
        return;
    }
    xSemaphoreTake(s_rx_queue_lock, portMAX_DELAY);
    if (s_rx_count == AI_RX_QUEUE_FRAMES) {
        s_rx_head = (s_rx_head + 1) % AI_RX_QUEUE_FRAMES;
        s_rx_count--;
        ESP_LOGW(TAG, "audio playback queue full, dropping oldest frame");
    }
    ai_rx_frame_t *frame = &s_rx_frames[s_rx_tail];
    frame->len = (uint16_t)len;
    memcpy(frame->data, data, len);
    s_rx_tail = (s_rx_tail + 1) % AI_RX_QUEUE_FRAMES;
    s_rx_count++;
    xSemaphoreGive(s_rx_queue_lock);
    if (s_rx_task != NULL) {
        xTaskNotifyGive(s_rx_task);
    }
}

static bool pop_rx_frame(ai_rx_frame_t *out)
{
    bool available = false;
    xSemaphoreTake(s_rx_queue_lock, portMAX_DELAY);
    if (s_rx_count > 0) {
        *out = s_rx_frames[s_rx_head];
        s_rx_head = (s_rx_head + 1) % AI_RX_QUEUE_FRAMES;
        s_rx_count--;
        available = true;
    }
    xSemaphoreGive(s_rx_queue_lock);
    return available;
}

static void websocket_event_handler(void *arg, esp_event_base_t base,
                                    int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;
    esp_websocket_event_data_t *event = event_data;
    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ai_state_set(AI_LINK_HANDSHAKING);
        atomic_store(&s_hello_ok, false);
        atomic_store(&s_error_reported, false);
        atomic_store(&s_handshake_timed_out, false);
        s_rx_text_len = 0;
        s_rx_audio_len = 0;
        start_handshake_timer();
        send_hello();
        break;
    case WEBSOCKET_EVENT_DATA:
        if (event == NULL || event->data_len <= 0) {
            break;
        }
        if (event->op_code == 0x1) {
            s_rx_is_audio = false;
        } else if (event->op_code == 0x2) {
            s_rx_is_audio = true;
        } else if (event->op_code != 0x0) {
            break;
        }
        if (!s_rx_is_audio) {
            if (event->payload_offset == 0) {
                s_rx_text_len = 0;
            }
            if ((size_t)event->payload_offset + (size_t)event->data_len >
                    AI_RX_TEXT_MAX ||
                (size_t)event->payload_offset != s_rx_text_len) {
                s_rx_text_len = 0;
                ESP_LOGW(TAG, "text frame too large or fragmented out of order");
                break;
            }
            memcpy(s_rx_text + s_rx_text_len, event->data_ptr,
                (size_t)event->data_len);
            s_rx_text_len += (size_t)event->data_len;
            if (s_rx_text_len == (size_t)event->payload_len) {
                s_rx_text[s_rx_text_len] = '\0';
                process_text(s_rx_text, s_rx_text_len);
                s_rx_text_len = 0;
            }
        } else {
            if (event->payload_offset == 0) {
                s_rx_audio_len = 0;
            }
            if ((size_t)event->payload_offset + (size_t)event->data_len >
                    AI_RX_AUDIO_FRAME_MAX ||
                (size_t)event->payload_offset != s_rx_audio_len) {
                s_rx_audio_len = 0;
                ESP_LOGW(TAG, "audio frame too large or fragmented out of order");
                break;
            }
            memcpy(s_rx_audio + s_rx_audio_len, event->data_ptr,
                (size_t)event->data_len);
            s_rx_audio_len += (size_t)event->data_len;
            if (s_rx_audio_len == (size_t)event->payload_len) {
                enqueue_rx_audio(s_rx_audio, s_rx_audio_len);
                s_rx_audio_len = 0;
            }
        }
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR: {
        ai_link_state_t previous = ai_state_get();
        if (previous == AI_LINK_DISCONNECTED) {
            break;
        }
        stop_handshake_timer();
        bool hello_ok = atomic_load(&s_hello_ok);
        bool active = atomic_exchange(&s_user_session, false);
        ai_state_set(AI_LINK_DISCONNECTED);
        atomic_store(&s_pending_listen, false);
        atomic_store(&s_begin_pending, false);
        atomic_store(&s_stop_pending, false);
        atomic_store(&s_hello_ok, false);
        clear_session_id();
        flush_pcm_queue();
        flush_rx_queue();
        atomic_fetch_add(&s_epoch, 1);
        if (previous == AI_LINK_SPEAKING) {
            notify_speaking();
        }
        if (active) {
            if (hello_ok) {
                report_error_once(SRV_AI_ERROR_DISCONNECTED, "AI 连接已断开");
            } else {
                report_error_once(SRV_AI_ERROR_CONNECTION, "AI 连接失败");
            }
        }
        break;
    }
    default:
        break;
    }
}

static bool pcm_push(const uint8_t *data, size_t len)
{
    const size_t ring_size = AI_PCM_QUEUE_FRAMES * AI_FRAME_PCM_BYTES;
    bool queued = false;
    xSemaphoreTake(s_pcm_lock, portMAX_DELAY);
    while (len > 0) {
        if (s_pcm_count == ring_size) {
            s_pcm_head = (s_pcm_head + AI_FRAME_PCM_BYTES) % ring_size;
            s_pcm_count -= AI_FRAME_PCM_BYTES;
            const int64_t now_ms = esp_timer_get_time() / 1000;
            if (now_ms - s_pcm_drop_log_ms >= 1000) {
                s_pcm_drop_log_ms = now_ms;
                ESP_LOGW(TAG, "PCM queue full, dropping oldest frame");
            }
        }
        size_t room = ring_size - s_pcm_count;
        size_t take = len < room ? len : room;
        size_t first = ring_size - s_pcm_tail;
        if (first > take) {
            first = take;
        }
        memcpy(&s_pcm_ring[s_pcm_tail], data, first);
        if (take > first) {
            memcpy(s_pcm_ring, data + first, take - first);
        }
        s_pcm_tail = (s_pcm_tail + take) % ring_size;
        s_pcm_count += take;
        data += take;
        len -= take;
        if (s_pcm_count >= AI_FRAME_PCM_BYTES) {
            queued = true;
        }
    }
    xSemaphoreGive(s_pcm_lock);
    return queued;
}

static bool pcm_pop_frame(uint8_t *out)
{
    const size_t ring_size = AI_PCM_QUEUE_FRAMES * AI_FRAME_PCM_BYTES;
    bool available = false;
    xSemaphoreTake(s_pcm_lock, portMAX_DELAY);
    if (s_pcm_count >= AI_FRAME_PCM_BYTES) {
        size_t first = ring_size - s_pcm_head;
        if (first > AI_FRAME_PCM_BYTES) {
            first = AI_FRAME_PCM_BYTES;
        }
        memcpy(out, &s_pcm_ring[s_pcm_head], first);
        if (AI_FRAME_PCM_BYTES > first) {
            memcpy(out + first, s_pcm_ring,
                AI_FRAME_PCM_BYTES - first);
        }
        s_pcm_head = (s_pcm_head + AI_FRAME_PCM_BYTES) % ring_size;
        s_pcm_count -= AI_FRAME_PCM_BYTES;
        available = true;
    }
    xSemaphoreGive(s_pcm_lock);
    return available;
}

static void audio_tx_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        if (process_tx_control()) {
            continue;
        }
        int tx_epoch = atomic_load(&s_epoch);
        for (;;) {
            if (ai_state_get() != AI_LINK_LISTENING ||
                tx_epoch != atomic_load(&s_epoch)) {
                break;
            }
            if (!pcm_pop_frame(s_tx_pcm)) {
                if (atomic_exchange(&s_stop_pending, false)) {
                    send_listen(false);
                    if (ai_state_get() == AI_LINK_LISTENING &&
                        tx_epoch == atomic_load(&s_epoch)) {
                        atomic_fetch_add(&s_epoch, 1);
                        ai_state_set(atomic_load(&s_hello_ok)
                            ? AI_LINK_IDLE : AI_LINK_DISCONNECTED);
                    }
                }
                break;
            }
            esp_audio_enc_in_frame_t input = {
                .buffer = s_tx_pcm,
                .len = AI_FRAME_PCM_BYTES,
            };
            esp_audio_enc_out_frame_t output = {
                .buffer = s_tx_encoded,
                .len = AI_OPUS_BUFFER_BYTES,
            };
            esp_audio_err_t ret = esp_opus_enc_process(
                s_encoder, &input, &output);
            if (ret != ESP_AUDIO_ERR_OK || output.encoded_bytes == 0) {
                ESP_LOGW(TAG, "Opus encode failed");
                break;
            }
            int sent = -1;
            xSemaphoreTake(s_client_lock, portMAX_DELAY);
            if (s_client != NULL &&
                esp_websocket_client_is_connected(s_client) &&
                ai_state_get() == AI_LINK_LISTENING &&
                tx_epoch == atomic_load(&s_epoch)) {
                sent = esp_websocket_client_send_bin(
                    s_client, (const char *)s_tx_encoded, output.encoded_bytes,
                    pdMS_TO_TICKS(AI_SEND_TIMEOUT_MS));
            }
            xSemaphoreGive(s_client_lock);
            if (sent != (int)output.encoded_bytes) {
                if (ai_state_get() == AI_LINK_LISTENING &&
                    tx_epoch == atomic_load(&s_epoch)) {
                    ESP_LOGW(TAG, "Opus frame send failed");
                }
                break;
            }
        }
    }
}

static size_t convert_to_stereo_16k(const int16_t *mono, size_t samples,
                                    int sample_rate)
{
    if (samples == 0) {
        return 0;
    }
    size_t frames = (samples * AI_SAMPLE_RATE) / (size_t)sample_rate;
    if (frames > AI_FRAME_SAMPLES) {
        frames = AI_FRAME_SAMPLES;
    }
    for (size_t i = 0; i < frames; i++) {
        uint32_t pos = (uint32_t)(i * (size_t)sample_rate);
        size_t index = pos / AI_SAMPLE_RATE;
        uint32_t frac = pos % AI_SAMPLE_RATE;
        if (index >= samples) {
            index = samples - 1;
        }
        size_t next = index + 1 < samples ? index + 1 : index;
        int32_t a = mono[index];
        int32_t b = mono[next];
        int16_t value = (int16_t)(a + ((b - a) * (int32_t)frac) /
            (int32_t)AI_SAMPLE_RATE);
        s_stereo_pcm[i * 2] = value;
        s_stereo_pcm[i * 2 + 1] = value;
    }
    return frames;
}

static void audio_rx_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        while (pop_rx_frame(s_rx_work)) {
            int epoch = atomic_load(&s_epoch);
            xSemaphoreTake(s_decoder_lock, portMAX_DELAY);
            if (s_decoder == NULL) {
                xSemaphoreGive(s_decoder_lock);
                continue;
            }
            const uint8_t *raw_ptr = s_rx_work->data;
            size_t raw_len = s_rx_work->len;
            while (raw_len > 0 && epoch == atomic_load(&s_epoch)) {
                esp_audio_dec_in_raw_t raw = {
                    .buffer = (uint8_t *)raw_ptr,
                    .len = (uint32_t)raw_len,
                };
                esp_audio_dec_out_frame_t out = {
                    .buffer = (uint8_t *)s_decode_pcm,
                    .len = (uint32_t)(s_decode_pcm_cap * sizeof(int16_t)),
                };
                esp_audio_dec_info_t info = {0};
                esp_audio_err_t ret = esp_opus_dec_decode(
                    s_decoder, &raw, &out, &info);
                if (ret != ESP_AUDIO_ERR_OK || raw.consumed == 0) {
                    break;
                }
                size_t samples = out.decoded_size / sizeof(int16_t);
                size_t frames = convert_to_stereo_16k(
                    s_decode_pcm, samples, s_decoder_rate);
                if (frames > 0 && epoch == atomic_load(&s_epoch)) {
                    (void)bsp_audio_write((const uint8_t *)s_stereo_pcm,
                        frames * 2 * sizeof(int16_t));
                }
                raw_ptr += raw.consumed;
                raw_len -= raw.consumed;
            }
            xSemaphoreGive(s_decoder_lock);
        }
    }
}

static esp_err_t load_endpoint(void)
{
    char url[256] = {0};
    char token[192] = {0};
    size_t url_len = sizeof(url);
    size_t token_len = sizeof(token);
    esp_err_t ret = srv_storage_nvs_get_str(NVS_URL, url, &url_len);
    if (ret != ESP_OK || url_len <= 1 || url[0] == '\0') {
        url_len = strlen(CONFIG_SRV_AI_DEFAULT_WS_URL) + 1;
        if (url_len <= 1 || url_len > sizeof(url)) {
            return ESP_ERR_NOT_FOUND;
        }
        memcpy(url, CONFIG_SRV_AI_DEFAULT_WS_URL, url_len);
    }
    const bool secure = strncmp(url, "wss://", 6) == 0;
#if CONFIG_SRV_AI_ALLOW_INSECURE_WS
    const bool allowed_plain = strncmp(url, "ws://", 5) == 0;
#else
    const bool allowed_plain = false;
#endif
    if (!secure && !allowed_plain) {
        return ESP_ERR_INVALID_ARG;
    }

    ret = srv_storage_nvs_get_str(NVS_TOKEN, token, &token_len);
    if (ret != ESP_OK || token_len <= 1) {
        token[0] = '\0';
        if (strlen(CONFIG_SRV_AI_DEFAULT_TOKEN) < sizeof(token)) {
            strlcpy(token, CONFIG_SRV_AI_DEFAULT_TOKEN, sizeof(token));
        }
    }
    char *new_url = strdup(url);
    char *new_token = strdup(token);
    if (new_url == NULL || new_token == NULL) {
        free(new_url);
        free(new_token);
        return ESP_ERR_NO_MEM;
    }
    free(s_url);
    free(s_token);
    s_url = new_url;
    s_token = new_token;
    int written = snprintf(s_headers, sizeof(s_headers),
        "Protocol-Version: 1\r\nDevice-Id: %s\r\nClient-Id: %s\r\n"
        "Authorization: Bearer %s\r\n",
        srv_ai_identity_get_mac(), srv_ai_identity_get_uuid(), s_token);
    if (written < 0 || (size_t)written >= sizeof(s_headers)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t srv_ai_init(const srv_ai_callbacks_t *callbacks, void *ctx)
{
    if (callbacks == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    s_callbacks = *callbacks;
    s_callback_ctx = ctx;
    s_client_lock = xSemaphoreCreateMutex();
    s_pcm_lock = xSemaphoreCreateMutex();
    s_session_lock = xSemaphoreCreateMutex();
    s_decoder_lock = xSemaphoreCreateMutex();
    s_rx_queue_lock = xSemaphoreCreateMutex();
    if (s_client_lock == NULL || s_pcm_lock == NULL ||
        s_session_lock == NULL || s_decoder_lock == NULL ||
        s_rx_queue_lock == NULL) {
        (void)srv_ai_deinit();
        return ESP_ERR_NO_MEM;
    }
    s_pcm_ring = alloc_psram(AI_PCM_QUEUE_FRAMES * AI_FRAME_PCM_BYTES);
    s_tx_pcm = alloc_psram(AI_FRAME_PCM_BYTES);
    s_tx_encoded = alloc_psram(AI_OPUS_BUFFER_BYTES);
    s_rx_frames = alloc_psram(AI_RX_QUEUE_FRAMES * sizeof(ai_rx_frame_t));
    s_rx_work = alloc_psram(sizeof(ai_rx_frame_t));
    s_rx_text = alloc_psram(AI_RX_TEXT_MAX + 1);
    s_rx_audio = alloc_psram(AI_RX_AUDIO_FRAME_MAX);
    s_decode_pcm_cap = (size_t)AI_MAX_DOWNLINK_RATE * AI_FRAME_MS / 1000;
    s_decode_pcm = alloc_psram(s_decode_pcm_cap * sizeof(int16_t));
    s_stereo_pcm_cap = (size_t)AI_FRAME_SAMPLES * 2;
    s_stereo_pcm = alloc_psram(s_stereo_pcm_cap * sizeof(int16_t));
    if (s_pcm_ring == NULL || s_tx_pcm == NULL || s_tx_encoded == NULL ||
        s_rx_frames == NULL || s_rx_work == NULL || s_rx_text == NULL ||
        s_rx_audio == NULL || s_decode_pcm == NULL || s_stereo_pcm == NULL) {
        (void)srv_ai_deinit();
        return ESP_ERR_NO_MEM;
    }

    esp_opus_enc_config_t enc_cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
    enc_cfg.sample_rate = AI_SAMPLE_RATE;
    enc_cfg.channel = 1;
    enc_cfg.bits_per_sample = 16;
    enc_cfg.bitrate = 24000;
    enc_cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS;
    enc_cfg.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    enc_cfg.complexity = 3;
    if (esp_opus_enc_open(&enc_cfg, sizeof(enc_cfg), &s_encoder) !=
        ESP_AUDIO_ERR_OK) {
        (void)srv_ai_deinit();
        return ESP_FAIL;
    }
    if (open_decoder(AI_SAMPLE_RATE) != ESP_OK) {
        (void)srv_ai_deinit();
        return ESP_FAIL;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = handshake_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ai_handshake",
    };
    if (esp_timer_create(&timer_args, &s_handshake_timer) != ESP_OK) {
        (void)srv_ai_deinit();
        return ESP_FAIL;
    }
    /* esp_audio_codec recommends ~40 KB for encoder and ~20 KB for decoder. */
    if (xTaskCreatePinnedToCoreWithCaps(audio_tx_task, "ai_tx", 40 * 1024,
            NULL, 6, &s_tx_task, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS ||
        xTaskCreatePinnedToCoreWithCaps(audio_rx_task, "ai_rx", 20 * 1024,
            NULL, 5, &s_rx_task, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        (void)srv_ai_deinit();
        return ESP_ERR_NO_MEM;
    }
    ai_state_set(AI_LINK_DISCONNECTED);
    atomic_store(&s_pending_listen, false);
    atomic_store(&s_begin_pending, false);
    atomic_store(&s_hello_ok, false);
    atomic_store(&s_error_reported, false);
    atomic_store(&s_fail_pending, false);
    atomic_store(&s_stop_pending, false);
    atomic_store(&s_user_session, false);
    return ESP_OK;
}

esp_err_t srv_ai_deinit(void)
{
    stop_handshake_timer();
    if (s_handshake_timer != NULL) {
        (void)esp_timer_delete(s_handshake_timer);
        s_handshake_timer = NULL;
    }
    destroy_client();
    if (s_tx_task != NULL) {
        vTaskDeleteWithCaps(s_tx_task);
        s_tx_task = NULL;
    }
    if (s_rx_task != NULL) {
        vTaskDeleteWithCaps(s_rx_task);
        s_rx_task = NULL;
    }
    if (s_encoder != NULL) {
        esp_opus_enc_close(s_encoder);
        s_encoder = NULL;
    }
    close_decoder();
    free(s_url);
    s_url = NULL;
    free(s_token);
    s_token = NULL;
    heap_caps_free(s_pcm_ring);
    s_pcm_ring = NULL;
    heap_caps_free(s_tx_pcm);
    s_tx_pcm = NULL;
    heap_caps_free(s_tx_encoded);
    s_tx_encoded = NULL;
    heap_caps_free(s_rx_frames);
    s_rx_frames = NULL;
    heap_caps_free(s_rx_work);
    s_rx_work = NULL;
    heap_caps_free(s_rx_text);
    s_rx_text = NULL;
    heap_caps_free(s_rx_audio);
    s_rx_audio = NULL;
    heap_caps_free(s_decode_pcm);
    s_decode_pcm = NULL;
    heap_caps_free(s_stereo_pcm);
    s_stereo_pcm = NULL;
    if (s_client_lock != NULL) { vSemaphoreDelete(s_client_lock); s_client_lock = NULL; }
    if (s_pcm_lock != NULL) { vSemaphoreDelete(s_pcm_lock); s_pcm_lock = NULL; }
    if (s_session_lock != NULL) { vSemaphoreDelete(s_session_lock); s_session_lock = NULL; }
    if (s_decoder_lock != NULL) { vSemaphoreDelete(s_decoder_lock); s_decoder_lock = NULL; }
    if (s_rx_queue_lock != NULL) { vSemaphoreDelete(s_rx_queue_lock); s_rx_queue_lock = NULL; }
    ai_state_set(AI_LINK_DISCONNECTED);
    s_pcm_head = s_pcm_tail = s_pcm_count = 0;
    atomic_store(&s_begin_pending, false);
    atomic_store(&s_stop_pending, false);
    atomic_store(&s_user_session, false);
    s_rx_head = s_rx_tail = s_rx_count = 0;
    s_rx_text_len = s_rx_audio_len = 0;
    clear_session_id();
    return ESP_OK;
}

static esp_err_t open_client(bool listen_when_ready)
{
    if (s_encoder == NULL || s_decoder == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    destroy_client();

    esp_err_t ret = load_endpoint();
    if (ret != ESP_OK) {
        return ret;
    }
    const esp_websocket_client_config_t cfg = {
        .uri = s_url,
        .headers = s_headers,
        .buffer_size = 2048,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_reconnect = false,
        .enable_close_reconnect = true,
        .task_core_id_set = true,
        .task_core_id = 0,
        .task_prio = 5,
        .task_name = "ai_ws",
        .task_stack = 6144,
        .reconnect_timeout_ms = 1000,
        .network_timeout_ms = 10000,
    };
    esp_websocket_client_handle_t new_client = esp_websocket_client_init(&cfg);
    if (new_client == NULL) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_client_lock, portMAX_DELAY);
    s_client = new_client;
    xSemaphoreGive(s_client_lock);
    atomic_store(&s_pending_listen, listen_when_ready);
    atomic_store(&s_begin_pending, false);
    atomic_store(&s_stop_pending, false);
    atomic_store(&s_hello_ok, false);
    atomic_store(&s_error_reported, false);
    atomic_store(&s_user_session, listen_when_ready);
    ai_state_set(AI_LINK_CONNECTING);
    ret = esp_websocket_register_events(
        new_client, WEBSOCKET_EVENT_ANY, websocket_event_handler, NULL);
    if (ret == ESP_OK) {
        ret = esp_websocket_client_start(new_client);
    }
    if (ret != ESP_OK) {
        destroy_client();
        atomic_store(&s_pending_listen, false);
        atomic_store(&s_begin_pending, false);
        atomic_store(&s_user_session, false);
        ai_state_set(AI_LINK_DISCONNECTED);
        return ret;
    }
    return ESP_OK;
}

esp_err_t srv_ai_prepare(void)
{
    if (s_encoder == NULL || s_decoder == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_client_lock, portMAX_DELAY);
    esp_websocket_client_handle_t client = s_client;
    bool connected = client != NULL && esp_websocket_client_is_connected(client);
    xSemaphoreGive(s_client_lock);
    ai_link_state_t state = ai_state_get();
    if (connected || (client != NULL &&
        (state == AI_LINK_CONNECTING || state == AI_LINK_HANDSHAKING))) {
        return ESP_OK;
    }
    return open_client(false);
}

esp_err_t srv_ai_start_session(void)
{
    if (s_encoder == NULL || s_decoder == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_client_lock, portMAX_DELAY);
    esp_websocket_client_handle_t client = s_client;
    bool connected = client != NULL && esp_websocket_client_is_connected(client);
    xSemaphoreGive(s_client_lock);
    ai_link_state_t state = ai_state_get();
    if (client != NULL &&
        (state == AI_LINK_CONNECTING || state == AI_LINK_HANDSHAKING)) {
        atomic_store(&s_pending_listen, true);
        atomic_store(&s_begin_pending, false);
        atomic_store(&s_stop_pending, false);
        atomic_store(&s_user_session, true);
        return ESP_OK;
    }
    if (connected) {
        if (state == AI_LINK_SPEAKING) {
            send_abort("wake_word_detected");
        }
        flush_pcm_queue();
        flush_rx_queue();
        atomic_store(&s_stop_pending, false);
        atomic_store(&s_user_session, true);
        atomic_fetch_add(&s_epoch, 1);
        ai_state_set(AI_LINK_WAITING_COMMAND);
        send_listen_detect(WAKE_WORD_TEXT);
        return ESP_OK;
    }
    if (client != NULL) {
        destroy_client();
    }
    return open_client(true);
}

esp_err_t srv_ai_begin_listening(void)
{
    ai_link_state_t state = ai_state_get();
    if (state == AI_LINK_LISTENING) {
        return ESP_OK;
    }
    if ((state == AI_LINK_CONNECTING || state == AI_LINK_HANDSHAKING) &&
        atomic_load(&s_pending_listen)) {
        atomic_store(&s_begin_pending, true);
        return ESP_OK;
    }
    if (state != AI_LINK_WAITING_COMMAND && state != AI_LINK_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }
    flush_pcm_queue();
    atomic_store(&s_stop_pending, false);
    atomic_store(&s_user_session, true);
    atomic_fetch_add(&s_epoch, 1);
    ai_state_set(AI_LINK_LISTENING);
    send_listen(true);
    if (s_tx_task != NULL) {
        xTaskNotifyGive(s_tx_task);
    }
    return ESP_OK;
}

esp_err_t srv_ai_stop_session(void)
{
    stop_handshake_timer();
    xSemaphoreTake(s_client_lock, portMAX_DELAY);
    esp_websocket_client_handle_t client = s_client;
    if (client != NULL && esp_websocket_client_is_connected(client) &&
        ai_state_get() == AI_LINK_LISTENING) {
        cJSON *root = cJSON_CreateObject();
        add_session_id(root);
        cJSON_AddStringToObject(root, "type", "listen");
        cJSON_AddStringToObject(root, "state", "stop");
        char *json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (json != NULL) {
            (void)esp_websocket_client_send_text(
                client, json, strlen(json), pdMS_TO_TICKS(500));
            cJSON_free(json);
        }
    }
    xSemaphoreGive(s_client_lock);
    atomic_store(&s_begin_pending, false);
    atomic_store(&s_stop_pending, false);
    atomic_store(&s_user_session, false);
    fail_session(ESP_OK, SRV_AI_ERROR_NONE, "");
    destroy_client();
    return ESP_OK;
}

esp_err_t srv_ai_stop_listening(void)
{
    ai_link_state_t state = ai_state_get();
    bool handshake_pending = atomic_load(&s_pending_listen);
    if (state == AI_LINK_WAITING_COMMAND) {
        atomic_store(&s_begin_pending, false);
        ai_state_set(AI_LINK_IDLE);
        return ESP_OK;
    }
    if (state == AI_LINK_LISTENING ||
        ((state == AI_LINK_CONNECTING || state == AI_LINK_HANDSHAKING) &&
         handshake_pending)) {
        atomic_store(&s_stop_pending, true);
        if (s_tx_task != NULL) {
            xTaskNotifyGive(s_tx_task);
        }
    }
    return ESP_OK;
}

void srv_ai_clear_active_session(void)
{
    atomic_store(&s_user_session, false);
    if (ai_state_get() == AI_LINK_WAITING_COMMAND) {
        atomic_store(&s_pending_listen, false);
        atomic_store(&s_begin_pending, false);
        ai_state_set(AI_LINK_IDLE);
    }
}

esp_err_t srv_ai_abort_speaking(const char *reason)
{
    esp_websocket_client_handle_t client = NULL;
    xSemaphoreTake(s_client_lock, portMAX_DELAY);
    client = s_client;
    xSemaphoreGive(s_client_lock);
    if (client != NULL && esp_websocket_client_is_connected(client)) {
        send_abort(reason);
    }
    atomic_store(&s_stop_pending, false);
    flush_pcm_queue();
    flush_rx_queue();
    atomic_fetch_add(&s_epoch, 1);
    ai_link_state_t state = ai_state_get();
    if (state == AI_LINK_SPEAKING || state == AI_LINK_LISTENING) {
        ai_state_set(client != NULL && esp_websocket_client_is_connected(client)
            ? AI_LINK_IDLE : AI_LINK_DISCONNECTED);
        notify_speaking();
    }
    return ESP_OK;
}

bool srv_ai_is_session_active(void)
{
    ai_link_state_t state = ai_state_get();
    return state == AI_LINK_CONNECTING || state == AI_LINK_HANDSHAKING ||
        state == AI_LINK_WAITING_COMMAND || state == AI_LINK_LISTENING;
}

bool srv_ai_is_speaking(void)
{
    return ai_state_get() == AI_LINK_SPEAKING;
}

esp_err_t srv_ai_send_pcm(const void *pcm, size_t len)
{
    if (pcm == NULL || (len % sizeof(int16_t)) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_encoder == NULL || s_pcm_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    ai_link_state_t state = ai_state_get();
    if (state != AI_LINK_LISTENING) {
        if ((state == AI_LINK_CONNECTING || state == AI_LINK_HANDSHAKING) &&
            atomic_load(&s_begin_pending) &&
            !atomic_load(&s_stop_pending)) {
            bool queued = pcm_push((const uint8_t *)pcm, len);
            if (queued && s_tx_task != NULL) {
                xTaskNotifyGive(s_tx_task);
            }
        }
        return ESP_OK;
    }
    if (atomic_load(&s_stop_pending)) {
        return ESP_OK;
    }
    bool queued = pcm_push((const uint8_t *)pcm, len);
    if (queued && s_tx_task != NULL) {
        xTaskNotifyGive(s_tx_task);
    }
    return ESP_OK;
}

esp_err_t srv_ai_set_endpoint(const char *url, const char *token)
{
    if (url == NULL || token == NULL ||
        (strncmp(url, "wss://", 6) != 0 &&
#if CONFIG_SRV_AI_ALLOW_INSECURE_WS
         strncmp(url, "ws://", 5) != 0
#else
         false
#endif
        )) {
        return ESP_ERR_INVALID_ARG;
    }
    char *new_url = strdup(url);
    char *new_token = strdup(token);
    if (new_url == NULL || new_token == NULL) {
        free(new_url);
        free(new_token);
        return ESP_ERR_NO_MEM;
    }
    fail_session(ESP_OK, SRV_AI_ERROR_NONE, "");
    destroy_client();
    free(s_url);
    free(s_token);
    s_url = new_url;
    s_token = new_token;
    esp_err_t ret = srv_storage_nvs_set_str(NVS_URL, url);
    if (ret == ESP_OK) {
        ret = srv_storage_nvs_set_str(NVS_TOKEN, token);
    }
    if (ret == ESP_OK) {
        ret = srv_storage_nvs_set_str(NVS_SOURCE, "manual");
    }
    return ret;
}

esp_err_t srv_ai_clear_endpoint(void)
{
    fail_session(ESP_OK, SRV_AI_ERROR_NONE, "");
    destroy_client();
    free(s_url);
    s_url = NULL;
    free(s_token);
    s_token = NULL;
    esp_err_t ret = srv_storage_nvs_set_str(NVS_URL, "");
    if (ret == ESP_OK) {
        ret = srv_storage_nvs_set_str(NVS_TOKEN, "");
    }
    if (ret == ESP_OK) {
        ret = srv_storage_nvs_set_str(NVS_SOURCE, "");
    }
    return ret;
}
