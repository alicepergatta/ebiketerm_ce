#include "screensaver.h"
#include "config.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "veml7700.h"
#include <math.h>

static portMUX_TYPE s_bl_mux = portMUX_INITIALIZER_UNLOCKED;

#define BL_MODE  LEDC_LOW_SPEED_MODE
#define BL_TMR   LEDC_TIMER_0
#define BL_CH    LEDC_CHANNEL_0

static uint32_t s_timeout_s = 60;     // дефолтний таймаут скрінсейвера
static uint8_t  s_dim_pct   = 0;      // рівень у скрінсейвері (0 = погасити)
static int64_t  s_last_active_us = 0;
static bool     s_dimmed = false;

static bool     s_auto_brightness = true;
static float    s_smoothed_lux = 50.0f;
static uint8_t  s_current_pct = 70;
static uint8_t  s_manual_pct  = 70;
static int64_t  s_last_fade_us = 0;

static inline uint32_t pct_to_duty(uint8_t pct) {
    if (pct == 0) return 0;
    // Апаратна характеристика Waveshare ESP32-C6 LCD: при duty < 25 підсвітка гасне.
    // Тому діапазон яскравості 1..100% мапується на активний робочий діапазон duty 26..255.
    return 26 + (uint32_t)(pct - 1) * (255 - 26) / 99;
}

void backlight_init(void) {
    ledc_timer_config_t t = {
        .speed_mode = BL_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = BL_TMR,
        .freq_hz = 20000,              // 20 кГц: ультразвук для дроселів, нуль втоми для очей
        .clk_cfg = LEDC_AUTO_CLK,
        .deconfigure = false,
    };
    ledc_timer_config(&t);
    ledc_channel_config_t c = {
        .gpio_num = DISP_LCD_BL,
        .speed_mode = BL_MODE,
        .channel = BL_CH,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = BL_TMR,
        .duty = pct_to_duty(s_current_pct),
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
        .flags = {},
    };
    ledc_channel_config(&c);
    s_last_active_us = esp_timer_get_time();
    s_last_fade_us = s_last_active_us;
}

void backlight_set(uint8_t pct) {
    if (pct > 100) pct = 100;
    s_manual_pct = pct;
    if (!s_dimmed) {
        s_current_pct = pct;
        ledc_set_duty(BL_MODE, BL_CH, pct_to_duty(pct));
        ledc_update_duty(BL_MODE, BL_CH);
    }
}

uint8_t backlight_get(void) {
    return s_current_pct;
}

uint32_t backlight_get_duty(void) {
    return pct_to_duty(s_current_pct);
}

void backlight_set_auto(bool enable) {
    s_auto_brightness = enable;
}

bool backlight_get_auto(void) {
    return s_auto_brightness;
}

void screensaver_set_timeout(uint16_t s) {
    s_timeout_s = s;
    s_last_active_us = esp_timer_get_time();
    if (s == 0 && s_dimmed) {
        s_dimmed = false;
    }
}

void screensaver_wake(void) {
    int64_t now = esp_timer_get_time();
    bool apply = false;
    uint8_t wake_pct = 50;
    taskENTER_CRITICAL(&s_bl_mux);
    s_last_active_us = now;
    s_dimmed = false;
    if (s_current_pct < 25) {
        wake_pct = (s_manual_pct >= 30) ? s_manual_pct : 50;
        s_current_pct = wake_pct;
        apply = true;
    }
    taskEXIT_CRITICAL(&s_bl_mux);
    if (apply) {
        ledc_set_duty(BL_MODE, BL_CH, pct_to_duty(wake_pct));
        ledc_update_duty(BL_MODE, BL_CH);
    }
}

void screensaver_tick(bool active) {
    int64_t now = esp_timer_get_time();
    if (active) {
        s_last_active_us = now;
        if (s_dimmed) {
            s_dimmed = false;
        }
    } else if (s_timeout_s > 0 && !s_dimmed) {
        if (now - s_last_active_us > (int64_t)s_timeout_s * 1000000) {
            s_dimmed = true;
        }
    }

    if (veml7700_is_available()) {
        float lux = 0.0f;
        if (veml7700_get_lux(&lux)) {
            static bool s_first_lux = true;
            if (s_first_lux) {
                s_smoothed_lux = lux;
                s_first_lux = false;
            } else {
                // Фільтрація експоненційним середнім (EMA)
                s_smoothed_lux += 0.05f * (lux - s_smoothed_lux);
            }
        }
    }

    uint8_t target_pct = s_dimmed ? s_dim_pct : s_manual_pct;

    if (!s_dimmed && s_auto_brightness && veml7700_is_available()) {
        // Логарифмічна крива сприйняття людського ока:
        // 0 lx -> 15%
        // 10 lx -> 33%
        // 100 lx -> 51%
        // 1000 lx -> 69%
        // 10000 lx -> 87%
        // 50000 lx -> 100%
        float calc_pct = 15.0f + 18.0f * log10f(fmaxf(1.0f, s_smoothed_lux));
        if (calc_pct < 15.0f) calc_pct = 15.0f;
        if (calc_pct > 100.0f) calc_pct = 100.0f;
        target_pct = (uint8_t)lroundf(calc_pct);
    }

    // Плавний перехід яскравості (крок 1% кожні 25 мс)
    if (now - s_last_fade_us >= 25000) {
        s_last_fade_us = now;
        if (s_current_pct < target_pct) {
            s_current_pct++;
            ledc_set_duty(BL_MODE, BL_CH, pct_to_duty(s_current_pct));
            ledc_update_duty(BL_MODE, BL_CH);
        } else if (s_current_pct > target_pct) {
            s_current_pct--;
            ledc_set_duty(BL_MODE, BL_CH, pct_to_duty(s_current_pct));
            ledc_update_duty(BL_MODE, BL_CH);
        }
    }
}