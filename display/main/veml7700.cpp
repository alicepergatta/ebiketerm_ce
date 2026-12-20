#include "veml7700.h"
#include "config.h"
#include "can_link.h"
#include "can_ota.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <math.h>

static const char *TAG = "VEML7700";

#define VEML7700_I2C_ADDR       0x10

#define VEML7700_REG_ALS_CONF   0x00
#define VEML7700_REG_ALS_WH     0x01
#define VEML7700_REG_ALS_WL     0x02
#define VEML7700_REG_PWR_SAVING 0x03
#define VEML7700_REG_ALS_DATA   0x04
#define VEML7700_REG_WHITE_DATA 0x05
#define VEML7700_REG_ALS_INT    0x06
#define VEML7700_REG_ID         0x07

#define BME280_ADDR_1           0x76
#define BME280_ADDR_2           0x77
#define BME280_REG_CHIP_ID      0xD0
#define BME280_REG_RESET        0xE0
#define BME280_REG_CTRL_HUM     0xF2
#define BME280_REG_CTRL_MEAS    0xF4
#define BME280_REG_CONFIG       0xF5
#define BME280_REG_DATA         0xF7
#define CHIP_ID_BMP280          0x58
#define CHIP_ID_BME280          0x60

struct DispBmeCalib {
    uint16_t dig_T1; int16_t dig_T2, dig_T3;
    uint16_t dig_P1; int16_t dig_P2, dig_P3, dig_P4, dig_P5, dig_P6, dig_P7, dig_P8, dig_P9;
    uint8_t  dig_H1; int16_t dig_H2; uint8_t dig_H3; int16_t dig_H4, dig_H5; int8_t dig_H6;
};

static i2c_master_bus_handle_t s_bus = nullptr;
static i2c_master_dev_handle_t s_dev = nullptr;
static bool s_available = false;
static SemaphoreHandle_t s_mutex = nullptr;
static portMUX_TYPE s_data_mux = portMUX_INITIALIZER_UNLOCKED;

static float s_cached_lux = 0.0f;
static uint16_t s_cached_raw_als = 0;
static uint16_t s_cached_raw_white = 0;

// BME280/BMP280 на тій самій I2C шині дисплея
static i2c_master_dev_handle_t s_bme_dev = nullptr;
static uint8_t s_bme_chip_type = 0; // 0=none, 1=BMP280, 2=BME280
static DispBmeCalib s_bme_calib = {};
static float s_bme_temp = 0.0f;
static float s_bme_press = 0.0f;
static float s_bme_hum = 0.0f;
static bool  s_bme_valid = false;

static esp_err_t write_reg16(uint8_t reg, uint16_t val) {
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    uint8_t pkt[3] = { reg, (uint8_t)(val & 0xFF), (uint8_t)(val >> 8) };
    return i2c_master_transmit(s_dev, pkt, 3, 100);
}

static esp_err_t read_reg16(uint8_t reg, uint16_t *val) {
    if (!s_dev || !val) return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, 2, 100);
    if (err == ESP_OK) {
        *val = (uint16_t)(buf[0] | (buf[1] << 8));
    }
    return err;
}

static esp_err_t bme_write_reg(uint8_t reg, uint8_t val) {
    if (!s_bme_dev) return ESP_ERR_INVALID_STATE;
    uint8_t pkt[2] = { reg, val };
    return i2c_master_transmit(s_bme_dev, pkt, 2, 100);
}

static esp_err_t bme_read_regs(uint8_t reg, uint8_t *buf, size_t len) {
    if (!s_bme_dev) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit_receive(s_bme_dev, &reg, 1, buf, len, 100);
}

static bool bme_read_calibration(void) {
    uint8_t b[24] = {0};
    if (bme_read_regs(0x88, b, 24) != ESP_OK) return false;

    s_bme_calib.dig_T1 = (uint16_t)(b[0] | (b[1] << 8));
    s_bme_calib.dig_T2 = (int16_t)(b[2] | (b[3] << 8));
    s_bme_calib.dig_T3 = (int16_t)(b[4] | (b[5] << 8));

    s_bme_calib.dig_P1 = (uint16_t)(b[6] | (b[7] << 8));
    s_bme_calib.dig_P2 = (int16_t)(b[8] | (b[9] << 8));
    s_bme_calib.dig_P3 = (int16_t)(b[10] | (b[11] << 8));
    s_bme_calib.dig_P4 = (int16_t)(b[12] | (b[13] << 8));
    s_bme_calib.dig_P5 = (int16_t)(b[14] | (b[15] << 8));
    s_bme_calib.dig_P6 = (int16_t)(b[16] | (b[17] << 8));
    s_bme_calib.dig_P7 = (int16_t)(b[18] | (b[19] << 8));
    s_bme_calib.dig_P8 = (int16_t)(b[20] | (b[21] << 8));
    s_bme_calib.dig_P9 = (int16_t)(b[22] | (b[23] << 8));

    if (s_bme_chip_type == 2) {
        uint8_t h1 = 0;
        if (bme_read_regs(0xA1, &h1, 1) != ESP_OK) return false;
        s_bme_calib.dig_H1 = h1;

        uint8_t e[7] = {0};
        if (bme_read_regs(0xE1, e, 7) != ESP_OK) return false;
        s_bme_calib.dig_H2 = (int16_t)(e[0] | (e[1] << 8));
        s_bme_calib.dig_H3 = (uint8_t)e[2];
        s_bme_calib.dig_H4 = (int16_t)(((int8_t)e[3] << 4) | (e[4] & 0x0F));
        s_bme_calib.dig_H5 = (int16_t)(((int8_t)e[5] << 4) | ((e[4] >> 4) & 0x0F));
        s_bme_calib.dig_H6 = (int8_t)e[6];
    }
    return true;
}

static bool bme_init_on_bus(i2c_master_bus_handle_t bus) {
    if (s_bme_dev) {
        i2c_master_bus_rm_device(s_bme_dev);
        s_bme_dev = nullptr;
    }
    s_bme_chip_type = 0;
    s_bme_valid = false;

    const uint8_t addrs[2] = { BME280_ADDR_1, BME280_ADDR_2 };
    for (int i = 0; i < 2; i++) {
        uint8_t addr = addrs[i];
        if (i2c_master_probe(bus, addr, 50) != ESP_OK) continue;

        i2c_device_config_t dev_cfg = {};
        dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        dev_cfg.device_address = addr;
        dev_cfg.scl_speed_hz = 50000;
        i2c_master_dev_handle_t tdev = nullptr;
        if (i2c_master_bus_add_device(bus, &dev_cfg, &tdev) != ESP_OK) continue;

        uint8_t reg = BME280_REG_CHIP_ID;
        uint8_t cid = 0;
        if (i2c_master_transmit_receive(tdev, &reg, 1, &cid, 1, 200) == ESP_OK &&
            (cid == CHIP_ID_BME280 || cid == CHIP_ID_BMP280)) {
            s_bme_dev = tdev;
            s_bme_chip_type = (cid == CHIP_ID_BME280) ? 2 : 1;
            bme_write_reg(BME280_REG_RESET, 0xB6);
            vTaskDelay(pdMS_TO_TICKS(10));
            if (!bme_read_calibration()) {
                i2c_master_bus_rm_device(s_bme_dev);
                s_bme_dev = nullptr;
                s_bme_chip_type = 0;
                continue;
            }
            if (s_bme_chip_type == 2) {
                bme_write_reg(BME280_REG_CTRL_HUM, 0x01);
            }
            bme_write_reg(BME280_REG_CTRL_MEAS, (1 << 5) | (1 << 2) | 0x03);
            bme_write_reg(BME280_REG_CONFIG, (2 << 5) | (2 << 2));
            ESP_LOGI(TAG, "Display %s ініціалізовано на 0x%02X (ID=0x%02X)",
                     (s_bme_chip_type == 2) ? "BME280" : "BMP280", addr, cid);
            return true;
        }
        i2c_master_bus_rm_device(tdev);
    }
    return false;
}

static bool bme_read_sample(float *out_t, float *out_p, float *out_h) {
    if (!s_bme_dev || s_bme_chip_type == 0) return false;
    uint8_t raw[8] = {0};
    uint8_t read_len = (s_bme_chip_type == 2) ? 8 : 6;
    if (bme_read_regs(BME280_REG_DATA, raw, read_len) != ESP_OK) return false;

    int32_t adc_P = (int32_t)(((uint32_t)raw[0] << 12) | ((uint32_t)raw[1] << 4) | ((uint32_t)raw[2] >> 4));
    int32_t adc_T = (int32_t)(((uint32_t)raw[3] << 12) | ((uint32_t)raw[4] << 4) | ((uint32_t)raw[5] >> 4));
    int32_t adc_H = (s_bme_chip_type == 2) ? (int32_t)(((uint32_t)raw[6] << 8) | (uint32_t)raw[7]) : 0;

    float var1 = (((float)adc_T) / 16384.0f - ((float)s_bme_calib.dig_T1) / 1024.0f) * ((float)s_bme_calib.dig_T2);
    float var2 = ((((float)adc_T) / 131072.0f - ((float)s_bme_calib.dig_T1) / 8192.0f) *
                  (((float)adc_T) / 131072.0f - ((float)s_bme_calib.dig_T1) / 8192.0f)) * ((float)s_bme_calib.dig_T3);
    float t_fine = var1 + var2;
    float temp_c = t_fine / 5120.0f;

    float p_var1 = (t_fine / 2.0f) - 64000.0f;
    float p_var2 = p_var1 * p_var1 * ((float)s_bme_calib.dig_P6) / 32768.0f;
    p_var2 = p_var2 + p_var1 * ((float)s_bme_calib.dig_P5) * 2.0f;
    p_var2 = (p_var2 / 4.0f) + (((float)s_bme_calib.dig_P4) * 65536.0f);
    p_var1 = (((float)s_bme_calib.dig_P3) * p_var1 * p_var1 / 524288.0f + ((float)s_bme_calib.dig_P2) * p_var1) / 524288.0f;
    p_var1 = (1.0f + p_var1 / 32768.0f) * ((float)s_bme_calib.dig_P1);
    float press_pa = 0.0f;
    if (p_var1 > 0.0f) {
        press_pa = 1048576.0f - (float)adc_P;
        press_pa = (press_pa - (p_var2 / 4096.0f)) * 6250.0f / p_var1;
        p_var1 = ((float)s_bme_calib.dig_P9) * press_pa * press_pa / 2147483648.0f;
        p_var2 = press_pa * ((float)s_bme_calib.dig_P8) / 32768.0f;
        press_pa = press_pa + (p_var1 + p_var2 + ((float)s_bme_calib.dig_P7)) / 16.0f;
    }
    float press_hpa = press_pa / 100.0f;

    float hum_pct = 0.0f;
    if (s_bme_chip_type == 2) {
        float h_var = t_fine - 76800.0f;
        h_var = (adc_H - (((float)s_bme_calib.dig_H4) * 64.0f + ((float)s_bme_calib.dig_H5) / 16384.0f * h_var)) *
                (((float)s_bme_calib.dig_H2) / 65536.0f * (1.0f + ((float)s_bme_calib.dig_H6) / 67108864.0f * h_var *
                (1.0f + ((float)s_bme_calib.dig_H3) / 67108864.0f * h_var)));
        h_var = h_var * (1.0f - ((float)s_bme_calib.dig_H1) * h_var / 524288.0f);
        if (h_var > 100.0f) h_var = 100.0f;
        else if (h_var < 0.0f) h_var = 0.0f;
        hum_pct = h_var;
    }

    *out_t = temp_c;
    *out_p = press_hpa;
    *out_h = hum_pct;
    return true;
}

static int s_active_sda = DISP_I2C_SDA;
static int s_active_scl = DISP_I2C_SCL;

// Апаратне розблокування I2C-шини: 9 тактів SCL + STOP, якщо ведений тримає SDA в LOW
static void disp_i2c_bus_recover(int sda, int scl) {
    int pwr = disp_pwr_hold_pin();
    if (sda == pwr || scl == pwr || sda < 0 || scl < 0) return;
    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << sda) | (1ULL << scl);
    io.mode = GPIO_MODE_INPUT_OUTPUT_OD;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_config(&io);
    gpio_set_level((gpio_num_t)sda, 1);
    gpio_set_level((gpio_num_t)scl, 1);
    esp_rom_delay_us(10);
    if (gpio_get_level((gpio_num_t)sda) == 0) {
        ESP_LOGW(TAG, "I2C SDA=%d stuck LOW -> sending 9 SCL recovery pulses", sda);
        for (int i = 0; i < 9; i++) {
            gpio_set_level((gpio_num_t)scl, 0);
            esp_rom_delay_us(10);
            gpio_set_level((gpio_num_t)scl, 1);
            esp_rom_delay_us(10);
            if (gpio_get_level((gpio_num_t)sda) == 1) break;
        }
        // STOP condition: SDA LOW -> SCL HIGH -> SDA HIGH
        gpio_set_level((gpio_num_t)sda, 0);
        esp_rom_delay_us(10);
        gpio_set_level((gpio_num_t)scl, 1);
        esp_rom_delay_us(10);
        gpio_set_level((gpio_num_t)sda, 1);
        esp_rom_delay_us(10);
    }
}

static bool try_init_pins(int sda, int scl) {
    if (s_dev) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = nullptr;
    }
    if (s_bme_dev) {
        i2c_master_bus_rm_device(s_bme_dev);
        s_bme_dev = nullptr;
    }
    if (s_bus) {
        i2c_del_master_bus(s_bus);
        s_bus = nullptr;
    }
    s_available = false;
    s_bme_chip_type = 0;
    s_bme_valid = false;

    disp_i2c_bus_recover(sda, scl);

    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port = I2C_NUM_0;
    bus_cfg.sda_io_num = (gpio_num_t)sda;
    bus_cfg.scl_io_num = (gpio_num_t)scl;
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = true;

    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        return false;
    }

    // Перевірка справності шини: зарезервована адреса 0x03 не повинна відповідати ACK!
    if (i2c_master_probe(s_bus, 0x03, 20) == ESP_OK) {
        ESP_LOGW(TAG, "Помилка шини на SDA=%d SCL=%d: лінія SDA закорочена на GND (0x03 дав ACK)", sda, scl);
        return false;
    }

    // 1) Спроба ініціалізації VEML7700 (0x10)
    if (i2c_master_probe(s_bus, VEML7700_I2C_ADDR, 50) == ESP_OK) {
        i2c_device_config_t dev_cfg = {};
        dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        dev_cfg.device_address = VEML7700_I2C_ADDR;
        dev_cfg.scl_speed_hz = 50000;

        if (i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev) == ESP_OK) {
            bool id_ok = true;
            uint16_t dev_id = 0;
            if (read_reg16(VEML7700_REG_ID, &dev_id) == ESP_OK) {
                uint8_t id_low = (uint8_t)(dev_id & 0xFF);
                if (id_low != 0x81 && (dev_id >> 8) != 0x81) {
                    ESP_LOGW(TAG, "Пристрій на 0x10 не є VEML7700 (ID=0x%04X)", dev_id);
                    id_ok = false;
                }
            }
            if (id_ok && write_reg16(VEML7700_REG_ALS_CONF, 0x0000) == ESP_OK) {
                write_reg16(VEML7700_REG_PWR_SAVING, 0x0000);
                vTaskDelay(pdMS_TO_TICKS(10));
                s_available = true;
                ESP_LOGI(TAG, "VEML7700 успішно ініціалізовано на 0x10 (SDA=%d, SCL=%d)", sda, scl);
            } else {
                i2c_master_bus_rm_device(s_dev);
                s_dev = nullptr;
            }
        }
    }

    // 2) Спроба ініціалізації BME280/BMP280 (0x76 або 0x77) на цій же шині
    bool bme_ok = bme_init_on_bus(s_bus);

    if (s_available || bme_ok) {
        s_active_sda = sda;
        s_active_scl = scl;
        return true;
    }
    return false;
}

bool veml7700_init(void) {
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }

    if (s_bus && (s_available || s_bme_chip_type != 0)) {
        return true;
    }

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        int sda = disp_i2c_sda_pin();
        int scl = disp_i2c_scl_pin();
        int pairs[][2] = {
            { sda, scl },
            { scl, sda }  // swap fallback
        };
        for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
            if (try_init_pins(pairs[i][0], pairs[i][1])) {
                xSemaphoreGive(s_mutex);
                return true;
            }
        }

        s_available = false;
        s_bme_chip_type = 0;
        s_bme_valid = false;
        xSemaphoreGive(s_mutex);
    }
    return false;
}

void veml7700_scan_i2c(void) {
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return;
    }

    int pairs[][2] = {
        { 5, 4 },   // SDA=5, SCL=4 (HW v1.8)
        { 4, 5 },   // SDA=4, SCL=5 (swap)
        { 1, 4 },   // SDA=1, SCL=4 (HW v1.1)
        { 4, 1 },   // SDA=4, SCL=1
        { 16, 17 }, // SDA=16 (TXD), SCL=17 (RXD)
        { 17, 16 }  // SDA=17 (RXD), SCL=16 (TXD)
    };

    int pwr_pin = disp_pwr_hold_pin();
    printf("\n=== I2C BUS SCANNER & PIN DIAGNOSTICS ===\n");
    for (size_t p = 0; p < sizeof(pairs) / sizeof(pairs[0]); p++) {
        int sda = pairs[p][0];
        int scl = pairs[p][1];
        if (sda == pwr_pin || scl == pwr_pin) {
            printf("\n--- Пропуск (SDA=GPIO%d, SCL=GPIO%d): конфлікт з IGN_LATCH GPIO%d ---\n", sda, scl, pwr_pin);
            continue;
        }
        printf("\n--- Сканування (SDA=GPIO%d, SCL=GPIO%d) ---\n", sda, scl);

        if (s_dev) {
            i2c_master_bus_rm_device(s_dev);
            s_dev = nullptr;
        }
        if (s_bme_dev) {
            i2c_master_bus_rm_device(s_bme_dev);
            s_bme_dev = nullptr;
        }
        if (s_bus) {
            i2c_del_master_bus(s_bus);
            s_bus = nullptr;
        }
        s_available = false;
        s_bme_chip_type = 0;
        s_bme_valid = false;

        // Тест логічних рівнів пінів з внутрішнім pull-up
        gpio_set_direction((gpio_num_t)sda, GPIO_MODE_INPUT);
        gpio_set_pull_mode((gpio_num_t)sda, GPIO_PULLUP_ONLY);
        gpio_set_direction((gpio_num_t)scl, GPIO_MODE_INPUT);
        gpio_set_pull_mode((gpio_num_t)scl, GPIO_PULLUP_ONLY);
        vTaskDelay(pdMS_TO_TICKS(5));
        int sda_lvl = gpio_get_level((gpio_num_t)sda);
        int scl_lvl = gpio_get_level((gpio_num_t)scl);
        printf("  Рівні у спокої: SDA(GPIO%d)=%d, SCL(GPIO%d)=%d\n", sda, sda_lvl, scl, scl_lvl);

        i2c_master_bus_config_t bus_cfg = {};
        bus_cfg.i2c_port = I2C_NUM_0;
        bus_cfg.sda_io_num = (gpio_num_t)sda;
        bus_cfg.scl_io_num = (gpio_num_t)scl;
        bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        bus_cfg.glitch_ignore_cnt = 7;
        bus_cfg.flags.enable_internal_pullup = true;

        if (i2c_new_master_bus(&bus_cfg, &s_bus) != ESP_OK) {
            printf("  [-] Помилка створення шини на SDA=%d, SCL=%d\n", sda, scl);
            continue;
        }

        // Перевірка на "залипання" шини (якщо 0x03 дає ACK)
        if (i2c_master_probe(s_bus, 0x03, 20) == ESP_OK) {
            printf("  [!] ШИНА НЕСПРАВНА: резервна адреса 0x03 дає ACK -> SDA лінія притягнута до GND!\n");
            continue;
        }

        int found = 0;
        for (uint8_t addr = 1; addr < 127; addr++) {
            if (i2c_master_probe(s_bus, addr, 20) == ESP_OK) {
                printf("  [+] Знайдено I2C пристрій на адресі: 0x%02X\n", addr);
                found++;
            }
        }

        // Спроба прямого опитування VEML7700 (0x10) транзакцією читання reg 0x04
        {
            i2c_device_config_t dev_cfg = {};
            dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
            dev_cfg.device_address = 0x10;
            dev_cfg.scl_speed_hz = 20000;
            i2c_master_dev_handle_t tdev = nullptr;
            if (i2c_master_bus_add_device(s_bus, &dev_cfg, &tdev) == ESP_OK) {
                uint8_t reg = 0x04;
                uint8_t rx[2] = {0};
                if (i2c_master_transmit_receive(tdev, &reg, 1, rx, 2, 50) == ESP_OK) {
                    uint16_t als = (uint16_t)(rx[0] | (rx[1] << 8));
                    printf("  [★] VEML7700 ВІДГУКНУВСЯ НА 0x10! Raw ALS=%u (%.1f lx)\n", als, als * 0.0792f);
                    found++;
                }
                i2c_master_bus_rm_device(tdev);
            }
        }

        // Спроба прямого опитування BME280 (0x76 або 0x77) читанням Chip ID (reg 0xD0)
        for (uint8_t bme_a = 0x76; bme_a <= 0x77; bme_a++) {
            i2c_device_config_t dev_cfg = {};
            dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
            dev_cfg.device_address = bme_a;
            dev_cfg.scl_speed_hz = 20000;
            i2c_master_dev_handle_t tdev = nullptr;
            if (i2c_master_bus_add_device(s_bus, &dev_cfg, &tdev) == ESP_OK) {
                uint8_t reg = 0xD0;
                uint8_t cid = 0;
                if (i2c_master_transmit_receive(tdev, &reg, 1, &cid, 1, 50) == ESP_OK) {
                    printf("  [★] BME280 ВІДГУКНУВСЯ НА 0x%02X! Chip ID=0x%02X\n", bme_a, cid);
                    found++;
                }
                i2c_master_bus_rm_device(tdev);
            }
        }

        if (found == 0) {
            printf("  [-] Справжніх I2C пристроїв не виявлено.\n");
        }
        fflush(stdout);
    }
    printf("=== КІНЕЦЬ СКАНУВАННЯ ===\n\n");
    fflush(stdout);

    xSemaphoreGive(s_mutex);
    veml7700_init();
}

static void veml7700_task(void *pvParameters) {
    (void)pvParameters;
    int log_divider = 0;
    int consecutive_errs = 0;
    int bme_errs = 0;
    int can_tx_divider = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(200)); // опитування 5 Гц

        if (!s_bus || (!s_available && s_bme_chip_type == 0)) {
            vTaskDelay(pdMS_TO_TICKS(3000));
            veml7700_init();
            continue;
        }

        // 1) Опитування VEML7700 (5 Гц)
        bool lux_read_ok = false;
        float lux = 0.0f;
        uint16_t raw_als = 0, raw_white = 0;

        if (s_available && s_dev) {
            esp_err_t err1 = ESP_FAIL, err2 = ESP_FAIL;
            if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                if (s_dev && s_available) {
                    err1 = read_reg16(VEML7700_REG_ALS_DATA, &raw_als);
                    err2 = read_reg16(VEML7700_REG_WHITE_DATA, &raw_white);
                }
                xSemaphoreGive(s_mutex);
            }
            if (err1 != ESP_OK || err2 != ESP_OK) {
                if (++consecutive_errs >= 3) {
                    ESP_LOGW(TAG, "VEML7700 зв'язок втрачено (3 помилки підряд) -> I2C bus reset");
                    s_available = false;
                    consecutive_errs = 0;
                    if (s_bus && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                        i2c_master_bus_reset(s_bus);
                        xSemaphoreGive(s_mutex);
                    }
                }
            } else {
                consecutive_errs = 0;
                lux = (float)raw_als * 0.0672f;
                if (lux > 1000.0f) {
                    lux = 6.0135e-13f * powf(lux, 4) - 9.3924e-9f * powf(lux, 3)
                        + 8.1488e-5f * powf(lux, 2) + 1.0023f * lux;
                }
                taskENTER_CRITICAL(&s_data_mux);
                s_cached_lux = lux;
                s_cached_raw_als = raw_als;
                s_cached_raw_white = raw_white;
                taskEXIT_CRITICAL(&s_data_mux);
                lux_read_ok = true;
            }
        }

        // 2) Раз на секунду (~1 Гц): відправка VEML7700 + опитування й відправка BME280
        if (++can_tx_divider >= 5) {
            can_tx_divider = 0;
            bool ota_active = can_ota_is_active();

            // Незалежне відновлення одного з датчиків кожні ~10 с, якщо інший ще живий
            static int reprobe_sec = 0;
            if (++reprobe_sec >= 10) {
                reprobe_sec = 0;
                if (s_bus && (!s_available || s_bme_chip_type == 0) &&
                    xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    if (!s_available && s_dev && write_reg16(VEML7700_REG_ALS_CONF, 0x0000) == ESP_OK) {
                        write_reg16(VEML7700_REG_PWR_SAVING, 0x0000);
                        s_available = true;
                        ESP_LOGI(TAG, "VEML7700 відновлено на шині");
                    }
                    if (s_bme_chip_type == 0) {
                        bme_init_on_bus(s_bus);
                    }
                    xSemaphoreGive(s_mutex);
                }
            }

            if (lux_read_ok && !ota_active) {
                ebt_disp_sensors_t sens = {
                    .lux = lux,
                    .raw_als = raw_als,
                    .raw_white = raw_white
                };
                uint8_t can_buf[8];
                ebt_disp_sensors_pack(can_buf, &sens);
                can_send_std(EBT_ID_DISP_SENSORS, can_buf);
            }

            // Опитування локального BME280/BMP280 (1 Гц)
            float t_c = 0.0f, p_hpa = 0.0f, h_pct = 0.0f;
            bool bme_ok = false;
            if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                if (s_bme_dev && s_bme_chip_type != 0) {
                    if (bme_read_sample(&t_c, &p_hpa, &h_pct)) {
                        taskENTER_CRITICAL(&s_data_mux);
                        s_bme_temp = t_c;
                        s_bme_press = p_hpa;
                        s_bme_hum = h_pct;
                        s_bme_valid = true;
                        taskEXIT_CRITICAL(&s_data_mux);
                        bme_errs = 0;
                        bme_ok = true;
                    } else if (++bme_errs >= 3) {
                        ESP_LOGW(TAG, "Display BME280 зв'язок втрачено (3 помилки підряд) -> I2C reset");
                        taskENTER_CRITICAL(&s_data_mux);
                        s_bme_valid = false;
                        taskEXIT_CRITICAL(&s_data_mux);
                        bme_errs = 0;
                        s_bme_chip_type = 0;
                        if (s_bus) i2c_master_bus_reset(s_bus);
                    }
                }
                xSemaphoreGive(s_mutex);
            }

            if (!ota_active) {
                ebt_dash_env_t env = {};
                if (bme_ok) {
                    env.t_amb = t_c;
                    env.press_hpa = p_hpa;
                    env.humidity = (uint8_t)fminf(100.0f, fmaxf(0.0f, h_pct));
                    env.flags = EBT_ENV_FLAG_VALID | EBT_ENV_ACTIVE_SET(EBT_ENV_ACTIVE_DISP);
                } else {
                    env.flags = 0;
                }
                uint8_t env_buf[8];
                ebt_dash_env_pack(env_buf, &env);
                can_send_std(EBT_ID_DISP_ENV, env_buf);
            }
        }

        // Періодичний лог (кожні ~3 секунди)
        if (++log_divider >= 15) {
            log_divider = 0;
            if (s_available) {
                ESP_LOGI(TAG, "Освітленість: %.1f lux (raw=%u, white=%u)", s_cached_lux, s_cached_raw_als, s_cached_raw_white);
            }
            if (s_bme_valid) {
                ESP_LOGI(TAG, "Display %s: %.1f C, %.1f hPa, %.1f %%RH",
                         (s_bme_chip_type == 2) ? "BME280" : "BMP280",
                         s_bme_temp, s_bme_press, s_bme_hum);
            }
        }
    }
}

void veml7700_start(void) {
    veml7700_init();
    xTaskCreate(veml7700_task, "veml7700", 4096, NULL, 4, NULL);
}

bool veml7700_is_available(void) {
    return s_available;
}

bool veml7700_get_lux(float *out_lux) {
    if (!s_available || !out_lux) return false;
    taskENTER_CRITICAL(&s_data_mux);
    *out_lux = s_cached_lux;
    taskEXIT_CRITICAL(&s_data_mux);
    return true;
}

bool veml7700_get_raw(uint16_t *out_als, uint16_t *out_white) {
    if (!s_available) return false;
    taskENTER_CRITICAL(&s_data_mux);
    if (out_als) *out_als = s_cached_raw_als;
    if (out_white) *out_white = s_cached_raw_white;
    taskEXIT_CRITICAL(&s_data_mux);
    return true;
}

bool disp_bme280_is_available(void) {
    return s_bme_valid && (s_bme_chip_type != 0);
}

bool disp_bme280_get_data(float *out_temp_c, float *out_press_hpa, float *out_hum_pct) {
    bool valid;
    float t, p, h;
    taskENTER_CRITICAL(&s_data_mux);
    valid = s_bme_valid;
    t = s_bme_temp; p = s_bme_press; h = s_bme_hum;
    taskEXIT_CRITICAL(&s_data_mux);
    if (!valid) return false;
    if (out_temp_c)    *out_temp_c    = t;
    if (out_press_hpa) *out_press_hpa = p;
    if (out_hum_pct)   *out_hum_pct   = h;
    return true;
}

const char *disp_bme280_chip_name(void) {
    if (s_bme_chip_type == 2) return "BME280";
    if (s_bme_chip_type == 1) return "BMP280";
    return "NONE";
}
