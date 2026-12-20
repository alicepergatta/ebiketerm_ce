#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Конфігурація матриці/стрічки WS2812
#define WS2812_MATRIX_WIDTH   8
#define WS2812_MATRIX_HEIGHT  8
#define WS2812_MAX_LEDS       64   // резерв під 8x8 матрицю на STRIP2

esp_err_t ws2812_init(void);
esp_err_t ws2812_set_color(uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_set_strip1(uint32_t index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_set_strip2(uint32_t index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_set_board_rgb(uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_clear_board(void);
esp_err_t ws2812_refresh_all(void);
esp_err_t ws2812_clear_all(void);

// ── Матриця WS2812 (стоп-сигнал, анімовані стрілки поворотів) ──
void ws2812_matrix_clear(void);
void ws2812_matrix_set_pixel(int x, int y, uint8_t r, uint8_t g, uint8_t b);
void ws2812_matrix_fill(uint8_t r, uint8_t g, uint8_t b);
void ws2812_matrix_draw_brake(bool active);
void ws2812_matrix_draw_turn(int dir, int frame); // dir: 1=L, 2=R, 3=BOTH
void ws2812_matrix_render(void);
void ws2812_matrix_tick(bool braking, int turn_sig); // ~20 Гц тік анімації

#ifdef __cplusplus
}
#endif
