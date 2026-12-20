#pragma once
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ws2812_init(void);
esp_err_t ws2812_set_color(uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_clear(void);

#ifdef __cplusplus
}
#endif
