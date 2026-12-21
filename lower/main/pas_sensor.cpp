#include "pas_sensor.h"
#include "ebike_data.h"
#include "config.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "PAS";
static portMUX_TYPE s_pas_mux = portMUX_INITIALIZER_UNLOCKED;

// Мінімальний інтервал між імпульсами каденсу (мкс)
// При 150 RPM і 12 магнітах: ~33 мс між імпульсами.
// Фільтр брязкоту каденсу: 8 мс (відповідає >600 RPM)
static const uint64_t MIN_PAS_INTERVAL_US = 8000;
// М'який глітч-фільтр для діагностичного захоплення фронтів (200 мкс),
// щоб не губити вузькі імпульси 1..3 мс, але бачити дрібний брязкіт оптопари KL817
static const uint64_t MIN_EDGE_GLITCH_US  = 200;

#ifndef PAS_PULSES_PER_REV
#define PAS_PULSES_PER_REV 12
#endif

#ifndef PAS_TIMEOUT_US
#define PAS_TIMEOUT_US 1500000ULL
#endif

static volatile uint32_t s_pas_pulses = 0;
static volatile uint64_t s_pas_last_time = 0;
static volatile uint64_t s_pas_last_interval = 0;
static volatile uint32_t s_pas_noise = 0;

// Кільцевий буфер фронтів у RAM для осцилографа/характеристики PAS
static PasEdge           s_edges[PasSensor::EDGE_BUF_CAP];
static volatile uint32_t s_edge_seq = 0;
static volatile uint64_t s_last_edge_ts = 0;
static volatile uint8_t  s_last_edge_lvl = 1;
static volatile uint32_t s_pas_glitches = 0;
static volatile uint32_t s_last_low_us = 0;
static volatile uint32_t s_last_high_us = 0;

static void IRAM_ATTR pas_gpio_isr_handler(void* arg) {
    uint64_t now = esp_timer_get_time();
    uint8_t lvl = (uint8_t)gpio_get_level((gpio_num_t)PIN_PAS);

    portENTER_CRITICAL_ISR(&s_pas_mux);
    // 1) Діагностичне захоплення обох фронтів (RISING + FALLING)
    if (lvl != s_last_edge_lvl) {
        uint64_t dt = (s_last_edge_ts > 0 && now >= s_last_edge_ts) ? (now - s_last_edge_ts) : 0;
        if (s_last_edge_ts == 0 || dt >= MIN_EDGE_GLITCH_US) {
            uint32_t dt32 = (dt > 0xFFFFFFFFULL) ? 0xFFFFFFFFUL : (uint32_t)dt;
            uint32_t idx = s_edge_seq % PasSensor::EDGE_BUF_CAP;
            s_edges[idx].ts_us = now;
            s_edges[idx].dt_us = dt32;
            s_edges[idx].level = lvl;
            s_edge_seq = s_edge_seq + 1;

            if (s_last_edge_ts > 0) {
                if (lvl == 1) s_last_low_us  = dt32; // щойно завершився LOW (0)
                else          s_last_high_us = dt32; // щойно завершився HIGH (1)
            }
            s_last_edge_ts = now;
            s_last_edge_lvl = lvl;
        } else {
            s_pas_glitches = s_pas_glitches + 1;
        }
    }

    // 2) Штатний підрахунок каденсу по спадному фронту (сумісно з попередньою логікою)
    if (lvl == 0) {
        uint64_t interval = now - s_pas_last_time;
        if (interval >= MIN_PAS_INTERVAL_US) {
            s_pas_pulses = s_pas_pulses + 1;
            s_pas_last_interval = interval;
            s_pas_last_time = now;
        } else {
            s_pas_noise = s_pas_noise + 1;
        }
    }
    portEXIT_CRITICAL_ISR(&s_pas_mux);
}

void PasSensor::init() {
    ESP_LOGI(TAG, "Initializing PAS GPIO interrupt (ANYEDGE) on GPIO%d", PIN_PAS);
    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_ANYEDGE;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pin_bit_mask = (1ULL << PIN_PAS);
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(err));
    }
    s_last_edge_lvl = (uint8_t)gpio_get_level((gpio_num_t)PIN_PAS);
    s_last_edge_ts  = esp_timer_get_time();
    s_pas_last_time = s_last_edge_ts;
    gpio_isr_handler_add((gpio_num_t)PIN_PAS, pas_gpio_isr_handler, NULL);
    ESP_LOGI(TAG, "PAS GPIO interrupt initialized on GPIO%d (ANYEDGE, pull-up ON, init_lvl=%u)",
             PIN_PAS, (unsigned)s_last_edge_lvl);
}

void PasSensor::update() {
    uint64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_pas_mux);
    uint32_t pulses = s_pas_pulses;
    uint64_t last_interval = s_pas_last_interval;
    uint64_t last_pulse = s_pas_last_time;
    uint32_t noise = s_pas_noise;
    uint32_t low_us = s_last_low_us;
    uint32_t high_us = s_last_high_us;
    taskEXIT_CRITICAL(&s_pas_mux);

    static uint64_t last_log_time = 0;
    static uint32_t last_logged_pulses = 0;
    static uint32_t last_logged_noise = 0;

    EbikeSettings st = EbikeData::instance().getSettings();
    uint64_t time_since_last = now - last_pulse;

    if (last_pulse > 0 && time_since_last < PAS_TIMEOUT_US && last_interval > 0) {
        m_active = true;
        uint8_t magnets = st.pas_magnets;
        if (magnets < 4 || magnets > 36) magnets = 12;
        // Каденс = 60,000,000 / (interval_us * magnets)
        float raw_rpm = 60000000.0f / (last_interval * (float)magnets);
        if (raw_rpm > 160.0f) raw_rpm = 160.0f;
        m_cadence_rpm = 0.35f * raw_rpm + 0.65f * m_cadence_rpm;

        // Детектор напряму 3-провідного Hall-effect PAS (за асиметрією Duty_H%)
        uint64_t per = (uint64_t)low_us + (uint64_t)high_us;
        if (per > 0 && low_us < PAS_TIMEOUT_US && high_us < PAS_TIMEOUT_US) {
            m_last_duty_high_pct = 100.0f * (float)high_us / (float)per;
        }
        if (pulses != m_last_processed_pulse) {
            m_last_processed_pulse = pulses;
            if (!st.pas_dir_en) {
                m_dir = PAS_DIR_FWD;
                m_fwd_streak = st.pas_dir_confirm;
            } else if (per > 0 && low_us < PAS_TIMEOUT_US && high_us < PAS_TIMEOUT_US) {
                float fwd_thr = st.pas_duty_fwd_x2 * 0.5f;
                float rev_thr = st.pas_duty_rev_x2 * 0.5f;
                bool is_fwd = false;
                bool is_rev = false;
                if (!st.pas_dir_invert) {
                    is_fwd = (m_last_duty_high_pct >= fwd_thr);
                    is_rev = (m_last_duty_high_pct <= rev_thr);
                } else {
                    float inv_fwd = 100.0f - fwd_thr;
                    float inv_rev = 100.0f - rev_thr;
                    is_fwd = (m_last_duty_high_pct <= inv_fwd);
                    is_rev = (m_last_duty_high_pct >= inv_rev);
                }
                if (is_fwd) {
                    if (m_fwd_streak < st.pas_dir_confirm) m_fwd_streak++;
                    if (m_fwd_streak >= st.pas_dir_confirm) m_dir = PAS_DIR_FWD;
                } else if (is_rev) {
                    m_fwd_streak = 0;
                    m_dir = PAS_DIR_REV;
                }
            }
        }
    } else {
        m_active = false;
        m_dir = PAS_DIR_IDLE;
        m_fwd_streak = 0;
        m_cadence_rpm = 0.0f;
    }
    m_pulse_count = pulses;

    // Оновлюємо стан PAS в загальній телеметрії EbikeData
    EbikeData::instance().setPasState(isForwardActive(), (m_dir == PAS_DIR_REV) ? 0.0f : m_cadence_rpm);

    // Логування раз на 1 секунду (коли увімкнено stream або INFO)
    if (now - last_log_time >= 1000000) {
        uint32_t valid_per_sec = pulses - last_logged_pulses;
        uint32_t noise_per_sec = noise - last_logged_noise;
        int gpio_level = gpio_get_level((gpio_num_t)PIN_PAS);
        uint8_t magnets = st.pas_magnets;

        ESP_LOGI(TAG, "GPIO%d=%d | pulses:%lu (+%lu/s) noise:(+%lu/s) | int:%llu us | %.1f RPM (%u mag) | dir=%s (dutyH=%.1f%%)",
                 PIN_PAS, gpio_level,
                 (unsigned long)pulses,
                 (unsigned long)valid_per_sec,
                 (unsigned long)noise_per_sec,
                 (unsigned long long)last_interval,
                 m_cadence_rpm,
                 (unsigned)magnets,
                 getDirectionStr(),
                 m_last_duty_high_pct);

        last_log_time = now;
        last_logged_pulses = pulses;
        last_logged_noise = noise;
    }
}

void PasSensor::resetPulses() {
    taskENTER_CRITICAL(&s_pas_mux);
    s_pas_pulses = 0;
    s_pas_last_interval = 0;
    taskEXIT_CRITICAL(&s_pas_mux);
    m_pulse_count = 0;
    ESP_LOGI(TAG, "PAS pulses reset to 0");
}

PasDiag PasSensor::getDiag() const {
    PasDiag d = {};
    taskENTER_CRITICAL(&s_pas_mux);
    d.edge_seq     = s_edge_seq;
    d.pulses       = s_pas_pulses;
    d.noise        = s_pas_noise;
    d.glitches     = s_pas_glitches;
    d.last_low_us  = s_last_low_us;
    d.last_high_us = s_last_high_us;
    taskEXIT_CRITICAL(&s_pas_mux);

    uint64_t per = (uint64_t)d.last_low_us + (uint64_t)d.last_high_us;
    EbikeSettings st = EbikeData::instance().getSettings();
    d.last_period_us = (per > 0xFFFFFFFFULL) ? 0xFFFFFFFFUL : (uint32_t)per;
    d.duty_low_pct   = (per > 0) ? (100.0f * (float)d.last_low_us / (float)per) : 0.0f;
    d.duty_high_pct  = (per > 0) ? (100.0f * (float)d.last_high_us / (float)per) : 0.0f;
    d.cadence_rpm    = m_cadence_rpm;
    d.gpio_level     = (uint8_t)gpio_get_level((gpio_num_t)PIN_PAS);
    d.magnets        = st.pas_magnets;
    d.dir            = (int8_t)m_dir;
    d.fwd_streak     = m_fwd_streak;
    d.active         = m_active;
    d.dir_en         = (st.pas_dir_en != 0);
    d.dir_invert     = (st.pas_dir_invert != 0);
    d.fwd_thr_pct    = st.pas_duty_fwd_x2 * 0.5f;
    d.rev_thr_pct    = st.pas_duty_rev_x2 * 0.5f;
    d.confirm_pulses = st.pas_dir_confirm;
    return d;
}

size_t PasSensor::readEdgesSince(uint32_t since_seq, PasEdge *out, size_t max_out, uint32_t *out_next_seq) const {
    if (!out || max_out == 0) return 0;
    size_t count = 0;
    taskENTER_CRITICAL(&s_pas_mux);
    uint32_t cur = s_edge_seq;
    uint32_t avail = cur - since_seq;
    if (avail > EDGE_BUF_CAP) {
        // Буфер встиг переписати старі фронти — стрибаємо до найстарішого наявного
        since_seq = cur - (uint32_t)EDGE_BUF_CAP;
        avail = EDGE_BUF_CAP;
    }
    size_t n = (avail < max_out) ? (size_t)avail : max_out;
    for (size_t i = 0; i < n; i++) {
        out[i] = s_edges[(since_seq + (uint32_t)i) % EDGE_BUF_CAP];
    }
    count = n;
    if (out_next_seq) *out_next_seq = since_seq + (uint32_t)n;
    taskEXIT_CRITICAL(&s_pas_mux);
    return count;
}

size_t PasSensor::getRecentEdges(PasEdge *out, size_t max_out, uint32_t *out_total_seq) const {
    if (!out || max_out == 0) return 0;
    size_t count = 0;
    taskENTER_CRITICAL(&s_pas_mux);
    uint32_t cur = s_edge_seq;
    uint32_t avail = (cur < EDGE_BUF_CAP) ? cur : (uint32_t)EDGE_BUF_CAP;
    size_t n = (avail < max_out) ? (size_t)avail : max_out;
    uint32_t start = cur - (uint32_t)n;
    for (size_t i = 0; i < n; i++) {
        out[i] = s_edges[(start + (uint32_t)i) % EDGE_BUF_CAP];
    }
    count = n;
    if (out_total_seq) *out_total_seq = cur;
    taskEXIT_CRITICAL(&s_pas_mux);
    return count;
}

void PasSensor::clearCapture() {
    uint64_t now = esp_timer_get_time();
    uint8_t lvl = (uint8_t)gpio_get_level((gpio_num_t)PIN_PAS);
    taskENTER_CRITICAL(&s_pas_mux);
    s_edge_seq = 0;
    s_pas_pulses = 0;
    s_pas_noise = 0;
    s_pas_glitches = 0;
    s_pas_last_interval = 0;
    s_last_low_us = 0;
    s_last_high_us = 0;
    s_last_edge_ts = now;
    s_last_edge_lvl = lvl;
    taskEXIT_CRITICAL(&s_pas_mux);
    m_pulse_count = 0;
    m_dir = PAS_DIR_IDLE;
    m_fwd_streak = 0;
    m_last_processed_pulse = 0;
    m_last_duty_high_pct = 0.0f;
    ESP_LOGI(TAG, "PAS capture buffer cleared (lvl=%u)", (unsigned)lvl);
}
