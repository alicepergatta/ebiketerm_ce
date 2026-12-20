#include "i2c_bus.h"
#include "config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "I2C_BUS";
static i2c_master_bus_handle_t s_bus = nullptr;
static SemaphoreHandle_t s_bus_mux = nullptr;

i2c_master_bus_handle_t lower_i2c_bus_get(void) {
    if (!s_bus_mux) {
        s_bus_mux = xSemaphoreCreateMutex();
    }
    if (!s_bus) {
        i2c_master_bus_config_t bus_cfg = {};
        bus_cfg.i2c_port = RTC_I2C_PORT;
        bus_cfg.sda_io_num = (gpio_num_t)RTC_SDA;
        bus_cfg.scl_io_num = (gpio_num_t)RTC_SCL;
        bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        bus_cfg.glitch_ignore_cnt = 7;
        bus_cfg.flags.enable_internal_pullup = true;
        esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create I2C bus (SDA=%d, SCL=%d): %s", RTC_SDA, RTC_SCL, esp_err_to_name(err));
            return nullptr;
        }
        ESP_LOGI(TAG, "I2C bus initialized (SDA=%d, SCL=%d)", RTC_SDA, RTC_SCL);
    }
    return s_bus;
}

esp_err_t lower_i2c_bus_reset(void) {
    if (!s_bus) return ESP_ERR_INVALID_STATE;
    if (s_bus_mux && xSemaphoreTake(s_bus_mux, pdMS_TO_TICKS(200)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    ESP_LOGW(TAG, "Resetting I2C0 bus after repeated I/O errors...");
    esp_err_t err = i2c_master_bus_reset(s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_master_bus_reset failed: %s", esp_err_to_name(err));
    }
    if (s_bus_mux) xSemaphoreGive(s_bus_mux);
    return err;
}
