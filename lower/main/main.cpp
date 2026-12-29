// ebiketerm LOWER (ESP32-S3) — нижній контролер / VCU.
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "sd_storage.h"
#include "config.h"
#include "ebike_data.h"
#include "speed_sensor.h"
#include "pas_sensor.h"
#include "can_link.h"
#include "dashboard_tx.h"
#include "rtc_ds3231.h"
#include "vesc_id.h"
#include "ota_mgr.h"
#include "build_info.h"
#include "ws2812.h"
#include "bme280.h"
#include "bmi160.h"
#include "gps.h"
#include "cli_console.h"
#include "ble_server.h"
#include "ebt_edition.h"

static const char *TAG = "MAIN";

extern "C" void app_main(void)
{
    // NVS
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    // САМОПІДХВАТ ЖИВЛЕННЯ — рано. Кнопка (через діод D8) дала стартовий імпульс на
    // оптопару U15; тримаємо себе (і VESC / понижайку U12) увімкненими через Q2 після відпускання кнопки.
    {
        gpio_config_t io = {};
        io.pin_bit_mask = (1ULL << IGN_EN_LWR);
        io.mode = GPIO_MODE_OUTPUT;
        gpio_config(&io);
        gpio_set_level(IGN_EN_LWR, 1);
    }

    ebt_edition_init();
    ESP_LOGI(TAG, "ebiketerm lower boot %s [%s]", EBT_BUILD_STR, ebt_edition_tag());

    // Підсистеми
    EbikeData::instance();                 // налаштування/статистика з NVS
    SpeedSensor::instance().init();        // Hall-тахометр (ISR на PIN_SPEED_SENSOR)
    PasSensor::instance().init();          // PAS-сенсор (ISR на PIN_PAS)
    speed_sensor_start();                  // задача, що смикає update() — без неї датчик мовчить
    gps_test_start();
    rtc_init(); //RTC init
    ws2812_init(); // WS2812 addressable strips init
    {
        EbikeSettings st = EbikeData::instance().getSettings();
        ws2812_set_color(st.ws2812_r, st.ws2812_g, st.ws2812_b);
        ws2812_cfg_t wcfg = {
            .wled1_mode   = st.wled1_mode,
            .wled1_count  = st.wled1_count,
            .wled1_bright = st.wled1_bright,
            .wled2_mode   = st.wled2_mode,
            .wled2_count  = st.wled2_count,
            .wled2_bright = st.wled2_bright,
            .wled2_zigzag = st.wled2_zigzag,
            .wled_swap    = st.wled_swap,
        };
        ws2812_set_config(&wcfg);
    }
    bme280_start(); // BMP/BME280 init and background task
    bmi160_start(); // BMI160 6-axis IMU init and background task
    if (sd_init()) { //SD init
    sd_logging_start();
}
// --- виставити час ОДИН раз, потім закоментувати (DS3231 тримає його сам) ---
// ⚠ RTC тримає UTC! Вписувати саме UTC, НЕ київський час — пояс і DST
// накладаються лише на показ (dashboard_tx). Простіше: дочекатись GPS-fix
// і натиснути «Синхронізувати RTC з GPS» у порталі.
 //RtcTime t0 = {.hour=11, .min=26, .sec=24, .date=9, .month=6, .year=26, .dow=2};   // UTC!
 //rtc_set(&t0);

    can_link_start();                      // TWAI: VESC STATUS RX + DISPLAY команди RX
    vesc_id_start();   // саме дочекається vesc_online і опитає FW-версію
    dashboard_tx_start();                  // періодична телеметрія -> DISPLAY
    cli_console_start();                   // Інтерактивна налагоджувальна консоль (Core 0)
    ble_server_start();                    // BLE GATT Server для Android (Core 0)

    // Підтверджуємо валідність OTA-прошивки ЛИШЕ після успішного старту всіх підсистем і 5 с стабільної роботи
    // (якщо нова прошивка впаде на старті — bootloader автоматично зробить rollback на попередній слот!)
    vTaskDelay(pdMS_TO_TICKS(5000));
    ota_mgr_boot_check();

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
