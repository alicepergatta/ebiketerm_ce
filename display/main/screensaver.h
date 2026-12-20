#pragma once
#include <stdint.h>
#include <stdbool.h>

void backlight_init(void);                 // LEDC PWM на DISP_LCD_BL (20 кГц)
void backlight_set(uint8_t pct);           // 0..100
uint8_t backlight_get(void);               // поточний рівень ШІМ
uint32_t backlight_get_duty(void);          // поточний duty cycle (0..255)
void backlight_set_auto(bool enable);      // авто-яскравість по VEML7700
bool backlight_get_auto(void);
void screensaver_set_timeout(uint16_t s);  // 0 = вимкнено
void screensaver_tick(bool active);        // викликати періодично; active = є активність
void screensaver_wake(void);               // миттєво розбудити екран і тримати підсвітку (OTA / BLE pairing)