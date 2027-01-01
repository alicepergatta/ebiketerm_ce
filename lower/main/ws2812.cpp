#include "ws2812.h"
#include "config.h"
#include "led_strip.h"
#include "esp_log.h"
#include <string.h>
#include <math.h>

static const char *TAG = "WS2812";
static led_strip_handle_t s_strip1 = NULL;
static led_strip_handle_t s_strip2 = NULL;
static led_strip_handle_t s_strip_board = NULL;

static uint8_t s_user_r = 0;
static uint8_t s_user_g = 120;
static uint8_t s_user_b = 255;

static ws2812_cfg_t s_cfg = {
    .wled1_mode   = WLED1_RAINBOW,
    .wled1_count  = 1,
    .wled1_bright = 25,
    .wled2_mode   = WLED2_MATRIX_8X8,
    .wled2_count  = 8,
    .wled2_bright = 20,
    .wled2_zigzag = 1,
    .wled_swap    = 0,
};

static inline led_strip_handle_t strip_for_wled1(void) { return s_cfg.wled_swap ? s_strip2 : s_strip1; }
static inline led_strip_handle_t strip_for_wled2(void) { return s_cfg.wled_swap ? s_strip1 : s_strip2; }

typedef struct { uint8_t r, g, b; } ws2812_pixel_t;
static ws2812_pixel_t s_strip1_fb[WS2812_STRIP1_MAX_LEDS] = {};
static ws2812_pixel_t s_matrix_fb[WS2812_MAX_LEDS] = {};
static uint8_t  s_strip1_prev_count = 0;
static uint8_t  s_strip2_prev_count = 0;
static uint16_t s_last_est_ma       = 0;

static inline uint8_t scale_pct(uint8_t val, uint8_t pct) {
    return (uint8_t)(((uint16_t)val * (uint16_t)pct) / 100u);
}

// Швидке цілочисельне HSV (h: 0..255, s: 0..255, v: 0..255) -> RGB
static void hsv_to_rgb(uint8_t h, uint8_t s, uint8_t v, uint8_t *r, uint8_t *g, uint8_t *b) {
    if (s == 0) { *r = *g = *b = v; return; }
    uint8_t region = h / 43;
    uint8_t rem    = (uint8_t)((h - (region * 43)) * 6);
    uint8_t p = (uint8_t)(((uint16_t)v * (255 - s)) >> 8);
    uint8_t q = (uint8_t)(((uint16_t)v * (255 - (((uint16_t)s * rem) >> 8))) >> 8);
    uint8_t t = (uint8_t)(((uint16_t)v * (255 - (((uint16_t)s * (255 - rem)) >> 8))) >> 8);
    switch (region) {
        case 0:  *r = v; *g = t; *b = p; break;
        case 1:  *r = q; *g = v; *b = p; break;
        case 2:  *r = p; *g = v; *b = t; break;
        case 3:  *r = p; *g = q; *b = v; break;
        case 4:  *r = t; *g = p; *b = v; break;
        default: *r = v; *g = p; *b = q; break;
    }
}

void ws2812_set_config(const ws2812_cfg_t *cfg) {
    if (!cfg) return;
    ws2812_cfg_t c = *cfg;
    if (c.wled1_mode > WLED1_BREATHE) c.wled1_mode = WLED1_RAINBOW;
    if (c.wled1_count < 1) c.wled1_count = 1;
    if (c.wled1_count > WS2812_STRIP1_MAX_LEDS) c.wled1_count = WS2812_STRIP1_MAX_LEDS;
    if (c.wled1_bright < 5) c.wled1_bright = 5;
    if (c.wled1_bright > WS2812_MAX_BRIGHT_PCT) c.wled1_bright = WS2812_MAX_BRIGHT_PCT;

    if (c.wled2_mode > WLED2_SIMPLE_TAIL) c.wled2_mode = WLED2_MATRIX_8X8;
    if (c.wled2_count < 1) c.wled2_count = 1;
    if (c.wled2_count > WS2812_MAX_LEDS) c.wled2_count = WS2812_MAX_LEDS;
    if (c.wled2_bright < 5) c.wled2_bright = 5;
    if (c.wled2_bright > WS2812_MAX_BRIGHT_PCT) c.wled2_bright = WS2812_MAX_BRIGHT_PCT;
    c.wled2_zigzag = c.wled2_zigzag ? 1 : 0;
    c.wled_swap    = c.wled_swap ? 1 : 0;

    if (c.wled_swap != s_cfg.wled_swap) {
        if (s_strip1) led_strip_clear(s_strip1);
        if (s_strip2) led_strip_clear(s_strip2);
        s_strip1_prev_count = 0;
        s_strip2_prev_count = 0;
    }
    s_cfg = c;
}

void ws2812_get_config(ws2812_cfg_t *out) {
    if (out) *out = s_cfg;
}

uint16_t ws2812_get_est_ma(void) {
    return s_last_est_ma;
}

esp_err_t ws2812_init(void) {
    // ESP32-S3 має 4 RMT TX-блоки по 48 символів і 1 DMA TX-канал:
    //   • WLED2 (GPIO12): DMA (1 блок + 256 симв. у RAM) — залізобетонний таймінг для довгих стрічок / матриці 8x8
    //   • WLED1 (GPIO11): 2 блоки (96 символів) — удвічі менше переривань, запас під навантаження CAN/Wi-Fi
    //   • BOARD_RGB (GPIO48): 1 блок (48 символів) — 1 діод
    // Разом: 1 + 2 + 1 = 4 блоки (100% без конфліктів).
    led_strip_config_t cfg2 = {};
    cfg2.strip_gpio_num = (int)PIN_WLED2;
    cfg2.max_leds = WS2812_STRIP1_MAX_LEDS;
    cfg2.led_pixel_format = LED_PIXEL_FORMAT_GRB;
    cfg2.led_model = LED_MODEL_WS2812;
    cfg2.flags.invert_out = false;

    led_strip_rmt_config_t rmt_cfg2 = {};
    rmt_cfg2.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_cfg2.resolution_hz = 10 * 1000 * 1000;
    rmt_cfg2.mem_block_symbols = 256;
    rmt_cfg2.flags.with_dma = true;

    esp_err_t err2 = led_strip_new_rmt_device(&cfg2, &rmt_cfg2, &s_strip2);
    if (err2 != ESP_OK) {
        ESP_LOGW(TAG, "WLED2 DMA init failed (%s), fallback to non-DMA", esp_err_to_name(err2));
        rmt_cfg2.flags.with_dma = false;
        rmt_cfg2.mem_block_symbols = 48;
        err2 = led_strip_new_rmt_device(&cfg2, &rmt_cfg2, &s_strip2);
    }
    if (err2 != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init WLED2 (GPIO %d): %s", (int)PIN_WLED2, esp_err_to_name(err2));
    } else {
        ESP_LOGI(TAG, "WLED2 initialized on GPIO %d (max %d LEDs, DMA=%d)",
                 (int)PIN_WLED2, WS2812_STRIP1_MAX_LEDS, rmt_cfg2.flags.with_dma ? 1 : 0);
        led_strip_clear(s_strip2);
    }

    led_strip_config_t cfg1 = {};
    cfg1.strip_gpio_num = (int)PIN_WLED1;
    cfg1.max_leds = WS2812_STRIP1_MAX_LEDS;
    cfg1.led_pixel_format = LED_PIXEL_FORMAT_GRB;
    cfg1.led_model = LED_MODEL_WS2812;
    cfg1.flags.invert_out = false;

    led_strip_rmt_config_t rmt_cfg1 = {};
    rmt_cfg1.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_cfg1.resolution_hz = 10 * 1000 * 1000;
    rmt_cfg1.mem_block_symbols = 96; // 2 RMT-блоки (удвічі більший буфер без DMA)
    rmt_cfg1.flags.with_dma = false;

    esp_err_t err1 = led_strip_new_rmt_device(&cfg1, &rmt_cfg1, &s_strip1);
    if (err1 != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init WLED1 (GPIO %d): %s", (int)PIN_WLED1, esp_err_to_name(err1));
    } else {
        ESP_LOGI(TAG, "WLED1 initialized on GPIO %d (max %d LEDs, 96-sym RMT)", (int)PIN_WLED1, WS2812_STRIP1_MAX_LEDS);
        led_strip_clear(s_strip1);
    }

    // Onboard DevKit RGB LED (GPIO 48)
    led_strip_config_t cfg_board = {};
    cfg_board.strip_gpio_num = (int)PIN_BOARD_RGB_LED;
    cfg_board.max_leds = 1;
    cfg_board.led_pixel_format = LED_PIXEL_FORMAT_GRB;
    cfg_board.led_model = LED_MODEL_WS2812;
    cfg_board.flags.invert_out = false;

    led_strip_rmt_config_t rmt_cfg_board = {};
    rmt_cfg_board.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_cfg_board.resolution_hz = 10 * 1000 * 1000;
    rmt_cfg_board.mem_block_symbols = 48;
    rmt_cfg_board.flags.with_dma = false;

    esp_err_t err_board = led_strip_new_rmt_device(&cfg_board, &rmt_cfg_board, &s_strip_board);
    if (err_board != ESP_OK) {
        ESP_LOGW(TAG, "Failed to init onboard RGB LED (GPIO %d): %s", (int)PIN_BOARD_RGB_LED, esp_err_to_name(err_board));
    } else {
        ESP_LOGI(TAG, "Onboard RGB LED initialized on GPIO %d", (int)PIN_BOARD_RGB_LED);
        ws2812_set_board_rgb(0, 20, 25); // initial cyan
    }

    return (err1 == ESP_OK && err2 == ESP_OK) ? ESP_OK : ESP_FAIL;
}

esp_err_t ws2812_set_board_rgb(uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip_board) return ESP_ERR_INVALID_STATE;
    esp_err_t err = led_strip_set_pixel(s_strip_board, 0, r, g, b);
    if (err == ESP_OK) err = led_strip_refresh(s_strip_board);
    return err;
}

esp_err_t ws2812_clear_board(void) {
    if (!s_strip_board) return ESP_ERR_INVALID_STATE;
    return led_strip_clear(s_strip_board);
}

esp_err_t ws2812_set_color(uint8_t r, uint8_t g, uint8_t b) {
    s_user_r = r;
    s_user_g = g;
    s_user_b = b;
    return ESP_OK;
}

esp_err_t ws2812_set_strip1(uint32_t index, uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip1 || index >= WS2812_STRIP1_MAX_LEDS) return ESP_ERR_INVALID_ARG;
    esp_err_t err = led_strip_set_pixel(s_strip1, index, r, g, b);
    if (err == ESP_OK) err = led_strip_refresh(s_strip1);
    return err;
}

esp_err_t ws2812_set_strip2(uint32_t index, uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip2 || index >= WS2812_STRIP1_MAX_LEDS) return ESP_ERR_INVALID_ARG;
    esp_err_t err = led_strip_set_pixel(s_strip2, index, r, g, b);
    if (err == ESP_OK) err = led_strip_refresh(s_strip2);
    return err;
}

esp_err_t ws2812_refresh_all(void) {
    if (s_strip1) led_strip_refresh(s_strip1);
    if (s_strip2) led_strip_refresh(s_strip2);
    return ESP_OK;
}

esp_err_t ws2812_clear_all(void) {
    if (s_strip1) led_strip_clear(s_strip1);
    if (s_strip2) led_strip_clear(s_strip2);
    return ESP_OK;
}

// ── WLED1: рендер у буфер s_strip1_fb (20 Гц) ───────────────────────────────
static uint8_t ws2812_strip1_prepare(uint32_t step) {
    const uint8_t mode   = s_cfg.wled1_mode;
    const uint8_t cnt    = s_cfg.wled1_count;
    const uint8_t bright = s_cfg.wled1_bright;

    if (mode == WLED1_OFF) {
        return 0;
    }

    if (mode == WLED1_STATIC) {
        uint8_t r = scale_pct(s_user_r, bright);
        uint8_t g = scale_pct(s_user_g, bright);
        uint8_t b = scale_pct(s_user_b, bright);
        for (int i = 0; i < cnt; i++) s_strip1_fb[i] = { r, g, b };
    } else if (mode == WLED1_RAINBOW) {
        uint8_t base_h = (uint8_t)((step * 2) & 0xFF);
        uint8_t v = scale_pct(255, bright);
        uint8_t spread = (cnt > 1) ? (uint8_t)(256 / (cnt < 32 ? cnt : 32)) : 0;
        for (int i = 0; i < cnt; i++) {
            uint8_t r, g, b;
            hsv_to_rgb((uint8_t)(base_h + i * spread), 255, v, &r, &g, &b);
            s_strip1_fb[i] = { r, g, b };
        }
    } else if (mode == WLED1_GARLAND) {
        // Плавна новорічна гірлянда: парні й непарні діоди "дихають" у протифазі (~2.0 с),
        // а зміна кольору відбувається ЛИШЕ у нижній точці (коли діод максимально пригашений) — без ривків на піку!
        static const uint8_t pal[5][3] = {
            { 255,  30,   0 },  // червоний
            {  20, 255,  40 },  // ялинковий зелений
            { 255, 165,  15 },  // теплий золотий
            {  20, 120, 255 },  // зимовий синій
            { 220,  20, 200 },  // святковий фіолетовий
        };
        const uint32_t T = 40; // 2.0 с повний цикл @ 20 Гц
        uint32_t cyc_even = step / T;
        uint32_t cyc_odd  = (step + T / 2) / T;
        float w_even = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * (float)(step % T) / (float)T);
        float w_odd  = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * (float)((step + T / 2) % T) / (float)T);
        uint8_t lv_even = (uint8_t)(12.0f + w_even * 88.0f); // 12%..100%
        uint8_t lv_odd  = (uint8_t)(12.0f + w_odd  * 88.0f);
        for (int i = 0; i < cnt; i++) {
            bool is_even = ((i & 1) == 0);
            int ci = (int)((i + (is_even ? cyc_even : cyc_odd)) % 5);
            uint8_t lv  = is_even ? lv_even : lv_odd;
            uint8_t eff = (uint8_t)(((uint16_t)bright * lv) / 100u);
            s_strip1_fb[i] = {
                scale_pct(pal[ci][0], eff),
                scale_pct(pal[ci][1], eff),
                scale_pct(pal[ci][2], eff)
            };
        }
    } else if (mode == WLED1_BREATHE) {
        float w = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * (float)(step % 64) / 64.0f);
        uint8_t eff = (uint8_t)((float)bright * (0.20f + 0.80f * w));
        uint8_t r = scale_pct(s_user_r, eff);
        uint8_t g = scale_pct(s_user_g, eff);
        uint8_t b = scale_pct(s_user_b, eff);
        for (int i = 0; i < cnt; i++) s_strip1_fb[i] = { r, g, b };
    }
    return cnt;
}

// ── Матриця WS2812 (WLED2, 8x8) ──────────────────────────────────────────────
static inline int matrix_xy_to_idx(int x, int y) {
    if (x < 0 || x >= WS2812_MATRIX_WIDTH || y < 0 || y >= WS2812_MATRIX_HEIGHT) return -1;
    if (s_cfg.wled2_zigzag && (y % 2 == 1)) {
        return y * WS2812_MATRIX_WIDTH + (WS2812_MATRIX_WIDTH - 1 - x);
    }
    return y * WS2812_MATRIX_WIDTH + x;
}

void ws2812_matrix_clear(void) {
    memset(s_matrix_fb, 0, sizeof(s_matrix_fb));
}

void ws2812_matrix_set_pixel(int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    int idx = matrix_xy_to_idx(x, y);
    if (idx >= 0 && idx < WS2812_MAX_LEDS) {
        s_matrix_fb[idx].r = r;
        s_matrix_fb[idx].g = g;
        s_matrix_fb[idx].b = b;
    }
}

void ws2812_matrix_fill(uint8_t r, uint8_t g, uint8_t b) {
    for (int i = 0; i < WS2812_MAX_LEDS; i++) {
        s_matrix_fb[i] = { r, g, b };
    }
}

// Симетричне 8x8 сердечко (виглядає однаково чітко і на zigzag, і на progressive матриці)
void ws2812_matrix_draw_heart(uint8_t r, uint8_t g, uint8_t b) {
    static const uint8_t HEART[8] = {
        0b00000000,
        0b01100110,
        0b11111111,
        0b11111111,
        0b11111111,
        0b01111110,
        0b00111100,
        0b00011000,
    };
    ws2812_matrix_clear();
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            if (HEART[y] & (1u << (7 - x))) {
                ws2812_matrix_set_pixel(x, y, r, g, b);
            }
        }
    }
}

void ws2812_matrix_draw_brake(bool active) {
    if (!active) return;
    ws2812_matrix_fill(255, 0, 0);
}

static void draw_chevron_left(int xc, uint8_t r, uint8_t g, uint8_t b) {
    ws2812_matrix_set_pixel(xc,     3, r, g, b);
    ws2812_matrix_set_pixel(xc,     4, r, g, b);
    ws2812_matrix_set_pixel(xc + 1, 2, r, g, b);
    ws2812_matrix_set_pixel(xc + 1, 5, r, g, b);
    ws2812_matrix_set_pixel(xc + 2, 1, r, g, b);
    ws2812_matrix_set_pixel(xc + 2, 6, r, g, b);
    ws2812_matrix_set_pixel(xc + 3, 0, r, g, b);
    ws2812_matrix_set_pixel(xc + 3, 7, r, g, b);
}

static void draw_chevron_right(int xc, uint8_t r, uint8_t g, uint8_t b) {
    ws2812_matrix_set_pixel(xc,     3, r, g, b);
    ws2812_matrix_set_pixel(xc,     4, r, g, b);
    ws2812_matrix_set_pixel(xc - 1, 2, r, g, b);
    ws2812_matrix_set_pixel(xc - 1, 5, r, g, b);
    ws2812_matrix_set_pixel(xc - 2, 1, r, g, b);
    ws2812_matrix_set_pixel(xc - 2, 6, r, g, b);
    ws2812_matrix_set_pixel(xc - 3, 0, r, g, b);
    ws2812_matrix_set_pixel(xc - 3, 7, r, g, b);
}

void ws2812_matrix_draw_turn(int dir, int frame) {
    const uint8_t AR = 255, AG = 130, AB = 0;   // бурштиновий (поворотник)
    int shift = (frame % 4) * 2;
    if (dir == 1) {
        draw_chevron_left(6 - shift, AR, AG, AB);
        draw_chevron_left(10 - shift, AR, AG, AB);
    } else if (dir == 2) {
        draw_chevron_right(1 + shift, AR, AG, AB);
        draw_chevron_right(-3 + shift, AR, AG, AB);
    } else if (dir == 3) {
        draw_chevron_left(3 - (shift / 2), AR, AG, AB);
        draw_chevron_right(4 + (shift / 2), AR, AG, AB);
    }
}

void ws2812_matrix_render(void) {
    led_strip_handle_t st = strip_for_wled2();
    if (!st) return;
    const uint8_t br = s_cfg.wled2_bright;
    for (int i = 0; i < WS2812_MAX_LEDS; i++) {
        led_strip_set_pixel(st, i,
                            scale_pct(s_matrix_fb[i].r, br),
                            scale_pct(s_matrix_fb[i].g, br),
                            scale_pct(s_matrix_fb[i].b, br));
    }
    led_strip_refresh(st);
    s_strip2_prev_count = WS2812_MAX_LEDS;
}

// Підготовка буфера s_matrix_fb (вже з урахуванням яскравості wled2_bright)
static uint8_t ws2812_strip2_prepare(uint32_t step, bool braking, int turn_sig) {
    const uint8_t mode = s_cfg.wled2_mode;
    const uint8_t br   = s_cfg.wled2_bright;

    if (mode == WLED2_OFF) {
        return 0;
    }

    if (mode == WLED2_SIMPLE_TAIL) {
        const uint8_t cnt = s_cfg.wled2_count;
        bool blink_on = ((step / 6) % 2 == 0);
        uint8_t tail_r  = scale_pct(100, br);
        uint8_t brk_br  = (uint8_t)((br * 2u > WS2812_MAX_BRIGHT_PCT) ? WS2812_MAX_BRIGHT_PCT : (br * 2u));
        uint8_t brake_r = scale_pct(255, brk_br);
        uint8_t amb_r   = scale_pct(255, br);
        uint8_t amb_g   = scale_pct(120, br);
        int half = cnt / 2;

        for (int i = 0; i < cnt; i++) {
            uint8_t r = braking ? brake_r : tail_r;
            uint8_t g = 0, b = 0;
            if (turn_sig == 3 && blink_on) {
                r = amb_r; g = amb_g;
            } else if (turn_sig == 1 && i < (half > 0 ? half : 1) && blink_on) {
                r = amb_r; g = amb_g;
            } else if (turn_sig == 2 && i >= half && blink_on) {
                r = amb_r; g = amb_g;
            }
            s_matrix_fb[i] = { r, g, b };
        }
        return cnt;
    }

    // Режим WLED2_MATRIX_8X8
    uint8_t eff_br = br;
    if (braking) {
        // При гальмуванні — максимальний чистий червоний стоп-сигнал (50% стеля, ~640 мА на 64 червоних діоди)
        eff_br = WS2812_MAX_BRIGHT_PCT;
        if (turn_sig == 1) {
            ws2812_matrix_clear();
            for (int y = 0; y < WS2812_MATRIX_HEIGHT; y++) {
                for (int x = 4; x < WS2812_MATRIX_WIDTH; x++) ws2812_matrix_set_pixel(x, y, 255, 0, 0);
            }
            ws2812_matrix_draw_turn(1, (int)(step / 2));
        } else if (turn_sig == 2) {
            ws2812_matrix_clear();
            for (int y = 0; y < WS2812_MATRIX_HEIGHT; y++) {
                for (int x = 0; x < 4; x++) ws2812_matrix_set_pixel(x, y, 255, 0, 0);
            }
            ws2812_matrix_draw_turn(2, (int)(step / 2));
        } else if (turn_sig == 3) {
            if ((step / 4) % 2 == 0) ws2812_matrix_fill(255, 130, 0);
            else                     ws2812_matrix_fill(255, 0, 0);
        } else {
            ws2812_matrix_draw_brake(true);
        }
    } else if (turn_sig != 0) {
        ws2812_matrix_clear();
        ws2812_matrix_draw_turn(turn_sig, (int)(step / 2));
    } else {
        // Рожево-червоне сердечко: дві плавні косинусні хвилі (яскравість ~3.6 с + переливання кольору ~5.6 с)
        float wb = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * (float)(step % 72)  / 72.0f);
        float wc = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * (float)(step % 112) / 112.0f);
        float br_k = 0.25f + 0.65f * wb; // 25%..90% м'яке дихання без сліпучого білого
        // Колір плавно тече між ніжним рожевим (255, 25, 85) та глибоким червоним (255, 0, 8)
        uint8_t r = (uint8_t)(255.0f * br_k);
        uint8_t g = (uint8_t)((25.0f * (1.0f - wc)) * br_k);
        uint8_t b = (uint8_t)((85.0f * (1.0f - wc) + 8.0f * wc) * br_k);
        ws2812_matrix_draw_heart(r, g, b);
    }

    for (int i = 0; i < WS2812_MAX_LEDS; i++) {
        s_matrix_fb[i].r = scale_pct(s_matrix_fb[i].r, eff_br);
        s_matrix_fb[i].g = scale_pct(s_matrix_fb[i].g, eff_br);
        s_matrix_fb[i].b = scale_pct(s_matrix_fb[i].b, eff_br);
    }
    return WS2812_MAX_LEDS;
}

void ws2812_tick(bool braking, int turn_sig) {
    static uint32_t anim_step = 0;
    anim_step++;

    uint8_t n1 = ws2812_strip1_prepare(anim_step);
    uint8_t n2 = ws2812_strip2_prepare(anim_step, braking, turn_sig);

    // ── Глобальний лімітер потужності (бюджет 2А на обидві лінії -> стеля 1600 мА) ──
    uint32_t sum_rgb = 0;
    for (int i = 0; i < n1; i++) sum_rgb += s_strip1_fb[i].r + s_strip1_fb[i].g + s_strip1_fb[i].b;
    for (int i = 0; i < n2; i++) sum_rgb += s_matrix_fb[i].r + s_matrix_fb[i].g + s_matrix_fb[i].b;

    uint32_t est_ma = (uint32_t)(n1 + n2) + (sum_rgb * 20u) / 255u; // ~1 мА спокою/діод + 20 мА/канал@255
    uint32_t lim_num = 256;
    if (est_ma > WS2812_POWER_BUDGET_MA) {
        lim_num = (WS2812_POWER_BUDGET_MA * 256u) / est_ma;
        est_ma  = WS2812_POWER_BUDGET_MA;
    }
    s_last_est_ma = (uint16_t)est_ma;

    // Вивід у WLED1
    led_strip_handle_t st1 = strip_for_wled1();
    if (st1) {
        if (n1 == 0) {
            if (s_strip1_prev_count > 0) {
                led_strip_clear(st1);
                s_strip1_prev_count = 0;
            }
        } else {
            if (n1 < s_strip1_prev_count) {
                for (int i = n1; i < s_strip1_prev_count; i++) led_strip_set_pixel(st1, i, 0, 0, 0);
            }
            s_strip1_prev_count = n1;
            for (int i = 0; i < n1; i++) {
                uint8_t r = (uint8_t)((s_strip1_fb[i].r * lim_num) >> 8);
                uint8_t g = (uint8_t)((s_strip1_fb[i].g * lim_num) >> 8);
                uint8_t b = (uint8_t)((s_strip1_fb[i].b * lim_num) >> 8);
                led_strip_set_pixel(st1, i, r, g, b);
            }
            led_strip_refresh(st1);
        }
    }

    // Вивід у WLED2
    led_strip_handle_t st2 = strip_for_wled2();
    if (st2) {
        if (n2 == 0) {
            if (s_strip2_prev_count > 0) {
                led_strip_clear(st2);
                s_strip2_prev_count = 0;
            }
        } else {
            if (n2 < s_strip2_prev_count) {
                for (int i = n2; i < s_strip2_prev_count; i++) led_strip_set_pixel(st2, i, 0, 0, 0);
            }
            s_strip2_prev_count = n2;
            for (int i = 0; i < n2; i++) {
                uint8_t r = (uint8_t)((s_matrix_fb[i].r * lim_num) >> 8);
                uint8_t g = (uint8_t)((s_matrix_fb[i].g * lim_num) >> 8);
                uint8_t b = (uint8_t)((s_matrix_fb[i].b * lim_num) >> 8);
                led_strip_set_pixel(st2, i, r, g, b);
            }
            led_strip_refresh(st2);
        }
    }
}

void ws2812_matrix_tick(bool braking, int turn_sig) {
    ws2812_tick(braking, turn_sig);
}
