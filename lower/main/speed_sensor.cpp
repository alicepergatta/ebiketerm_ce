#include "speed_sensor.h"
#include "pas_sensor.h"
#include "ebike_data.h"
#include "config.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "SpeedSensor";

// Мінімальний інтервал між імпульсами (мкс)
// При 150 км/год і колесі 735мм: ~55мс між імпульсами
// Ставимо 25мс як мінімум (відповідає ~330 км/год - недосяжно)
static const uint64_t MIN_PULSE_INTERVAL_US = 25000;  // 25ms

// Час без імпульсів після якого швидкість може тільки падати
static const uint64_t DECEL_ONLY_AFTER_US = 500000;  // 500ms

// Volatile змінні для ISR + spinlock проти torn 64-bit читань на 32-біт Xtensa
static portMUX_TYPE      s_spd_mux         = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_pulse_count     = 0;
static volatile uint64_t s_last_pulse_time = 0;
static volatile uint64_t s_last_interval   = 0;
static volatile uint32_t s_noise_count     = 0;

// ISR - викликається на кожному RISING edge
static void IRAM_ATTR gpio_isr_handler(void* arg) {
    uint64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_spd_mux);
    uint64_t interval = now - s_last_pulse_time;
    // Фільтр: якщо інтервал >= мінімального - це реальний імпульс
    if (interval >= MIN_PULSE_INTERVAL_US) {
        s_pulse_count = s_pulse_count + 1;
        s_last_interval = interval;
        s_last_pulse_time = now;
    } else {
        s_noise_count = s_noise_count + 1;
    }
    portEXIT_CRITICAL_ISR(&s_spd_mux);
}

void SpeedSensor::init() {
    ESP_LOGI(TAG, "Initializing GPIO interrupt on GPIO%d", PIN_SPEED_SENSOR);
    
    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_POSEDGE;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pin_bit_mask = (1ULL << PIN_SPEED_SENSOR);
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    
    gpio_install_isr_service(0);
    gpio_isr_handler_add((gpio_num_t)PIN_SPEED_SENSOR, gpio_isr_handler, NULL);
    
    s_last_pulse_time = esp_timer_get_time();
    
    ESP_LOGI(TAG, "GPIO interrupt initialized. Min interval: %llu us", 
             (unsigned long long)MIN_PULSE_INTERVAL_US);
}

void IRAM_ATTR SpeedSensor::onPulse() {
    // Не використовується - ISR окремо
}

void SpeedSensor::update() {
    uint64_t now = esp_timer_get_time();
    
    // Атомарне копіювання ISR-змінних
    uint32_t pulses, noise;
    uint64_t last_interval, last_pulse;
    portENTER_CRITICAL(&s_spd_mux);
    pulses        = s_pulse_count;
    last_interval = s_last_interval;
    last_pulse    = s_last_pulse_time;
    noise         = s_noise_count;
    portEXIT_CRITICAL(&s_spd_mux);

    m_pulse_count = pulses; // раніше ніколи не оновлювалось -> getPulseCount() завжди повертав 0!

    static uint64_t last_log_time = 0;
    static float filtered_speed = 0.0f;
    static uint64_t prev_interval = 0;
    
    // Час з останнього імпульсу
    uint64_t time_since_last = (now >= last_pulse) ? (now - last_pulse) : 0;
    
    // Розрахунок швидкості тільки якщо є новий імпульс
    if (last_interval > 0 && pulses > m_last_speed_pulses) {
        const EbikeSettings& settings = EbikeData::instance().getSettings();
        float wheel_circumference_m = (settings.wheel_diam_mm * 3.14159f) / 1000.0f;
        float dist_per_pulse_m = wheel_circumference_m / (float)SPEED_PULSES_PER_REV;  // на 1 імпульс

        float speed_ms = dist_per_pulse_m / (last_interval / 1000000.0f);
        float new_speed = speed_ms * 3.6f;
        
        if (new_speed <= SPEED_MAX_KMH) {
            // *** ФІКС: якщо давно не було імпульсів - швидкість може тільки ПАДАТИ ***
            if (time_since_last > DECEL_ONLY_AFTER_US && new_speed > filtered_speed) {
                // Підозрілий імпульс після паузи - ігноруємо "прискорення"
                ESP_LOGD(TAG, "Ignoring acceleration after pause: %.1f -> %.1f", 
                         filtered_speed, new_speed);
                new_speed = filtered_speed;
            }
            
            // *** ФІКС: якщо інтервал раптово зменшився вдвічі - підозріло ***
            if (prev_interval > 0 && last_interval < prev_interval / 2 && filtered_speed > 5.0f) {
                // Інтервал занадто різко зменшився - ймовірно шум
                ESP_LOGD(TAG, "Suspicious interval drop: %llu -> %llu us", 
                         (unsigned long long)prev_interval, (unsigned long long)last_interval);
                new_speed = filtered_speed;  // Тримаємо попередню швидкість
            }
            
            // Rate limiter
            float max_change = 15.0f;
            if (filtered_speed > 0.1f) {
                float diff = new_speed - filtered_speed;
                if (diff > max_change) new_speed = filtered_speed + max_change;
                else if (diff < -max_change) new_speed = filtered_speed - max_change;
            }
            
            // Low-pass filter
            filtered_speed = 0.25f * new_speed + 0.75f * filtered_speed;
            m_speed_kmh = filtered_speed;
            m_last_pulse_time = last_pulse;
            
            prev_interval = last_interval;
        }
        
        m_pulse_interval_us = last_interval;
        m_last_speed_pulses = pulses;
    }
    
    // Таймаут
    if (last_pulse > 0 && time_since_last > SPEED_TIMEOUT_US) {
        m_speed_kmh = 0.0f;
        m_pulse_interval_us = 0;
        filtered_speed = 0.0f;
        prev_interval = 0;
    }
    
    // Логування раз в секунду
    if (now - last_log_time > 1000000) {
        uint32_t valid_per_sec = (pulses >= m_last_logged_pulses) ? (pulses - m_last_logged_pulses) : 0;
        uint32_t noise_per_sec = (noise >= m_last_logged_noise) ? (noise - m_last_logged_noise) : 0;
        int gpio_level = gpio_get_level((gpio_num_t)PIN_SPEED_SENSOR);
        
        // Розрахунок RPM колеса з інтервалу
        float wheel_rpm = 0.0f;
        if (m_pulse_interval_us > 0) {
            // RPM = 60 секунд / (інтервал в секундах * імпульсів на оберт)
            wheel_rpm = 60000000.0f / (m_pulse_interval_us * SPEED_PULSES_PER_REV);
        }
        
        ESP_LOGI(TAG, "GPIO%d=%d | pulses:%lu (+%lu/s) noise:(+%lu/s) | int:%llu us | %.1f RPM | %.1f km/h",
                 PIN_SPEED_SENSOR, gpio_level,
                 (unsigned long)pulses, 
                 (unsigned long)valid_per_sec,
                 (unsigned long)noise_per_sec,
                 (unsigned long long)m_pulse_interval_us,
                 wheel_rpm,
                 m_speed_kmh);
        
        last_log_time = now;
        m_last_logged_pulses = pulses;
        m_last_logged_noise = noise;
    }
    
    // Оновлення відстані (захист від underflow після resetPulses/resetDistance!)
    if (pulses > m_last_distance_pulses) {
        uint32_t new_pulses = pulses - m_last_distance_pulses;
        const EbikeSettings& settings = EbikeData::instance().getSettings();
        float wheel_circumference_m = (settings.wheel_diam_mm * 3.14159f) / 1000.0f;
        m_distance_m += new_pulses * (wheel_circumference_m / (float)SPEED_PULSES_PER_REV);
        m_last_distance_pulses = pulses;
    }

    // Віддаємо швидкість у спільні дані. Селектор у EbikeData сам вирішить, показувати
    // її чи ні (за speedometer_mode). При таймауті m_speed_kmh=0 — теж пушимо.
    EbikeData::instance().setSpeedFromSensor(m_speed_kmh);
}

float SpeedSensor::getSpeedKmh() const {
    return m_speed_kmh;
}

float SpeedSensor::getDistanceMeters() const {
    return m_distance_m;
}

void SpeedSensor::resetDistance() {
    portENTER_CRITICAL(&s_spd_mux);
    s_pulse_count = 0;
    s_noise_count = 0;
    portEXIT_CRITICAL(&s_spd_mux);
    m_distance_m = 0.0f;
    m_pulse_count = 0;
    m_last_speed_pulses = 0;
    m_last_distance_pulses = 0;
    m_last_logged_pulses = 0;
    m_last_logged_noise = 0;
    ESP_LOGI(TAG, "Distance reset");
}

void SpeedSensor::resetPulses() {
    portENTER_CRITICAL(&s_spd_mux);
    s_pulse_count = 0;
    s_noise_count = 0;
    portEXIT_CRITICAL(&s_spd_mux);
    m_pulse_count = 0;
    m_last_speed_pulses = 0;
    m_last_distance_pulses = 0;
    m_last_logged_pulses = 0;
    m_last_logged_noise = 0;
    ESP_LOGI(TAG, "Wheel pulses reset");
}

// ─────────────────────────────────────────────────────────────────────────────
// speed_task — смикає update() ~40 Гц. CORE 0: це не реалтайм (драйв і CAN-стек
// живуть на core 1 і чіпати їх не можна), а update() бере мютекс EbikeData.
//
// Крутиться БЕЗУМОВНО, а не «за подією імпульсу»: гілка таймауту всередині
// update() гасить швидкість у 0 через SPEED_TIMEOUT_US, і якщо задача засинала б
// без імпульсів, після зупинки колеса значення залипло б на останньому.
// ─────────────────────────────────────────────────────────────────────────────
static void speed_task(void *arg) {
    const TickType_t period = pdMS_TO_TICKS(25);   // 40 Гц — у межах рекомендованих 20..50 мс
    while (true) {
        SpeedSensor::instance().update();
        PasSensor::instance().update();
        vTaskDelay(period);
    }
}

void speed_sensor_start(void) {
    xTaskCreatePinnedToCore(speed_task, "speed", 4096, NULL, 5, NULL, 0);
}
