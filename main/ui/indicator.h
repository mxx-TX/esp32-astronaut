#ifndef SVC_INDICATOR_H
#define SVC_INDICATOR_H
#include "esp_err.h"
typedef enum { UI_INDICATOR_OFF, UI_INDICATOR_ON, UI_INDICATOR_SLOW, UI_INDICATOR_FAST, UI_INDICATOR_BREATHE } ui_indicator_mode_t;
esp_err_t ui_indicator_set(ui_indicator_mode_t mode);

esp_err_t ui_indicator_init(void);

#endif
