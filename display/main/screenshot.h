#pragma once
#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// Реєструє хук перехоплення кадру в драйвері дисплея
void screenshot_init(lv_disp_t *disp);

// Запускає зняття скріншоту по USB Serial (Base64 через stdout)
void screenshot_capture(void);

// Обробник вхідних CAN-кадрів EBT_ID_SNAP_CMD (0x1E2) від Lower
void screenshot_can_rx_frame(const uint8_t data[8]);

// Опитування відкладених дистанційних кнопок / mock-команд (викликати з buttons_task поза lvgl_port_lock)
void screenshot_remote_poll(void);

#ifdef __cplusplus
}
#endif
