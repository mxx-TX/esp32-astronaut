#include "srv/power/power.h"
#include "srv/power/power_rtc.h"
#include "srv/event/event.h"
#include "bsp/board.h"
#include "bsp/lcd.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_rom_crc.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/* Low-power tuning is deferred; keep the device responsive during development. */
#define ACTIVE_TO_IDLE_MS   (5 * 60 * 1000)
#define IDLE_TO_SLEEP_MS    (10 * 60 * 1000)
#define SLEEP_TO_DEEP_MS    (60 * 60 * 1000)

static const char *TAG = "srv.power";

typedef enum {
    SRV_POWER_STATE_ACTIVE,
    SRV_POWER_STATE_IDLE,
    SRV_POWER_STATE_LIGHT_SLEEP,
} power_state_t;

static atomic_int s_state = SRV_POWER_STATE_ACTIVE;
static atomic_uint_least32_t s_busy_reasons;
static int64_t s_last_activity_ms;
static esp_pm_lock_handle_t s_cpu_max_lock;
static esp_pm_lock_handle_t s_no_light_sleep_lock;
static bool s_locks_acquired;

RTC_DATA_ATTR srv_power_rtc_data_t g_srv_power_rtc;

static void acquire_active_locks(void)
{
    if (s_locks_acquired) {
        return;
    }
    (void)esp_pm_lock_acquire(s_cpu_max_lock);
    (void)esp_pm_lock_acquire(s_no_light_sleep_lock);
    s_locks_acquired = true;
}

static void release_cpu_lock(void)
{
    if (s_cpu_max_lock != NULL) {
        (void)esp_pm_lock_release(s_cpu_max_lock);
    }
}

static void release_no_sleep_lock(void)
{
    if (!s_locks_acquired) {
        return;
    }
    (void)esp_pm_lock_release(s_no_light_sleep_lock);
    s_locks_acquired = false;
}

void srv_power_activity(void)
{
    s_last_activity_ms = esp_timer_get_time() / 1000;
    const power_state_t old = atomic_exchange(
        &s_state, SRV_POWER_STATE_ACTIVE);
    acquire_active_locks();
    if (old != SRV_POWER_STATE_ACTIVE) {
        (void)bsp_lcd_set_backlight(100);
        srv_event_post(SRV_EVENT_PM_WAKE, NULL);
    }
}

void srv_power_request_deep_sleep(void)
{
    s_last_activity_ms = 0;
}

esp_err_t srv_power_busy_acquire(srv_power_busy_t reason)
{
    if ((uint32_t)reason == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    srv_power_activity();
    atomic_fetch_or(&s_busy_reasons, (uint32_t)reason);
    return ESP_OK;
}

void srv_power_busy_release(srv_power_busy_t reason)
{
    atomic_fetch_and(&s_busy_reasons, ~(uint32_t)reason);
    srv_power_activity();
}

bool srv_power_is_sleeping(void)
{
    return atomic_load(&s_state) == SRV_POWER_STATE_LIGHT_SLEEP;
}

static void rtc_save(void)
{
    g_srv_power_rtc.magic = SRV_POWER_RTC_MAGIC;
    g_srv_power_rtc.boot_mode = 1;
    g_srv_power_rtc.wakeup_count++;
    g_srv_power_rtc.crc32 = esp_rom_crc32_le(
        UINT32_MAX,
        (const uint8_t *)&g_srv_power_rtc,
        offsetof(srv_power_rtc_data_t, crc32));
}

static void enter_deep_sleep(void)
{
    if (atomic_load(&s_busy_reasons) != 0) {
        return;
    }
    ESP_LOGI(TAG, "entering deep sleep");
    (void)bsp_lcd_set_backlight(0);
    srv_event_post(SRV_EVENT_PM_DEEP_SLEEP, NULL);
    vTaskDelay(pdMS_TO_TICKS(100));
    rtc_save();
    esp_sleep_enable_ext0_wakeup(BSP_BOARD_TOUCH_INT_GPIO, 0);
    esp_deep_sleep_start();
}

static void power_task(void *arg)
{
    (void)arg;
    const power_state_t initial = SRV_POWER_STATE_ACTIVE;
    atomic_store(&s_state, initial);

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (gpio_get_level(BSP_BOARD_TOUCH_INT_GPIO) == 0) {
            srv_power_activity();
        }

        const uint32_t busy = atomic_load(&s_busy_reasons);
        const int64_t now = esp_timer_get_time() / 1000;
        const power_state_t state = atomic_load(&s_state);

        switch (state) {
        case SRV_POWER_STATE_ACTIVE:
            if (busy == 0 && now - s_last_activity_ms >= ACTIVE_TO_IDLE_MS) {
                atomic_store(&s_state, SRV_POWER_STATE_IDLE);
                release_cpu_lock();
                (void)bsp_lcd_set_backlight(5);
                srv_event_post(SRV_EVENT_PM_IDLE, NULL);
            }
            break;
        case SRV_POWER_STATE_IDLE:
            if (busy == 0 && now - s_last_activity_ms >= IDLE_TO_SLEEP_MS) {
                atomic_store(&s_state, SRV_POWER_STATE_LIGHT_SLEEP);
                (void)bsp_lcd_set_backlight(0);
                release_no_sleep_lock();
                srv_event_post(SRV_EVENT_PM_SLEEP, NULL);
            }
            break;
        case SRV_POWER_STATE_LIGHT_SLEEP:
            if (busy == 0 && now - s_last_activity_ms >= SLEEP_TO_DEEP_MS) {
                enter_deep_sleep();
            }
            break;
        }
    }
}

esp_err_t srv_power_init(void)
{
#if !CONFIG_PM_ENABLE
    return ESP_ERR_NOT_SUPPORTED;
#else
    const esp_pm_config_t cfg = {
        .max_freq_mhz = 240,
        .min_freq_mhz = 40,
        .light_sleep_enable = true,
    };
    esp_err_t ret = esp_pm_configure(&cfg);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "srv_power_cpu",
        &s_cpu_max_lock);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "srv_power_no_ls",
        &s_no_light_sleep_lock);
    if (ret != ESP_OK) {
        return ret;
    }
    s_last_activity_ms = esp_timer_get_time() / 1000;
    gpio_pullup_en(BSP_BOARD_TOUCH_INT_GPIO);
    acquire_active_locks();
    return ESP_OK;
#endif
}

esp_err_t srv_power_start(void)
{
    return xTaskCreate(power_task, "srv_power", 3072, NULL, 2, NULL) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}
