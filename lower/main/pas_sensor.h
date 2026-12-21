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

enum PasDir : int8_t {
    PAS_DIR_REV  = -1,
    PAS_DIR_IDLE = 0,
    PAS_DIR_FWD  = 1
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
    float    duty_high_pct;
    float    cadence_rpm;
    uint8_t  gpio_level;
    uint8_t  magnets;
    int8_t   dir;          // -1=REV, 0=IDLE, 1=FWD
    uint8_t  fwd_streak;
    bool     active;
    bool     dir_en;
    bool     dir_invert;
    float    fwd_thr_pct;
    float    rev_thr_pct;
    uint8_t  confirm_pulses;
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
    bool isForwardActive() const { return m_active && m_dir != PAS_DIR_REV; }
    PasDir getDirection() const { return m_dir; }
    const char *getDirectionStr() const {
        return (m_dir == PAS_DIR_FWD) ? "FWD" : (m_dir == PAS_DIR_REV ? "REV" : "IDLE");
    }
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
    PasDir m_dir = PAS_DIR_IDLE;
    uint8_t m_fwd_streak = 0;
    uint32_t m_last_processed_pulse = 0;
    float m_last_duty_high_pct = 0.0f;
    float m_cadence_rpm = 0.0f;
    uint32_t m_pulse_count = 0;
};

#endif // PAS_SENSOR_H
