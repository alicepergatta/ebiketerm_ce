#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// Реєструє хук перехоплення кадру в драйвері дисплея
void screenshot_init(lv_disp_t *disp);

// Запускає зняття скріншоту: інвалідує екран, синхронно малює всі смуги (bands)
// та стрімить їх у Base64 через stdout
void screenshot_capture(void);

#ifdef __cplusplus
}
#endif
