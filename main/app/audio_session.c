#include "app/audio_session.h"
#include "app/state_machine.h"
#include "bsp/audio.h"
#include "srv/ai/ai.h"
#include "srv/ai/activation.h"
#include "srv/event/event.h"
#include "srv/power/power.h"
#include "ui/ui.h"
#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "model_path.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define REF_SAMPLES 8192
#define LISTEN_TIMEOUT_MS (3 * 60 * 1000)
#define RESPONSE_TIMEOUT_MS (15 * 1000)
#define WAKE_COMMAND_DELAY_MS 300

static const char *TAG = "app.audio";
static esp_afe_sr_data_t *s_afe_data;
static const esp_afe_sr_iface_t *s_afe;
static srmodel_list_t *s_models;
static TaskHandle_t s_feed_task;
static TaskHandle_t s_fetch_task;
static SemaphoreHandle_t s_ref_lock;
static int16_t *s_ref;
static int16_t *s_feed_buf;
static int16_t *s_mic_buf;
static int s_feed_samples;
static int s_feed_channels;
static size_t s_ref_read;
static size_t s_ref_count;
static atomic_bool s_listening;
static atomic_bool s_waiting_command;
static atomic_bool s_conversation_active;
static atomic_bool s_auto_listen_requested;
static atomic_bool s_ai_speaking_event;
static atomic_bool s_session_busy;
static atomic_bool s_listen_timeout;
static atomic_bool s_response_timeout;
static atomic_bool s_wake_consumed;
static atomic_bool s_prepare_requested;
static esp_timer_handle_t s_listen_timer;
static esp_timer_handle_t s_response_timer;
static bool s_heard_speech;
static int64_t s_vad_ignore_until_us;
static int64_t s_command_arm_at_us;

static void playback_reference(const int16_t *pcm, size_t frames, void *ctx)
{
    (void)ctx;
    if (pcm == NULL || frames == 0 || s_ref_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_ref_lock, portMAX_DELAY);
    for (size_t i = 0; i < frames; i++) {
        int16_t mono = (int16_t)((pcm[i * 2] + pcm[i * 2 + 1]) / 2);
        if (s_ref_count == REF_SAMPLES) {
            s_ref_read = (s_ref_read + 1) % REF_SAMPLES;
            s_ref_count--;
        }
        size_t write = (s_ref_read + s_ref_count) % REF_SAMPLES;
        s_ref[write] = mono;
        s_ref_count++;
    }
    xSemaphoreGive(s_ref_lock);
}

static int16_t take_reference_sample(void)
{
    int16_t sample = 0;
    xSemaphoreTake(s_ref_lock, portMAX_DELAY);
    if (s_ref_count > 0) {
        sample = s_ref[s_ref_read];
        s_ref_read = (s_ref_read + 1) % REF_SAMPLES;
        s_ref_count--;
    }
    xSemaphoreGive(s_ref_lock);
    return sample;
}

static void on_ai_text(srv_ai_text_source_t source,
                       const char *text, void *ctx)
{
    (void)ctx;
    atomic_store(&s_conversation_active, true);
    atomic_store(&s_response_timeout, false);
    if (s_response_timer != NULL) {
        (void)esp_timer_stop(s_response_timer);
    }
    (void)ui_show_message(text, 8000);
    if (source == SRV_AI_TEXT_STT) {
        (void)app_state_machine_post_event(APP_EVT_ASR_DONE);
    } else if (source == SRV_AI_TEXT_LLM) {
        (void)app_state_machine_post_event(APP_EVT_LLM_DONE);
    }
}

static void on_ai_state(bool speaking, void *ctx)
{
    (void)ctx;
    s_heard_speech = false;
    atomic_store(&s_waiting_command, false);
    atomic_store(&s_listening, false);
    atomic_store(&s_wake_consumed, false);
    atomic_store(&s_response_timeout, false);
    if (s_response_timer != NULL) {
        (void)esp_timer_stop(s_response_timer);
    }
    if (speaking) {
        atomic_store(&s_ai_speaking_event, true);
        atomic_store(&s_conversation_active, true);
        atomic_store(&s_auto_listen_requested, false);
        if (s_listen_timer != NULL) {
            (void)esp_timer_stop(s_listen_timer);
        }
    } else {
        const bool was_speaking =
            atomic_exchange(&s_ai_speaking_event, false);
        if (s_listen_timer != NULL) {
            (void)esp_timer_stop(s_listen_timer);
        }
        if (was_speaking && atomic_load(&s_conversation_active)) {
            atomic_store(&s_auto_listen_requested, true);
        } else if (atomic_exchange(&s_session_busy, false)) {
            srv_power_busy_release(SRV_POWER_BUSY_AI_SESSION);
        }
        (void)app_state_machine_post_event(APP_EVT_TTS_DONE);
    }
}

static void listen_timer_cb(void *arg)
{
    (void)arg;
    atomic_store(&s_listen_timeout, true);
}

static void start_listen_timer(void)
{
    if (s_listen_timer == NULL) {
        return;
    }
    (void)esp_timer_stop(s_listen_timer);
    atomic_store(&s_listen_timeout, false);
    (void)esp_timer_start_once(s_listen_timer,
        (uint64_t)LISTEN_TIMEOUT_MS * 1000);
}

static void stop_listen_timer(void)
{
    if (s_listen_timer != NULL) {
        (void)esp_timer_stop(s_listen_timer);
    }
    atomic_store(&s_listen_timeout, false);
}

static void response_timer_cb(void *arg)
{
    (void)arg;
    atomic_store(&s_response_timeout, true);
}

static void start_response_timer(void)
{
    if (s_response_timer == NULL) {
        return;
    }
    (void)esp_timer_stop(s_response_timer);
    atomic_store(&s_response_timeout, false);
    (void)esp_timer_start_once(s_response_timer,
        (uint64_t)RESPONSE_TIMEOUT_MS * 1000);
}

static void stop_response_timer(void)
{
    if (s_response_timer != NULL) {
        (void)esp_timer_stop(s_response_timer);
    }
    atomic_store(&s_response_timeout, false);
}

static void on_ai_service_ready(srv_event_id_t id, void *data, void *ctx)
{
    (void)id;
    (void)data;
    (void)ctx;
    atomic_store(&s_prepare_requested, true);
}

static void start_wake_session(void)
{
    s_heard_speech = false;
    s_command_arm_at_us = esp_timer_get_time() +
        (int64_t)WAKE_COMMAND_DELAY_MS * 1000LL;
    stop_response_timer();
    atomic_store(&s_conversation_active, true);
    atomic_store(&s_auto_listen_requested, false);
    atomic_store(&s_ai_speaking_event, false);
    atomic_store(&s_listening, false);
    atomic_store(&s_waiting_command, true);
    atomic_store(&s_session_busy, true);
    atomic_store(&s_wake_consumed, true);
    (void)srv_power_busy_acquire(SRV_POWER_BUSY_AI_SESSION);
    start_listen_timer();
}

static void finish_capture(bool timed_out)
{
    const bool was_listening = atomic_exchange(&s_listening, false);
    const bool was_waiting = atomic_exchange(&s_waiting_command, false);
    if (!was_listening && !was_waiting) {
        return;
    }
    s_heard_speech = false;
    atomic_store(&s_wake_consumed, false);
    stop_listen_timer();
    (void)srv_ai_stop_listening();
    if (timed_out) {
        atomic_store(&s_conversation_active, false);
        atomic_store(&s_auto_listen_requested, false);
        srv_ai_clear_active_session();
        if (atomic_exchange(&s_session_busy, false)) {
            srv_power_busy_release(SRV_POWER_BUSY_AI_SESSION);
        }
        (void)ui_show_message("对话已结束", 1500);
        (void)app_state_machine_post_event(APP_EVT_TIMEOUT);
    } else if (was_listening) {
        start_response_timer();
    }
}

static void on_ai_error(srv_ai_error_t error, const char *message, void *ctx)
{
    (void)ctx;
    if (error == SRV_AI_ERROR_NONE) {
        return;
    }
    atomic_store(&s_listening, false);
    atomic_store(&s_waiting_command, false);
    atomic_store(&s_conversation_active, false);
    atomic_store(&s_auto_listen_requested, false);
    atomic_store(&s_ai_speaking_event, false);
    atomic_store(&s_wake_consumed, false);
    s_heard_speech = false;
    stop_listen_timer();
    stop_response_timer();
    if (atomic_exchange(&s_session_busy, false)) {
        srv_power_busy_release(SRV_POWER_BUSY_AI_SESSION);
    }
    srv_ai_activation_note_connection_failure(error);
    (void)ui_show_message(message != NULL && message[0] != '\0'
        ? message : "AI 服务异常", 5000);
    (void)app_state_machine_post_event(APP_EVT_TIMEOUT);
}

static void show_ai_start_error(esp_err_t ret)
{
    char text[128] = {0};
    char detail[96] = {0};
    char code[32] = {0};
    srv_ai_activation_state_t state = srv_ai_activation_get_state();
    switch (state) {
    case SRV_AI_ACTIVATION_WAITING_NETWORK:
        strlcpy(text, "请先配置 Wi-Fi", sizeof(text));
        break;
    case SRV_AI_ACTIVATION_REQUESTING:
        strlcpy(text, "正在连接小智服务", sizeof(text));
        break;
    case SRV_AI_ACTIVATION_REQUIRED:
        if (srv_ai_activation_get_code(code, sizeof(code)) == ESP_OK) {
            snprintf(text, sizeof(text), "小智激活码\n%s", code);
        } else {
            strlcpy(text, "请在小智控制台激活设备", sizeof(text));
        }
        break;
    case SRV_AI_ACTIVATION_ERROR:
        if (srv_ai_activation_get_message(detail, sizeof(detail)) == ESP_OK &&
            detail[0] != '\0') {
            snprintf(text, sizeof(text), "AI 服务错误\n%s", detail);
        } else {
            snprintf(text, sizeof(text), "AI 服务错误\n%s",
                esp_err_to_name(ret));
        }
        break;
    case SRV_AI_ACTIVATION_READY:
        snprintf(text, sizeof(text), "AI 服务连接失败\n%s",
            esp_err_to_name(ret));
        break;
    default:
        strlcpy(text, "AI 服务尚未就绪", sizeof(text));
        break;
    }
    (void)ui_show_message(text,
        state == SRV_AI_ACTIVATION_REQUIRED ? 0 : 5000);
}

static void *alloc_prefer_psram(size_t size)
{
    void *ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr == NULL) {
        ptr = malloc(size);
    }
    return ptr;
}

static void audio_feed_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (srv_power_is_sleeping()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        esp_err_t ret = bsp_audio_read((uint8_t *)s_mic_buf,
            (size_t)s_feed_samples * 2 * sizeof(int16_t));
        if (ret != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        for (int i = 0; i < s_feed_samples; i++) {
            int16_t *frame = s_feed_buf + (size_t)i * s_feed_channels;
            if (s_feed_channels >= 4) {
                frame[0] = s_mic_buf[i * 2];
                frame[1] = s_mic_buf[i * 2 + 1];
                frame[2] = 0;
                frame[3] = take_reference_sample();
                for (int c = 4; c < s_feed_channels; c++) {
                    frame[c] = 0;
                }
            } else {
                for (int c = 0; c < s_feed_channels; c++) {
                    frame[c] = s_mic_buf[i * 2 + (c < 2 ? c : 0)];
                }
            }
        }

        if (s_afe->feed(s_afe_data, s_feed_buf) < 0) {
            continue;
        }
    }
}

static void audio_fetch_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (atomic_exchange(&s_prepare_requested, false) &&
            srv_ai_activation_get_state() == SRV_AI_ACTIVATION_READY) {
            esp_err_t ret = srv_ai_prepare();
            if (ret != ESP_OK) {
                ESP_LOGD(TAG, "AI pre-connect deferred: %s",
                    esp_err_to_name(ret));
            }
        }
        if (atomic_exchange(&s_listen_timeout, false)) {
            if (atomic_load(&s_listening) && !srv_ai_is_speaking()) {
                finish_capture(true);
            }
        }
        if (atomic_exchange(&s_response_timeout, false)) {
            (void)srv_ai_abort_speaking("response_timeout");
            srv_ai_clear_active_session();
            if (atomic_exchange(&s_session_busy, false)) {
                srv_power_busy_release(SRV_POWER_BUSY_AI_SESSION);
            }
            (void)ui_show_message("AI 响应超时", 3000);
            (void)app_state_machine_post_event(APP_EVT_TIMEOUT);
        }
        if (atomic_exchange(&s_auto_listen_requested, false)) {
            if (atomic_load(&s_conversation_active)) {
                esp_err_t ret = srv_ai_begin_listening();
                if (ret == ESP_OK) {
                    s_heard_speech = false;
                    s_vad_ignore_until_us = esp_timer_get_time() +
                        250LL * 1000LL;
                    atomic_store(&s_waiting_command, false);
                    atomic_store(&s_listening, true);
                    atomic_store(&s_wake_consumed, true);
                    start_listen_timer();
                    (void)app_state_machine_post_event(APP_EVT_WAKE_WORD);
                } else {
                    ESP_LOGW(TAG, "continue conversation failed: %s",
                        esp_err_to_name(ret));
                    atomic_store(&s_conversation_active, false);
                    if (atomic_exchange(&s_session_busy, false)) {
                        srv_power_busy_release(SRV_POWER_BUSY_AI_SESSION);
                    }
                    (void)app_state_machine_post_event(APP_EVT_TIMEOUT);
                }
            }
        }
        if (srv_power_is_sleeping()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        afe_fetch_result_t *result =
            s_afe->fetch_with_delay(s_afe_data, pdMS_TO_TICKS(200));
        if (result == NULL || result->ret_value != ESP_OK) {
            continue;
        }

        if (result->wakeup_state == WAKENET_DETECTED &&
            !atomic_exchange(&s_wake_consumed, true)) {
            ESP_LOGI(TAG, "wake word detected");
            app_state_t previous_state = app_state_machine_get_state();
            if (previous_state == APP_STATE_LISTENING) {
                continue;
            }
            if (srv_ai_is_speaking() || srv_ai_is_session_active()) {
                (void)srv_ai_abort_speaking("wake_word_detected");
            }
            esp_err_t ret = srv_ai_start_session();
            if (ret != ESP_OK) {
                atomic_store(&s_listening, false);
                atomic_store(&s_waiting_command, false);
                atomic_store(&s_conversation_active, false);
                atomic_store(&s_auto_listen_requested, false);
                atomic_store(&s_wake_consumed, false);
                if (atomic_exchange(&s_session_busy, false)) {
                    srv_power_busy_release(SRV_POWER_BUSY_AI_SESSION);
                }
                show_ai_start_error(ret);
                continue;
            }
            start_wake_session();
            (void)ui_show_message("我在听", 1500);
            if (previous_state == APP_STATE_THINKING ||
                previous_state == APP_STATE_SPEAKING) {
                (void)app_state_machine_post_event(APP_EVT_TIMEOUT);
            }
            (void)app_state_machine_post_event(APP_EVT_WAKE_WORD);
        }

        if (atomic_load(&s_waiting_command) && result->data_size > 0 &&
            esp_timer_get_time() >= s_command_arm_at_us) {
            esp_err_t ret = srv_ai_begin_listening();
            if (ret == ESP_OK) {
                atomic_store(&s_waiting_command, false);
                atomic_store(&s_listening, true);
                s_heard_speech = false;
                s_vad_ignore_until_us = esp_timer_get_time() +
                    250LL * 1000LL;
                start_listen_timer();
            }
        }

        if (atomic_load(&s_listening) && result->data_size > 0) {
            (void)srv_ai_send_pcm(result->data, (size_t)result->data_size);
            bool vad_ready = esp_timer_get_time() >= s_vad_ignore_until_us;
            if (vad_ready && result->vad_state == VAD_SPEECH) {
                if (!s_heard_speech) {
                    s_heard_speech = true;
                    start_listen_timer();
                }
            } else if (vad_ready && s_heard_speech) {
                finish_capture(false);
            }
        }
    }
}

esp_err_t app_audio_session_init(void)
{
    if (s_afe_data != NULL) {
        return ESP_OK;
    }

    s_models = esp_srmodel_init("model");
    if (s_models == NULL) {
        ESP_LOGE(TAG, "no ESP-SR model partition");
        return ESP_ERR_NOT_FOUND;
    }

    afe_config_t *cfg = afe_config_init(
        "MMNR", s_models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (cfg == NULL) {
        (void)app_audio_session_deinit();
        return ESP_FAIL;
    }
    cfg->aec_init = true;
    cfg->wakenet_init = true;
    cfg->se_init = true;
    cfg->vad_init = true;
    cfg->agc_init = true;
    cfg->vad_mode = VAD_MODE_2;
    cfg->vad_min_speech_ms = 128;
    cfg->vad_min_noise_ms = 500;
    cfg->wakenet_mode = DET_MODE_95;
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    cfg = afe_config_check(cfg);
    s_afe = esp_afe_handle_from_config(cfg);
    if (s_afe == NULL) {
        afe_config_free(cfg);
        (void)app_audio_session_deinit();
        return ESP_FAIL;
    }
    s_afe_data = s_afe->create_from_config(cfg);
    afe_config_free(cfg);
    if (s_afe_data == NULL) {
        (void)app_audio_session_deinit();
        return ESP_ERR_NO_MEM;
    }

    s_ref = alloc_prefer_psram(REF_SAMPLES * sizeof(int16_t));
    if (s_ref == NULL) {
        ESP_LOGE(TAG, "playback reference buffer allocation failed");
        (void)app_audio_session_deinit();
        return ESP_ERR_NO_MEM;
    }
    memset(s_ref, 0, REF_SAMPLES * sizeof(int16_t));

    s_ref_lock = xSemaphoreCreateMutex();
    if (s_ref_lock == NULL) {
        (void)app_audio_session_deinit();
        return ESP_ERR_NO_MEM;
    }

    s_feed_samples = s_afe->get_feed_chunksize(s_afe_data);
    s_feed_channels = s_afe->get_feed_channel_num(s_afe_data);
    s_feed_buf = alloc_prefer_psram(
        (size_t)s_feed_samples * s_feed_channels * sizeof(int16_t));
    s_mic_buf = heap_caps_malloc(
        (size_t)s_feed_samples * 2 * sizeof(int16_t),
        MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (s_feed_buf == NULL || s_mic_buf == NULL) {
        ESP_LOGE(TAG, "audio buffers allocation failed (feed=%p mic=%p)",
            s_feed_buf, s_mic_buf);
        (void)app_audio_session_deinit();
        return ESP_ERR_NO_MEM;
    }
    bsp_audio_set_playback_callback(playback_reference, NULL);

    const srv_ai_callbacks_t callbacks = {
        .text = on_ai_text,
        .state = on_ai_state,
        .error = on_ai_error,
    };
    esp_err_t ret = srv_ai_init(&callbacks, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AI service init: %s", esp_err_to_name(ret));
        (void)app_audio_session_deinit();
        return ret;
    }
    ret = srv_event_subscribe(
        SRV_EVENT_AI_SERVICE_READY, on_ai_service_ready, NULL);
    if (ret != ESP_OK) {
        (void)app_audio_session_deinit();
        return ret;
    }
    if (srv_ai_activation_get_state() == SRV_AI_ACTIVATION_READY) {
        atomic_store(&s_prepare_requested, true);
    }
    const esp_timer_create_args_t timer_args = {
        .callback = listen_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "listen_timeout",
    };
    if (esp_timer_create(&timer_args, &s_listen_timer) != ESP_OK) {
        ESP_LOGE(TAG, "listen timer create failed");
        (void)app_audio_session_deinit();
        return ESP_FAIL;
    }
    const esp_timer_create_args_t response_timer_args = {
        .callback = response_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "response_timeout",
    };
    if (esp_timer_create(&response_timer_args, &s_response_timer) != ESP_OK) {
        ESP_LOGE(TAG, "response timer create failed");
        (void)app_audio_session_deinit();
        return ESP_FAIL;
    }
    if (xTaskCreatePinnedToCoreWithCaps(audio_feed_task, "audio_feed",
            8192, NULL, 9, &s_feed_task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "audio feed task create failed");
        (void)app_audio_session_deinit();
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCoreWithCaps(audio_fetch_task, "audio_fetch",
            8192, NULL, 7, &s_fetch_task, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "audio fetch task create failed");
        (void)app_audio_session_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t app_audio_session_deinit(void)
{
    (void)srv_event_unsubscribe(
        SRV_EVENT_AI_SERVICE_READY, on_ai_service_ready);
    bsp_audio_set_playback_callback(NULL, NULL);
    stop_listen_timer();
    if (s_listen_timer != NULL) {
        (void)esp_timer_delete(s_listen_timer);
        s_listen_timer = NULL;
    }
    stop_response_timer();
    if (s_response_timer != NULL) {
        (void)esp_timer_delete(s_response_timer);
        s_response_timer = NULL;
    }
    atomic_store(&s_listening, false);
    atomic_store(&s_waiting_command, false);
    atomic_store(&s_conversation_active, false);
    atomic_store(&s_auto_listen_requested, false);
    atomic_store(&s_ai_speaking_event, false);
    atomic_store(&s_session_busy, false);
    atomic_store(&s_wake_consumed, false);
    atomic_store(&s_prepare_requested, false);
    s_heard_speech = false;

    if (s_fetch_task != NULL) {
        vTaskDeleteWithCaps(s_fetch_task);
        s_fetch_task = NULL;
    }
    if (s_feed_task != NULL) {
        vTaskDeleteWithCaps(s_feed_task);
        s_feed_task = NULL;
    }
    (void)srv_ai_deinit();
    if (s_ref_lock != NULL) {
        vSemaphoreDelete(s_ref_lock);
        s_ref_lock = NULL;
    }
    free(s_feed_buf);
    s_feed_buf = NULL;
    free(s_mic_buf);
    s_mic_buf = NULL;
    s_feed_samples = 0;
    s_feed_channels = 0;
    if (s_afe_data != NULL && s_afe != NULL) {
        s_afe->destroy(s_afe_data);
        s_afe_data = NULL;
    }
    if (s_models != NULL) {
        esp_srmodel_deinit(s_models);
        s_models = NULL;
    }
    free(s_ref);
    s_ref = NULL;
    s_ref_read = 0;
    s_ref_count = 0;
    return ESP_OK;
}

esp_err_t app_audio_session_start_wake_word(void)
{
    esp_err_t ret = srv_ai_start_session();
    if (ret != ESP_OK) {
        atomic_store(&s_listening, false);
        atomic_store(&s_conversation_active, false);
        atomic_store(&s_session_busy, false);
        show_ai_start_error(ret);
        return ret;
    }
    start_wake_session();
    return ret;
}

esp_err_t app_audio_session_start_listen(void)
{
    esp_err_t ret = srv_ai_start_session();
    if (ret != ESP_OK) {
        atomic_store(&s_listening, false);
        atomic_store(&s_conversation_active, false);
        atomic_store(&s_session_busy, false);
        show_ai_start_error(ret);
        return ret;
    }
    start_wake_session();
    return ret;
}

esp_err_t app_audio_session_send_audio(const uint8_t *data, size_t len)
{
    return srv_ai_send_pcm(data, len);
}
