#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "driver/twai.h"

void can_ota_init(void);
void can_ota_boot_check(void);
bool can_ota_is_active(void);
void can_ota_rx_frame(const twai_message_t &msg);
bool can_ota_ui_tick(void);   // викликати з ui_tick_cb (контекст lvgl_task); true = активний OTA-екран
