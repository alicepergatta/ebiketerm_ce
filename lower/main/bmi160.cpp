#include "bmi160.h"
#include "i2c_bus.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "BMI160";

#define BMI160_ADDR_PRIMARY   0x69  // перемичка виставлена користувачем
#define BMI160_ADDR_SECONDARY 0x68

#define BMI160_REG_CHIP_ID    0x00
#define BMI160_REG_DATA       0x0C  // 12 байт: GYR_X_L..GYR_Z_H, ACC_X_L..ACC_Z_H
#define BMI160_REG_STATUS     0x1B
#define BMI160_REG_ACC_CONF   0x40
#define BMI160_REG_ACC_RANGE  0x41
#define BMI160_REG_GYR_CONF   0x42
#define BMI160_REG_GYR_RANGE  0x43
#define BMI160_REG_CMD        0x7E

#define BMI160_CHIP_ID        0xD1
#define BMI160_CMD_SOFT_RESET 0xB6
#define BMI160_CMD_ACC_NORMAL 0x11
#define BMI160_CMD_GYR_NORMAL 0x15

static i2c_master_dev_handle_t s_dev = nullptr;
static uint8_t s_active_addr = 0;
static bool s_available = false;
static bool s_warned_offline = false;
static SemaphoreHandle_t s_mutex = nullptr;
static bmi160_data_t s_cached_data = {};

static esp_err_t write_reg(uint8_t reg, uint8_t val) {
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    uint8_t pkt[2] = { reg, val };
    return i2c_master_transmit(s_dev, pkt, 2, 100);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *buf, size_t len) {
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100);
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
    uint8_t reg = BMI160_REG_CHIP_ID;
    esp_err_t err = i2c_master_transmit_receive(temp_dev, &reg, 1, &chip_id, 1, 100);

    if (err == ESP_OK && chip_id == BMI160_CHIP_ID) {
        s_dev = temp_dev;
        s_active_addr = addr;
        ESP_LOGI(TAG, "BMI160 виявлено (Chip ID: 0x%02X, Addr: 0x%02X)", chip_id, addr);
        return true;
    }

    i2c_master_bus_rm_device(temp_dev);
    return false;
}

bool bmi160_init(void) {
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }

    if (s_dev && s_available) {
        return true;
    }

    i2c_master_bus_handle_t bus = lower_i2c_bus_get();
    if (!bus) {
        if (!s_warned_offline) {
            ESP_LOGE(TAG, "I2C шина недоступна для BMI160");
            s_warned_offline = true;
        }
        return false;
    }

    // Пробуємо виключно 0x69 (перемичка BMI160), оскільки 0x68 зайнята DS3231 RTC
    if (!probe_device_at_addr(bus, BMI160_ADDR_PRIMARY)) {
        if (!s_warned_offline) {
            ESP_LOGW(TAG, "BMI160 не виявлено на 0x69 (очікує підключення)");
            s_warned_offline = true;
        }
        s_available = false;
        return false;
    }

    // Soft reset
    write_reg(BMI160_REG_CMD, BMI160_CMD_SOFT_RESET);
    vTaskDelay(pdMS_TO_TICKS(25));

    // Увімкнення акселерометра в normal mode
    write_reg(BMI160_REG_CMD, BMI160_CMD_ACC_NORMAL);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Увімкнення гіроскопа в normal mode
    write_reg(BMI160_REG_CMD, BMI160_CMD_GYR_NORMAL);
    vTaskDelay(pdMS_TO_TICKS(60));

    // Діапазон акселерометра: +/- 4g (0x05)
    write_reg(BMI160_REG_ACC_RANGE, 0x05);

    // Конфігурація акселерометра: 100Hz ODR, normal bandwidth (0x28)
    write_reg(BMI160_REG_ACC_CONF, 0x28);

    // Діапазон гіроскопа: +/- 1000 dps (0x01)
    write_reg(BMI160_REG_GYR_RANGE, 0x01);

    // Конфігурація гіроскопа: 100Hz ODR, normal bandwidth (0x28)
    write_reg(BMI160_REG_GYR_CONF, 0x28);

    s_available = true;
    s_warned_offline = false;
    ESP_LOGI(TAG, "BMI160 успішно налаштовано (+/-4g, +/-1000dps, 100Hz)");
    return true;
}

static void bmi160_task(void *pvParameters) {
    (void)pvParameters;
    uint8_t buf[12] = {0};
    int log_divider = 0;
    int err_cnt = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(100)); // 10 Гц оновлення

        if (!s_dev || !s_available) {
            // Тиха спроба виявити сенсор раз на 5 секунд без спаму в лог
            vTaskDelay(pdMS_TO_TICKS(5000));
            bmi160_init();
            continue;
        }

        esp_err_t err = read_regs(BMI160_REG_DATA, buf, 12);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Помилка читання даних: %s", esp_err_to_name(err));
            if (++err_cnt >= 3) {
                err_cnt = 0;
                s_available = false;
                if (s_dev) {
                    i2c_master_bus_rm_device(s_dev);
                    s_dev = nullptr;
                }
                lower_i2c_bus_reset();
            }
            continue;
        }
        err_cnt = 0;

        // Порядок у BMI160_REG_DATA (0x0C):
        // 0..1: GYR_X, 2..3: GYR_Y, 4..5: GYR_Z
        // 6..7: ACC_X, 8..9: ACC_Y, 10..11: ACC_Z
        int16_t raw_gx = (int16_t)(buf[0] | (buf[1] << 8));
        int16_t raw_gy = (int16_t)(buf[2] | (buf[3] << 8));
        int16_t raw_gz = (int16_t)(buf[4] | (buf[5] << 8));

        int16_t raw_ax = (int16_t)(buf[6] | (buf[7] << 8));
        int16_t raw_ay = (int16_t)(buf[8] | (buf[9] << 8));
        int16_t raw_az = (int16_t)(buf[10] | (buf[11] << 8));

        // Конвертація (+/- 4g -> 8192 LSB/g, +/- 1000 dps -> 32.768 LSB/dps)
        float ax = (float)raw_ax / 8192.0f;
        float ay = (float)raw_ay / 8192.0f;
        float az = (float)raw_az / 8192.0f;

        float gx = (float)raw_gx / 32.768f;
        float gy = (float)raw_gy / 32.768f;
        float gz = (float)raw_gz / 32.768f;

        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            s_cached_data.ax = ax;
            s_cached_data.ay = ay;
            s_cached_data.az = az;
            s_cached_data.gx = gx;
            s_cached_data.gy = gy;
            s_cached_data.gz = gz;
            xSemaphoreGive(s_mutex);
        }

        // Періодичний лог (кожні 3 секунди, ~30 циклів по 100мс)
        if (++log_divider >= 30) {
            log_divider = 0;
            ESP_LOGI(TAG, "Accel[g]=(%.2f, %.2f, %.2f) Gyro[dps]=(%.1f, %.1f, %.1f)",
                     ax, ay, az, gx, gy, gz);
        }
    }
}

void bmi160_start(void) {
    bmi160_init();
    xTaskCreatePinnedToCore(bmi160_task, "bmi160", 4096, NULL, 4, NULL, 0); // CORE 0 (+1 КБ запасу стеку)
}

bool bmi160_is_available(void) {
    return s_available;
}

bool bmi160_get_data(bmi160_data_t *out_data) {
    if (!s_available || !s_mutex || !out_data) return false;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        *out_data = s_cached_data;
        xSemaphoreGive(s_mutex);
        return true;
    }
    return false;
}
