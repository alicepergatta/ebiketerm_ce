#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float ax, ay, az; // прискорення в g
    float gx, gy, gz; // кутова швидкість в град/с (dps)
} bmi160_data_t;

// Ініціалізація та авто-детект (0x69 за замовчуванням, 0x68 резерв)
bool bmi160_init(void);

// Запуск фонової задачі опитування та логування
void bmi160_start(void);

// Чи виявлено та активний сенсор
bool bmi160_is_available(void);

// Отримання поточних показників
bool bmi160_get_data(bmi160_data_t *out_data);

#ifdef __cplusplus
}
#endif
