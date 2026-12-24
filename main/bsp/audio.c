#include "bsp/audio.h"
#include "bsp/board.h"
#include "esp_codec_dev_defaults.h"
#include "esp_codec_dev.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "bsp.audio";

static i2s_chan_handle_t s_tx;
static i2s_chan_handle_t s_rx;
static const audio_codec_data_if_t *s_data_if;
static const audio_codec_ctrl_if_t *s_speaker_ctrl;   /* I2C 控制接口 */
static const audio_codec_ctrl_if_t *s_mic_ctrl;
static const audio_codec_gpio_if_t *s_gpio_if;
static const audio_codec_if_t *s_speaker_codec;
static const audio_codec_if_t *s_mic_codec;
static esp_codec_dev_handle_t s_speaker;
static esp_codec_dev_handle_t s_mic;
static bsp_audio_playback_cb_t s_playback_callback;
static void *s_playback_ctx;



static void audio_release(void)
{
    if (s_speaker != NULL) {
        esp_codec_dev_close(s_speaker);
        esp_codec_dev_delete(s_speaker);
        s_speaker = NULL;
    }
    if (s_mic != NULL) {
        esp_codec_dev_close(s_mic);
        esp_codec_dev_delete(s_mic);
        s_mic = NULL;
    }
    if (s_speaker_codec != NULL) {
        audio_codec_delete_codec_if(s_speaker_codec);
        s_speaker_codec = NULL;
    }
    if (s_mic_codec != NULL) {
        audio_codec_delete_codec_if(s_mic_codec);
        s_mic_codec = NULL;
    }
    if (s_speaker_ctrl != NULL) {
        audio_codec_delete_ctrl_if(s_speaker_ctrl);
        s_speaker_ctrl = NULL;
    }
    if (s_mic_ctrl != NULL) {
        audio_codec_delete_ctrl_if(s_mic_ctrl);
        s_mic_ctrl = NULL;
    }
    if (s_gpio_if != NULL) {
        audio_codec_delete_gpio_if(s_gpio_if);
        s_gpio_if = NULL;
    }
    if (s_data_if != NULL) {
        audio_codec_delete_data_if(s_data_if);
        s_data_if = NULL;
    }
    if (s_tx != NULL) {
        i2s_channel_disable(s_tx);
    }
    if (s_rx != NULL) {
        i2s_channel_disable(s_rx);
    }
    if (s_tx != NULL) {
        i2s_del_channel(s_tx);
        s_tx = NULL;
    }
    if (s_rx != NULL) {
        i2s_del_channel(s_rx);
        s_rx = NULL;
    }
    gpio_set_level(BSP_BOARD_PA_EN_GPIO, 0);
}

esp_err_t bsp_audio_init(void)
{
    if (s_speaker != NULL && s_mic != NULL) {
        return ESP_OK;
    }
    if (bsp_board_i2c() == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    const i2s_chan_config_t channel_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(BSP_BOARD_I2S_PORT, I2S_ROLE_MASTER);
    esp_err_t ret = i2s_new_channel(&channel_cfg, &s_tx, &s_rx);  /* 配置两个硬件I2S操作通道 */
    if (ret != ESP_OK) {
        goto fail;
    }

    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BSP_BOARD_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BSP_BOARD_I2S_MCLK_GPIO,
            .bclk = BSP_BOARD_I2S_BCLK_GPIO,
            .ws = BSP_BOARD_I2S_WS_GPIO,
            .dout = BSP_BOARD_I2S_DOUT_GPIO,
            .din = BSP_BOARD_I2S_DIN_GPIO,
        },
    };
    ESP_GOTO_ON_ERROR(i2s_channel_init_std_mode(s_tx, &std_cfg), fail, TAG, "TX init");
    ESP_GOTO_ON_ERROR(i2s_channel_init_std_mode(s_rx, &std_cfg), fail, TAG, "RX init");

    audio_codec_i2s_cfg_t data_cfg = {
        .port = BSP_BOARD_I2S_PORT,
        .rx_handle = s_rx,
        .tx_handle = s_tx,
    };
    s_data_if = audio_codec_new_i2s_data(&data_cfg);
    if (s_data_if == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    s_gpio_if = audio_codec_new_gpio();
    if (s_gpio_if == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    /* ES8311 */
    audio_codec_i2c_cfg_t speaker_ctrl_cfg = {
        .port = BSP_BOARD_I2C_PORT,
        .addr = BSP_BOARD_ES8311_ADDR << 1,  /* 7位地址 0写1读*/
        .bus_handle = bsp_board_i2c(),
        .clock_speed_hz = BSP_BOARD_I2C_SPEED_HZ,
    };
    s_speaker_ctrl = audio_codec_new_i2c_ctrl(&speaker_ctrl_cfg);
    if (s_speaker_ctrl == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    es8311_codec_cfg_t speaker_cfg = {
        .ctrl_if = s_speaker_ctrl,
        .gpio_if = s_gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = BSP_BOARD_PA_EN_GPIO,
        .pa_reverted = false,
        .use_mclk = true,
        .hw_gain = {
            .pa_voltage = 3.3,
            .codec_dac_voltage = 3.3,
        },
    };
    s_speaker_codec = es8311_codec_new(&speaker_cfg);
    if (s_speaker_codec == NULL) {
        ret = ESP_FAIL;
        goto fail;
    }
    esp_codec_dev_cfg_t speaker_dev_cfg = {
        .codec_if = s_speaker_codec,
        .data_if = s_data_if,
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
    };
    s_speaker = esp_codec_dev_new(&speaker_dev_cfg);
    if (s_speaker == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    /* ES7210 */
    audio_codec_i2c_cfg_t mic_ctrl_cfg = {
        .port = BSP_BOARD_I2C_PORT,
        .addr = BSP_BOARD_ES7210_ADDR << 1,
        .bus_handle = bsp_board_i2c(),
        .clock_speed_hz = BSP_BOARD_I2C_SPEED_HZ,
    };
    s_mic_ctrl = audio_codec_new_i2c_ctrl(&mic_ctrl_cfg);
    if (s_mic_ctrl == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    es7210_codec_cfg_t mic_cfg = {
        .ctrl_if = s_mic_ctrl,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2,
    };
    s_mic_codec = es7210_codec_new(&mic_cfg);
    if (s_mic_codec == NULL) {
        ret = ESP_FAIL;
        goto fail;
    }
    esp_codec_dev_cfg_t mic_dev_cfg = {
        .codec_if = s_mic_codec,
        .data_if = s_data_if,
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
    };
    s_mic = esp_codec_dev_new(&mic_dev_cfg);
    if (s_mic == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    esp_codec_dev_sample_info_t format = {
        .bits_per_sample = 16,
        .channel = 2,
        .sample_rate = BSP_BOARD_AUDIO_SAMPLE_RATE,
        .mclk_multiple = 0,
    };

    ESP_GOTO_ON_ERROR(i2s_channel_enable(s_tx), fail, TAG, "TX enable");
    ESP_GOTO_ON_ERROR(i2s_channel_enable(s_rx), fail, TAG, "RX enable");
    ESP_GOTO_ON_ERROR(esp_codec_dev_open(s_speaker, &format), fail, TAG, "speaker open");
    ESP_GOTO_ON_ERROR(esp_codec_dev_open(s_mic, &format), fail, TAG, "microphone open");
    ESP_GOTO_ON_ERROR(esp_codec_dev_set_out_vol(s_speaker, 60), fail, TAG, "volume");
    ESP_GOTO_ON_ERROR(esp_codec_dev_set_in_gain(s_mic, 20.0f), fail, TAG, "microphone gain");

    ESP_LOGI(TAG, "ES8311/ES7210 ready, %d Hz stereo",
        BSP_BOARD_AUDIO_SAMPLE_RATE);
    return ESP_OK;

fail:
    audio_release();
    return ret;
}

esp_err_t bsp_audio_deinit(void)
{
    if (s_speaker == NULL && s_mic == NULL) {
        return ESP_OK;
    }
    audio_release();
    return ESP_OK;
}

esp_err_t bsp_audio_set_volume(int vol_percent)
{
    if (s_speaker == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_codec_dev_set_out_vol(s_speaker, vol_percent);
}

esp_err_t bsp_audio_set_mic_gain(int gain_db)
{
    if (s_mic == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_codec_dev_set_in_gain(s_mic, (float)gain_db);
}

esp_err_t bsp_audio_set_mute(bool mute)
{
    if (s_speaker == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_codec_dev_set_out_mute(s_speaker, mute);
}


//播放 把 PCM 数据送到喇叭
esp_err_t bsp_audio_write(const uint8_t *data, size_t len)
{
    if (s_speaker == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (data == NULL || len == 0 || (len % 4) != 0) {   //一帧 16 bit 立体声 = 2 字节 × 2 声道 = 4 字节
        return ESP_ERR_INVALID_ARG;
    }
    if (s_playback_callback != NULL) {  //PCM 播放通知回调
        s_playback_callback((const int16_t *)data, len / 4, s_playback_ctx);
    }
    int ret = esp_codec_dev_write(s_speaker, (void *)data, (int)len);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }

    return ESP_OK;
}

esp_err_t bsp_audio_read(uint8_t *data, size_t len)
{
    if (s_mic == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (data == NULL || len == 0 || (len % 4) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    int ret = esp_codec_dev_read(s_mic, data, (int)len);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }

    return ESP_OK;
}

void bsp_audio_set_playback_callback(bsp_audio_playback_cb_t callback, void *ctx)
{
    s_playback_callback = callback;
    s_playback_ctx = ctx;
}


