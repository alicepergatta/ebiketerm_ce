#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Ініціалізація шини I2C та сенсора VEML7700 (SDA=1, SCL=4)
bool veml7700_init(void);

// Запуск фонової задачі зчитування та логування
void veml7700_start(void);

// Чи виявлено сенсор
bool veml7700_is_available(void);

// Поточна освітленість у люксах (lux)
bool veml7700_get_lux(float *out_lux);

// Сирі відліки (ALS та White)
bool veml7700_get_raw(uint16_t *out_als, uint16_t *out_white);

// Сканування шини I2C на обох комбінаціях пінів (1,4) та (4,1)
void veml7700_scan_i2c(void);

// Локальний BME280/BMP280 на спільній шині I2C дисплея (0x76 / 0x77)
bool disp_bme280_is_available(void);
bool disp_bme280_get_data(float *out_temp_c, float *out_press_hpa, float *out_hum_pct);
const char *disp_bme280_chip_name(void);

#ifdef __cplusplus
}
#endif
