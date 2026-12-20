#pragma once
// ebiketerm DISPLAY (ESP32-C6, Waveshare ESP32-C6-LCD-1.47).
// Розпіновка борту — з офіційної документації Waveshare.

// --- LCD ST7789 (172x320), SPI ---
#define DISP_LCD_MOSI    6
#define DISP_LCD_SCLK    7
#define DISP_LCD_CS      14
#define DISP_LCD_DC      15
#define DISP_LCD_RST     21
#define DISP_LCD_BL      22
#define DISP_LCD_HRES    172
#define DISP_LCD_VRES    320

// --- RGB LED (WS2812) ---
#define DISP_RGB_LED     8

// --- I2C (для VEML7700 / BME280 на кермі) ---
// За замовчуванням (HW > 1.1, нова плата Rev 1.5/1.8 на велосипеді): SDA=5, SCL=4.
// Якщо в NVS ("ebt_hw" / "ver") прописано 11 (HW 1.1, стенд на столі): SDA=1, SCL=4.
#define DISP_I2C_SDA         5
#define DISP_I2C_SCL         4
#define DISP_I2C_SDA_HW11    1
#define DISP_I2C_SCL_HW11    4

// --- CAN (TWAI) -> SN65HVD230 ---
#define DISP_CAN_TX      18
#define DISP_CAN_RX      19

// --- Кнопки (вільні GPIO, з внутрішнім pull-up) ---
#define DISP_BTN_MODE    0
#define DISP_BTN_PLUS    20
#define DISP_BTN_MINUS   23

// Self-latch живлення (IGN_LATCH / PWR_HOLD):
// Ревізія на велосипеді: IGN_LATCH на GPIO1 (керує оптопарою U14 EL357B, що замикає IGN_EN_DISP на GND).
// Утримує 5В шину живлення під час прошивки / перезавантаження Lower.
// Старе залізо HW 1.1 на столі: GPIO5
#define DISP_IGN_LATCH       1
#define DISP_PWR_HOLD        DISP_IGN_LATCH
#define DISP_PWR_HOLD_HW11   5
#define DISP_THROTTLE_ADC_CH  ADC_CHANNEL_3   // GPIO3 газ
#define DISP_BRAKE_ADC_CH  ADC_CHANNEL_2   // GPIO2 гальма

#include <stdint.h>
#include <stdbool.h>
uint16_t disp_hw_get_ver(void);
void     disp_hw_set_ver(uint16_t ver);
int      disp_i2c_sda_pin(void);
int      disp_i2c_scl_pin(void);
int      disp_pwr_hold_pin(void);
void     disp_ign_latch_set(bool enable);
bool     disp_ign_latch_get(void);