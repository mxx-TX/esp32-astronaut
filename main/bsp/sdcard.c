#include "board.h"
#include "sdcard.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"



static const char *TAG = "bsp.sdcard";
static sdmmc_card_t *s_card;

esp_err_t bsp_sdcard_init(void)
{
    if (s_card != NULL) { return ESP_OK; }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = BSP_BOARD_SD_SLOT;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;   //20MHz

    sdmmc_slot_config_t slot_cfg = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_cfg.clk = BSP_BOARD_SD_CLK_GPIO;
    slot_cfg.cmd = BSP_BOARD_SD_CMD_GPIO;
    slot_cfg.d0 = BSP_BOARD_SD_D0_GPIO;
    slot_cfg.width = 1;
    slot_cfg.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    const esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,   //格式化分配时的簇大小
    };
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(BSP_BOARD_SD_MOUNT_POINT, &host, &slot_cfg, &mount_cfg, &s_card);
    if (ret != ESP_OK) {
        s_card = NULL;
        ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(ret));
        return ret;
    }
    sdmmc_card_print_info(stdout, s_card);
    return ESP_OK;
}

esp_err_t bsp_sdcard_deinit(void)
{
    if (s_card == NULL) { return ESP_OK; }
    sdmmc_card_t *card = s_card;
    esp_err_t ret = esp_vfs_fat_sdcard_unmount(BSP_BOARD_SD_MOUNT_POINT, card);
    if (ret == ESP_OK) { s_card = NULL; }
    return ret;
}
