#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BME_CHIP_NONE = 0,
    BME_CHIP_BMP280,
    BME_CHIP_BME280
} bme_chip_type_t;

// Ініціалізація та авто-детект чіпа (0x76 або 0x77)
bool bme280_init(void);

// Запуск фонової задачі опитування та логування
void bme280_start(void);

// Отримання поточних показників (повертає true, якщо дані валідні)
// Для BMP280 out_humidity_pct буде 0.0f
bool bme280_get_data(float *out_temp_c, float *out_press_hpa, float *out_humidity_pct);

// Отримання типу виявленого чіпа
bme_chip_type_t bme280_get_chip_type(void);

#ifdef __cplusplus
}
#endif
