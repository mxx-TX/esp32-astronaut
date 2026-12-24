#ifndef SVC_PM_RTC_H
#define SVC_PM_RTC_H
#include <stdint.h>

#define SRV_POWER_RTC_MAGIC  0x504D444C  /* "PMDL" */

typedef struct {
    uint32_t    magic;          /* SRV_POWER_RTC_MAGIC */
    uint32_t    boot_mode;      /* 0=cold boot 1=deep sleep wake */
    uint32_t    wakeup_count;   /* deep sleep wakeup count */
    uint32_t    crc32;          /* checksum */
} srv_power_rtc_data_t;

extern srv_power_rtc_data_t g_srv_power_rtc;
#endif