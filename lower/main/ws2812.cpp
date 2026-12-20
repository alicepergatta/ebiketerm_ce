#include "ws2812.h"
#include "config.h"
#include "led_strip.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "WS2812";
static led_strip_handle_t s_strip1 = NULL;
static led_strip_handle_t s_strip2 = NULL;
static led_strip_handle_t s_strip_board = NULL;

static uint8_t s_user_r = 0;
static uint8_t s_user_g = 120;
static uint8_t s_user_b = 255;

typedef struct { uint8_t r, g, b; } ws2812_pixel_t;
static ws2812_pixel_t s_matrix_fb[WS2812_MAX_LEDS] = {};

esp_err_t ws2812_init(void) {
    led_strip_config_t cfg1 = {};
    cfg1.strip_gpio_num = (int)PIN_WLED1;
    cfg1.max_leds = 8;
    cfg1.led_pixel_format = LED_PIXEL_FORMAT_GRB;
    cfg1.led_model = LED_MODEL_WS2812;
    cfg1.flags.invert_out = false;

    led_strip_rmt_config_t rmt_cfg1 = {};
    rmt_cfg1.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_cfg1.resolution_hz = 10 * 1000 * 1000;
    rmt_cfg1.mem_block_symbols = 0;
    rmt_cfg1.flags.with_dma = false;

    esp_err_t err1 = led_strip_new_rmt_device(&cfg1, &rmt_cfg1, &s_strip1);
    if (err1 != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init WLED1 (GPIO %d): %s", (int)PIN_WLED1, esp_err_to_name(err1));
    } else {
        ESP_LOGI(TAG, "WLED1 initialized on GPIO %d", (int)PIN_WLED1);
    }

    led_strip_config_t cfg2 = {};
    cfg2.strip_gpio_num = (int)PIN_WLED2;
    cfg2.max_leds = WS2812_MAX_LEDS;
    cfg2.led_pixel_format = LED_PIXEL_FORMAT_GRB;
    cfg2.led_model = LED_MODEL_WS2812;
    cfg2.flags.invert_out = false;

    led_strip_rmt_config_t rmt_cfg2 = {};
    rmt_cfg2.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_cfg2.resolution_hz = 10 * 1000 * 1000;
    rmt_cfg2.mem_block_symbols = 0;
    rmt_cfg2.flags.with_dma = false;

    esp_err_t err2 = led_strip_new_rmt_device(&cfg2, &rmt_cfg2, &s_strip2);
    if (err2 != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init WLED2 (GPIO %d, %d LEDs): %s", (int)PIN_WLED2, WS2812_MAX_LEDS, esp_err_to_name(err2));
    } else {
        ESP_LOGI(TAG, "WLED2 initialized on GPIO %d (reserve %d LEDs)", (int)PIN_WLED2, WS2812_MAX_LEDS);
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
    rmt_cfg_board.mem_block_symbols = 0;
    rmt_cfg_board.flags.with_dma = false;

    esp_err_t err_board = led_strip_new_rmt_device(&cfg_board, &rmt_cfg_board, &s_strip_board);
    if (err_board != ESP_OK) {
        ESP_LOGW(TAG, "Failed to init onboard RGB LED (GPIO %d): %s", (int)PIN_BOARD_RGB_LED, esp_err_to_name(err_board));
    } else {
        ESP_LOGI(TAG, "Onboard RGB LED initialized on GPIO %d", (int)PIN_BOARD_RGB_LED);
        ws2812_set_board_rgb(0, 20, 25); // initial cyan
    }

    ws2812_set_color(s_user_r, s_user_g, s_user_b);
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
    if (s_strip1) {
        led_strip_set_pixel(s_strip1, 0, r, g, b);
        led_strip_refresh(s_strip1);
    }
    return ESP_OK;
}

esp_err_t ws2812_set_strip1(uint32_t index, uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip1) return ESP_ERR_INVALID_STATE;
    esp_err_t err = led_strip_set_pixel(s_strip1, index, r, g, b);
    if (err == ESP_OK) err = led_strip_refresh(s_strip1);
    return err;
}

esp_err_t ws2812_set_strip2(uint32_t index, uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip2) return ESP_ERR_INVALID_STATE;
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

// ── Матриця WS2812 ───────────────────────────────────────────────────────────
static inline int matrix_xy_to_idx(int x, int y) {
    if (x < 0 || x >= WS2812_MATRIX_WIDTH || y < 0 || y >= WS2812_MATRIX_HEIGHT) return -1;
    // Змійка (zigzag) по парних/непарних рядках:
    return (y % 2 == 1) ? (y * WS2812_MATRIX_WIDTH + (WS2812_MATRIX_WIDTH - 1 - x))
                        : (y * WS2812_MATRIX_WIDTH + x);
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

void ws2812_matrix_draw_brake(bool active) {
    if (!active) return;
    // Яскраво-червоний стоп-сигнал на всю площу матриці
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
    if (dir == 1) { // Вліво: стрілка рухається вліво
        draw_chevron_left(6 - shift, AR, AG, AB);
        draw_chevron_left(10 - shift, AR, AG, AB);
    } else if (dir == 2) { // Вправо: стрілка рухається вправо
        draw_chevron_right(1 + shift, AR, AG, AB);
        draw_chevron_right(-3 + shift, AR, AG, AB);
    } else if (dir == 3) { // Аварійка: стрілки розходяться в обидва боки
        draw_chevron_left(3 - (shift / 2), AR, AG, AB);
        draw_chevron_right(4 + (shift / 2), AR, AG, AB);
    }
}

void ws2812_matrix_render(void) {
    if (!s_strip2) return;
    for (int i = 0; i < WS2812_MAX_LEDS; i++) {
        led_strip_set_pixel(s_strip2, i, s_matrix_fb[i].r, s_matrix_fb[i].g, s_matrix_fb[i].b);
    }
    led_strip_refresh(s_strip2);
}

void ws2812_matrix_tick(bool braking, int turn_sig) {
    static int anim_step = 0;
    anim_step++;

    if (braking) {
        if (turn_sig == 1) {
            // Гальмо + лівий поворот: права частина червона, ліва — стрілка вліво
            ws2812_matrix_clear();
            for (int y = 0; y < WS2812_MATRIX_HEIGHT; y++) {
                for (int x = 4; x < WS2812_MATRIX_WIDTH; x++) ws2812_matrix_set_pixel(x, y, 255, 0, 0);
            }
            ws2812_matrix_draw_turn(1, anim_step / 2);
        } else if (turn_sig == 2) {
            // Гальмо + правий поворот: ліва частина червона, права — стрілка вправо
            ws2812_matrix_clear();
            for (int y = 0; y < WS2812_MATRIX_HEIGHT; y++) {
                for (int x = 0; x < 4; x++) ws2812_matrix_set_pixel(x, y, 255, 0, 0);
            }
            ws2812_matrix_draw_turn(2, anim_step / 2);
        } else if (turn_sig == 3) {
            // Аварійка + стоп: чергування червоного і бурштинового
            if ((anim_step / 4) % 2 == 0) ws2812_matrix_fill(255, 130, 0);
            else                          ws2812_matrix_fill(255, 0, 0);
        } else {
            ws2812_matrix_draw_brake(true);
        }
    } else if (turn_sig != 0) {
        ws2812_matrix_clear();
        ws2812_matrix_draw_turn(turn_sig, anim_step / 2);
    } else {
        // Звичайний стан (габарит / акцент) — колір заданий користувачем
        ws2812_matrix_clear();
        // Перший піксель (якщо це окремий LED) або вся матриця у фоновому режимі:
        for (int i = 0; i < WS2812_MAX_LEDS; i++) {
            s_matrix_fb[i] = { (uint8_t)(s_user_r / 2), (uint8_t)(s_user_g / 2), (uint8_t)(s_user_b / 2) };
        }
        s_matrix_fb[0] = { s_user_r, s_user_g, s_user_b };
    }

    ws2812_matrix_render();
}
