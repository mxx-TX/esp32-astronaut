#ifndef MAIN_SRV_AI_IDENTITY_H
#define MAIN_SRV_AI_IDENTITY_H

#include "esp_err.h"

esp_err_t srv_ai_identity_init(void);
const char *srv_ai_identity_get_uuid(void);
const char *srv_ai_identity_get_mac(void);

#endif
