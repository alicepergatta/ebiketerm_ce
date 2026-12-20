#ifndef PAS_SENSOR_H
#define PAS_SENSOR_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "config.h"

struct PasEdge {
    uint64_t ts_us;   // час фронту (esp_timer_get_time)
    uint32_t dt_us;   // тривалість ПОПЕРЕДНЬОГО стану перед цим фронтом
    uint8_t  level;   // новий логічний рівень GPIO після фронту (0 або 1)
};

struct PasDiag {
    uint32_t edge_seq;
    uint32_t pulses;
    uint32_t noise;
    uint32_t glitches;
    uint32_t last_low_us;
    uint32_t last_high_us;
    uint32_t last_period_us;
    float    duty_low_pct;
    float    cadence_rpm;
    uint8_t  gpio_level;
    uint8_t  magnets;
    bool     active;
};

class PasSensor {
public:
    static constexpr size_t EDGE_BUF_CAP = 512;

    static PasSensor& instance() {
        static PasSensor inst;
        return inst;
    }

    void init();
    void update();

    bool isActive() const { return m_active; }
    float getCadenceRpm() const { return m_cadence_rpm; }
    uint32_t getPulseCount() const { return m_pulse_count; }
    void resetPulses();

    // Діагностика та захоплення фронтів для зняття характеристики PAS
    PasDiag getDiag() const;
    size_t readEdgesSince(uint32_t since_seq, PasEdge *out, size_t max_out, uint32_t *out_next_seq) const;
    size_t getRecentEdges(PasEdge *out, size_t max_out, uint32_t *out_total_seq) const;
    void clearCapture();

private:
    PasSensor() = default;

    bool m_active = false;
    float m_cadence_rpm = 0.0f;
    uint32_t m_pulse_count = 0;
};

#endif // PAS_SENSOR_H
