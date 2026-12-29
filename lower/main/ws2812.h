#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Конфігурація матриці/стрічки WS2812
#define WS2812_STRIP1_MAX_LEDS 120  // WLED1 (GPIO11): рама / новорічна гірлянда (до 120 діодів)
#define WS2812_MATRIX_WIDTH    8
#define WS2812_MATRIX_HEIGHT   8
#define WS2812_MAX_LEDS        64   // WLED2 (GPIO12): матриця 8x8 або простий задній стоп (до 64 діодів)
#define WS2812_MAX_BRIGHT_PCT  50   // стеля яскравості для безпеки 2А понижайки
#define WS2812_POWER_BUDGET_MA 1600 // динамічний ліміт струму на ОБИДВІ лінії (2А БЖ із запасом 400 мА)

typedef enum {
    WLED1_OFF     = 0,
    WLED1_STATIC  = 1,
    WLED1_RAINBOW = 2,  // плавне переливання кольору
    WLED1_GARLAND = 3,  // новорічна гірлянда
    WLED1_BREATHE = 4,  // плавне дихання заданим кольором
} ws2812_wled1_mode_t;

typedef enum {
    WLED2_OFF         = 0,
    WLED2_MATRIX_8X8  = 1,  // матриця 8x8: сердечко (габарит) / стоп / стрілки поворотів
    WLED2_SIMPLE_TAIL = 2,  // простий задній стоп / габарит (довільна к-сть діодів)
} ws2812_wled2_mode_t;

typedef struct {
    uint8_t wled1_mode;    // ws2812_wled1_mode_t
    uint8_t wled1_count;   // 1..WS2812_STRIP1_MAX_LEDS
    uint8_t wled1_bright;  // 5..100%
    uint8_t wled2_mode;    // ws2812_wled2_mode_t
    uint8_t wled2_count;   // 1..WS2812_MAX_LEDS (для WLED2_SIMPLE_TAIL)
    uint8_t wled2_bright;  // 5..100%
    uint8_t wled2_zigzag;  // 1 = змійка (serpentine), 0 = рядкова (progressive)
    uint8_t wled_swap;     // 0 = WLED1->GPIO11, WLED2->GPIO12; 1 = поміняти піни місцями
} ws2812_cfg_t;

esp_err_t ws2812_init(void);
esp_err_t ws2812_set_color(uint8_t r, uint8_t g, uint8_t b);
void      ws2812_set_config(const ws2812_cfg_t *cfg);
void      ws2812_get_config(ws2812_cfg_t *out);
uint16_t  ws2812_get_est_ma(void);  // оцінка сумарного струму WLED1+WLED2 (мА)
esp_err_t ws2812_set_strip1(uint32_t index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_set_strip2(uint32_t index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_set_board_rgb(uint8_t r, uint8_t g, uint8_t b);
esp_err_t ws2812_clear_board(void);
esp_err_t ws2812_refresh_all(void);
esp_err_t ws2812_clear_all(void);

// ── Матриця 8x8 та обидві стрічки (20 Гц тік анімації) ──
void ws2812_matrix_clear(void);
void ws2812_matrix_set_pixel(int x, int y, uint8_t r, uint8_t g, uint8_t b);
void ws2812_matrix_fill(uint8_t r, uint8_t g, uint8_t b);
void ws2812_matrix_draw_heart(uint8_t r, uint8_t g, uint8_t b);
void ws2812_matrix_draw_brake(bool active);
void ws2812_matrix_draw_turn(int dir, int frame); // dir: 1=L, 2=R, 3=BOTH
void ws2812_matrix_render(void);
void ws2812_tick(bool braking, int turn_sig);        // 20 Гц: WLED1 + WLED2
void ws2812_matrix_tick(bool braking, int turn_sig); // сумісний аліас -> ws2812_tick

#ifdef __cplusplus
}
#endif
