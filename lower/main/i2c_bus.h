#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Повертає спільний дескриптор шини I2C0 (SDA=15, SCL=16)
i2c_master_bus_handle_t lower_i2c_bus_get(void);
// Апаратне відновлення I2C шини (після зависання SDA/SCL)
esp_err_t lower_i2c_bus_reset(void);

#ifdef __cplusplus
}
#endif
