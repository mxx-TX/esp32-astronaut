#include "srv/audio/audio.h"
#include "freertos/FreeRTOS.h"
#include "bsp/audio.h"
#include "srv/event/event.h"

static void pm_deep_sleep_handler(srv_event_id_t id, void *data, void *ctx)
{
    (void)id; (void)data; (void)ctx;
    /* I2S 会在深睡掉电后重新初始化 */
    
}

esp_err_t srv_audio_play(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    (void)timeout_ms;
    return bsp_audio_write(data, len);
}
esp_err_t srv_audio_record(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    (void)timeout_ms;
    esp_err_t ret = bsp_audio_read(buf, len);
    return ret;
}
esp_err_t srv_audio_set_vol(int pct)
{
    return bsp_audio_set_volume(pct);
}

esp_err_t srv_audio_init(void)
{
    return srv_event_subscribe(SRV_EVENT_PM_DEEP_SLEEP, pm_deep_sleep_handler, NULL);
}
