#ifndef SPEED_SENSOR_H
#define SPEED_SENSOR_H

#include <stdint.h>
#include "config.h"

// Використовуємо константи з config.h:
// PIN_SPEED_SENSOR, SPEED_PULSES_PER_REV, SPEED_TIMEOUT_US, SPEED_MAX_KMH

class SpeedSensor {
public:
    static SpeedSensor& instance() {
        static SpeedSensor inst;
        return inst;
    }
    
    void init();
    
    // Отримати поточну швидкість (км/год)
    float getSpeedKmh() const;
    
    // Отримати пройдену відстань (метри)
    float getDistanceMeters() const;
    
    // Скинути лічильник відстані
    void resetDistance();

    // Отримати кількість імпульсів та скинути
    uint32_t getPulseCount() const { return m_pulse_count; }
    void resetPulses();
    
    // Викликається з ISR (не використовується з PCNT)
    void onPulse();
    
    // Оновити швидкість. Викликати БЕЗУМОВНО кожні ~20-50 мс: усередині живе не
    // лише розрахунок за імпульсами, а й гілка таймауту (SPEED_TIMEOUT_US), яка
    // гасить швидкість у 0 після зупинки. Без періодичних викликів значення
    // залипло б на останньому. Це робить задача speed_task (див. speed_sensor_start).
    void update();
    
private:
    SpeedSensor() = default;
    
    uint32_t m_pulse_count = 0;        // Накопичений лічильник (для overflow PCNT)
    uint64_t m_last_pulse_time = 0;    // Час останнього імпульсу (для таймауту)
    uint64_t m_pulse_interval_us = 0;  // Середній інтервал (для логування)
    
    float m_speed_kmh = 0.0f;
    float m_distance_m = 0.0f;
    uint32_t m_last_speed_pulses = 0;
    uint32_t m_last_distance_pulses = 0;
    uint32_t m_last_logged_pulses = 0;
    uint32_t m_last_logged_noise = 0;
};

// Піднімає задачу speed_task (CORE 0, ~40 Гц), яка смикає update().
// Викликати ПІСЛЯ SpeedSensor::instance().init().
void speed_sensor_start(void);

#endif // SPEED_SENSOR_H
