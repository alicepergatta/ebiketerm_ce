#include "bme280.h"
#include "i2c_bus.h"
#include "rtc_ds3231.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "ENV_SENS";

#define BME280_ADDR_1 0x76
#define BME280_ADDR_2 0x77

#define BME280_REG_CHIP_ID    0xD0
#define BME280_REG_RESET      0xE0
#define BME280_REG_CTRL_HUM   0xF2
#define BME280_REG_STATUS     0xF3
#define BME280_REG_CTRL_MEAS  0xF4
#define BME280_REG_CONFIG     0xF5
#define BME280_REG_DATA       0xF7

#define CHIP_ID_BMP280        0x58
#define CHIP_ID_BME280        0x60

struct BmeCalib {
    uint16_t dig_T1;
    int16_t  dig_T2;
    int16_t  dig_T3;
    uint16_t dig_P1;
    int16_t  dig_P2;
    int16_t  dig_P3;
    int16_t  dig_P4;
    int16_t  dig_P5;
    int16_t  dig_P6;
    int16_t  dig_P7;
    int16_t  dig_P8;
    int16_t  dig_P9;
    uint8_t  dig_H1;
    int16_t  dig_H2;
    uint8_t  dig_H3;
    int16_t  dig_H4;
    int16_t  dig_H5;
    int8_t   dig_H6;
};

static i2c_master_dev_handle_t s_dev = nullptr;
static bme_chip_type_t s_chip_type = BME_CHIP_NONE;
static uint8_t s_active_addr = 0;
static BmeCalib s_calib = {};
static SemaphoreHandle_t s_data_mutex = nullptr;

static float s_cached_temp = 0.0f;
static float s_cached_press = 0.0f;
static float s_cached_hum = 0.0f;
static bool  s_data_valid = false;

static esp_err_t write_reg(uint8_t reg, uint8_t val) {
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    uint8_t pkt[2] = { reg, val };
    return i2c_master_transmit(s_dev, pkt, 2, 100);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *buf, size_t len) {
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100);
}

static bool read_calibration(void) {
    uint8_t b[24] = {0};
    if (read_regs(0x88, b, 24) != ESP_OK) return false;

    s_calib.dig_T1 = (uint16_t)(b[0] | (b[1] << 8));
    s_calib.dig_T2 = (int16_t)(b[2] | (b[3] << 8));
    s_calib.dig_T3 = (int16_t)(b[4] | (b[5] << 8));

    s_calib.dig_P1 = (uint16_t)(b[6] | (b[7] << 8));
    s_calib.dig_P2 = (int16_t)(b[8] | (b[9] << 8));
    s_calib.dig_P3 = (int16_t)(b[10] | (b[11] << 8));
    s_calib.dig_P4 = (int16_t)(b[12] | (b[13] << 8));
    s_calib.dig_P5 = (int16_t)(b[14] | (b[15] << 8));
    s_calib.dig_P6 = (int16_t)(b[16] | (b[17] << 8));
    s_calib.dig_P7 = (int16_t)(b[18] | (b[19] << 8));
    s_calib.dig_P8 = (int16_t)(b[20] | (b[21] << 8));
    s_calib.dig_P9 = (int16_t)(b[22] | (b[23] << 8));

    if (s_chip_type == BME_CHIP_BME280) {
        uint8_t h1 = 0;
        if (read_regs(0xA1, &h1, 1) != ESP_OK) return false;
        s_calib.dig_H1 = h1;

        uint8_t e[7] = {0};
        if (read_regs(0xE1, e, 7) != ESP_OK) return false;
        s_calib.dig_H2 = (int16_t)(e[0] | (e[1] << 8));
        s_calib.dig_H3 = (uint8_t)e[2];
        s_calib.dig_H4 = (int16_t)(((int8_t)e[3] << 4) | (e[4] & 0x0F));
        s_calib.dig_H5 = (int16_t)(((int8_t)e[5] << 4) | ((e[4] >> 4) & 0x0F));
        s_calib.dig_H6 = (int8_t)e[6];
    }
    return true;
}

static bool probe_device_at_addr(i2c_master_bus_handle_t bus, uint8_t addr) {
    // Тиха перевірка наявності чіпа на шині без генерації error-логів драйвера
    if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
        return false;
    }

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = addr;
    dev_cfg.scl_speed_hz = 100000;

    i2c_master_dev_handle_t temp_dev = nullptr;
    if (i2c_master_bus_add_device(bus, &dev_cfg, &temp_dev) != ESP_OK) {
        return false;
    }

    uint8_t chip_id = 0;
    uint8_t reg = BME280_REG_CHIP_ID;
    esp_err_t err = i2c_master_transmit_receive(temp_dev, &reg, 1, &chip_id, 1, 100);

    if (err == ESP_OK) {
        if (chip_id == CHIP_ID_BME280) {
            s_chip_type = BME_CHIP_BME280;
            s_dev = temp_dev;
            s_active_addr = addr;
            ESP_LOGI(TAG, "Успішний детект: BME280 (ID=0x%02X, Addr=0x%02X, Temp+Press+Hum)", chip_id, addr);
            return true;
        } else if (chip_id == CHIP_ID_BMP280) {
            s_chip_type = BME_CHIP_BMP280;
            s_dev = temp_dev;
            s_active_addr = addr;
            ESP_LOGI(TAG, "Успішний детект: BMP280 (ID=0x%02X, Addr=0x%02X, Temp+Press)", chip_id, addr);
            return true;
        } else {
            ESP_LOGW(TAG, "Невідповідний ID 0x%02X на адресі 0x%02X", chip_id, addr);
        }
    }

    i2c_master_bus_rm_device(temp_dev);
    return false;
}

bool bme280_init(void) {
    if (!s_data_mutex) {
        s_data_mutex = xSemaphoreCreateMutex();
    }

    i2c_master_bus_handle_t bus = lower_i2c_bus_get();
    if (!bus) {
        ESP_LOGE(TAG, "I2C шина недоступна");
        return false;
    }

    s_chip_type = BME_CHIP_NONE;
    if (!probe_device_at_addr(bus, BME280_ADDR_1)) {
        probe_device_at_addr(bus, BME280_ADDR_2);
    }

    if (s_chip_type == BME_CHIP_NONE) {
        ESP_LOGW(TAG, "BMP/BME280 не знайдено на 0x76 або 0x77");
        return false;
    }

    // Soft reset
    write_reg(BME280_REG_RESET, 0xB6);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Читаємо калібрування
    if (!read_calibration()) {
        ESP_LOGE(TAG, "Не вдалося зчитати калібрування BMP/BME280");
        if (s_dev) {
            i2c_master_bus_rm_device(s_dev);
            s_dev = nullptr;
        }
        s_chip_type = BME_CHIP_NONE;
        return false;
    }

    // Налаштування:
    // Якщо BME280: ctrl_hum (0xF2) = 0x01 (osrs_h = 1x)
    if (s_chip_type == BME_CHIP_BME280) {
        write_reg(BME280_REG_CTRL_HUM, 0x01);
    }

    // ctrl_meas (0xF4): osrs_t=1 (001), osrs_p=1 (001), mode=normal (11) -> 0x27
    write_reg(BME280_REG_CTRL_MEAS, (1 << 5) | (1 << 2) | 0x03);

    // config (0xF5): t_sb=125ms (010), filter=4 (010) -> 0x48
    write_reg(BME280_REG_CONFIG, (2 << 5) | (2 << 2));

    ESP_LOGI(TAG, "Конфігурація %s завершена", (s_chip_type == BME_CHIP_BME280) ? "BME280" : "BMP280");
    return true;
}

static void bme280_task(void *pvParameters) {
    (void)pvParameters;
    uint8_t raw[8] = {0};
    int log_divider = 0;
    int err_cnt = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        // Оновлюємо кеш DS3231 на Core 0 (1 Гц), щоб Core 1 dashboard_tx ніколи не блокувався на I2C
        rtc_poll_once();

        if (!s_dev || s_chip_type == BME_CHIP_NONE) {
            // Спроба повторної ініціалізації, якщо датчик підключено на гарячу
            bme280_init();
            continue;
        }

        uint8_t read_len = (s_chip_type == BME_CHIP_BME280) ? 8 : 6;
        esp_err_t err = read_regs(BME280_REG_DATA, raw, read_len);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Помилка читання I2C: %s", esp_err_to_name(err));
            if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                s_data_valid = false;
                xSemaphoreGive(s_data_mutex);
            }
            if (++err_cnt >= 3) {
                err_cnt = 0;
                if (s_dev) {
                    i2c_master_bus_rm_device(s_dev);
                    s_dev = nullptr;
                }
                s_chip_type = BME_CHIP_NONE;
                lower_i2c_bus_reset();
            }
            continue;
        }
        err_cnt = 0;

        int32_t adc_P = (int32_t)(((uint32_t)raw[0] << 12) | ((uint32_t)raw[1] << 4) | ((uint32_t)raw[2] >> 4));
        int32_t adc_T = (int32_t)(((uint32_t)raw[3] << 12) | ((uint32_t)raw[4] << 4) | ((uint32_t)raw[5] >> 4));
        int32_t adc_H = 0;
        if (s_chip_type == BME_CHIP_BME280) {
            adc_H = (int32_t)(((uint32_t)raw[6] << 8) | (uint32_t)raw[7]);
        }

        // Температура
        float var1 = (((float)adc_T) / 16384.0f - ((float)s_calib.dig_T1) / 1024.0f) * ((float)s_calib.dig_T2);
        float var2 = ((((float)adc_T) / 131072.0f - ((float)s_calib.dig_T1) / 8192.0f) *
                      (((float)adc_T) / 131072.0f - ((float)s_calib.dig_T1) / 8192.0f)) * ((float)s_calib.dig_T3);
        float t_fine = var1 + var2;
        float temp_c = t_fine / 5120.0f;

        // Тиск
        float p_var1 = (t_fine / 2.0f) - 64000.0f;
        float p_var2 = p_var1 * p_var1 * ((float)s_calib.dig_P6) / 32768.0f;
        p_var2 = p_var2 + p_var1 * ((float)s_calib.dig_P5) * 2.0f;
        p_var2 = (p_var2 / 4.0f) + (((float)s_calib.dig_P4) * 65536.0f);
        p_var1 = (((float)s_calib.dig_P3) * p_var1 * p_var1 / 524288.0f + ((float)s_calib.dig_P2) * p_var1) / 524288.0f;
        p_var1 = (1.0f + p_var1 / 32768.0f) * ((float)s_calib.dig_P1);
        float press_pa = 0.0f;
        if (p_var1 > 0.0f) {
            press_pa = 1048576.0f - (float)adc_P;
            press_pa = (press_pa - (p_var2 / 4096.0f)) * 6250.0f / p_var1;
            p_var1 = ((float)s_calib.dig_P9) * press_pa * press_pa / 2147483648.0f;
            p_var2 = press_pa * ((float)s_calib.dig_P8) / 32768.0f;
            press_pa = press_pa + (p_var1 + p_var2 + ((float)s_calib.dig_P7)) / 16.0f;
        }
        float press_hpa = press_pa / 100.0f;

        // Вологість (тільки BME280)
        float hum_pct = 0.0f;
        if (s_chip_type == BME_CHIP_BME280) {
            float h_var = t_fine - 76800.0f;
            h_var = (adc_H - (((float)s_calib.dig_H4) * 64.0f + ((float)s_calib.dig_H5) / 16384.0f * h_var)) *
                    (((float)s_calib.dig_H2) / 65536.0f * (1.0f + ((float)s_calib.dig_H6) / 67108864.0f * h_var *
                    (1.0f + ((float)s_calib.dig_H3) / 67108864.0f * h_var)));
            h_var = h_var * (1.0f - ((float)s_calib.dig_H1) * h_var / 524288.0f);
            if (h_var > 100.0f) h_var = 100.0f;
            else if (h_var < 0.0f) h_var = 0.0f;
            hum_pct = h_var;
        }

        if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            s_cached_temp = temp_c;
            s_cached_press = press_hpa;
            s_cached_hum = hum_pct;
            s_data_valid = true;
            xSemaphoreGive(s_data_mutex);
        }

        // Періодичний лог (кожні 3 секунди, подібно до GPS)
        if (++log_divider >= 3) {
            log_divider = 0;
            if (s_chip_type == BME_CHIP_BME280) {
                ESP_LOGI(TAG, "BME280: %.1f C, %.1f hPa, %.1f %%RH", temp_c, press_hpa, hum_pct);
            } else {
                ESP_LOGI(TAG, "BMP280: %.1f C, %.1f hPa", temp_c, press_hpa);
            }
        }
    }
}

void bme280_start(void) {
    bme280_init();
    xTaskCreatePinnedToCore(bme280_task, "env_sens", 4096, NULL, 4, NULL, 0); // CORE 0: низький пріоритет (+1 КБ запасу під I2C reset)
}

bool bme280_get_data(float *out_temp_c, float *out_press_hpa, float *out_humidity_pct) {
    if (!s_data_valid || !s_data_mutex) return false;
    if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (!s_data_valid) {
            xSemaphoreGive(s_data_mutex);
            return false;
        }
        if (out_temp_c) *out_temp_c = s_cached_temp;
        if (out_press_hpa) *out_press_hpa = s_cached_press;
        if (out_humidity_pct) *out_humidity_pct = s_cached_hum;
        xSemaphoreGive(s_data_mutex);
        return true;
    }
    return false;
}

bme_chip_type_t bme280_get_chip_type(void) {
    return s_chip_type;
}
