#include "app/system_policy.h"
#include "srv/power/power_rtc.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_sleep.h"
#include <stddef.h>

static const char *TAG = "app.system";
static bool s_resumed;

esp_err_t app_system_init(void)
{
    s_resumed = false;
    if ((esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_EXT0)) != 0 &&
        g_srv_power_rtc.magic == SRV_POWER_RTC_MAGIC) {
        uint32_t crc = esp_rom_crc32_le(
            UINT32_MAX, (const uint8_t *)&g_srv_power_rtc, offsetof(srv_power_rtc_data_t, crc32));
        s_resumed = crc == g_srv_power_rtc.crc32;
    }
    g_srv_power_rtc.magic = 0;
    if (s_resumed) {
        ESP_LOGI(TAG, "restored after deep sleep, count=%lu",
            (unsigned long)g_srv_power_rtc.wakeup_count);
    }
    return ESP_OK;
}

bool app_system_resumed_from_sleep(void)
{
    return s_resumed;
}
