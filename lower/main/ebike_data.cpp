#include "ebike_data.h"
#include "config.h"
#include "ebt_can_msgs.h"
#include <cmath>
#include <string.h>
#include "esp_log.h"
#include "esp_crc.h"
#include "rtc_ds3231.h"   // RtcTime (для часового поясу)
#include "bme280.h"
#include "speed_sensor.h"
//#include "screensaver.h"

static const char *TAG = "EbikeData"; //для логів

// ============================================================================
// CRC32 для валідації налаштувань
// ============================================================================
static uint32_t calculateSettingsCRC(const EbikeSettings& settings) {
    // Без копії 280 Б на стеку: рахуємо CRC32 від структури з нульовими 4 байтами на місці поля crc
    const uint8_t *base = reinterpret_cast<const uint8_t*>(&settings);
    const size_t crc_off = offsetof(EbikeSettings, crc);
    const uint8_t zero4[4] = {0, 0, 0, 0};
    uint32_t c = esp_crc32_le(0, base, crc_off);
    c = esp_crc32_le(c, zero4, sizeof(settings.crc));
    const size_t tail_off = crc_off + sizeof(settings.crc);
    if (tail_off < sizeof(EbikeSettings)) {
        c = esp_crc32_le(c, base + tail_off, sizeof(EbikeSettings) - tail_off);
    }
    return c;
}

static bool validateSettingsCRC(const EbikeSettings& settings) {
    uint32_t calculated = calculateSettingsCRC(settings);
    bool valid = (calculated == settings.crc);
    
    if (!valid) {
        ESP_LOGW(TAG, "CRC mismatch! Stored: 0x%08lX, Calculated: 0x%08lX", 
                 (unsigned long)settings.crc, (unsigned long)calculated);
    }
    return valid;
}

EbikeData::EbikeData() {
    m_mutex = xSemaphoreCreateRecursiveMutex();
    // При створенні завантажуємо налаштування з флеш-пам'яті
    loadSettings();
    loadStats(); // Завантажуємо пробіг при старті
}

EbikeData& EbikeData::instance() {
    static EbikeData _instance;
    return _instance;
}

// --- NVS ЛОГІКА ---
// ⚠️ ТОЛЕРАНТНА МІГРАЦІЯ NVS (FAIL-SAFE):
// Читаємо розмір збереженого блобу через nvs_get_blob(..., NULL, &stored_size).
// Старі дані накладаються на початок нової структури (min(stored_size, sizeof)).
// При розширенні конфігу (нові поля в кінці) старі налаштування користувача НЕ затираються.
// Неприпустимо змінювати порядок полів або типи — лише дописувати нові поля в кінець!
void EbikeData::loadSettings() {
    nvs_handle_t my_handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &my_handle);
    
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS not found, using defaults");
        m_settings = EbikeSettings();
        m_live.current_mode = RIDE_MODE_DEFAULT;
        m_settings.startup_mode = RIDE_MODE_DEFAULT;
        return;
    }

    size_t stored_size = 0;
    err = nvs_get_blob(my_handle, NVS_KEY_SETTINGS, NULL, &stored_size);
    if (err != ESP_OK || stored_size == 0) {
        ESP_LOGW(TAG, "No settings blob in NVS, using defaults");
        m_settings = EbikeSettings();
        m_live.current_mode = RIDE_MODE_DEFAULT;
        nvs_close(my_handle);
        saveSettings();
        return;
    }

    uint8_t *buf = (uint8_t *)calloc(1, stored_size);
    if (!buf) {
        ESP_LOGE(TAG, "No memory for NVS settings blob");
        nvs_close(my_handle);
        return;
    }

    err = nvs_get_blob(my_handle, NVS_KEY_SETTINGS, buf, &stored_size);
    nvs_close(my_handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error reading settings blob: %d", err);
        free(buf);
        return;
    }

    // Починаємо з дефолтів нової поточної структури, щоб нові поля мали дефолтні значення
    EbikeSettings loaded;
    size_t copy_size = (stored_size < sizeof(EbikeSettings)) ? stored_size : sizeof(EbikeSettings);
    memcpy(&loaded, buf, copy_size);
    free(buf);

    bool needs_save = false;

    // Перевірка версії / розміру: міграція БЕЗ скидання налаштувань
    if (loaded.version != SETTINGS_VERSION || stored_size != sizeof(EbikeSettings)) {
        ESP_LOGW(TAG, "Settings migrated: NVS ver %d (sz %u) -> Current ver %d (sz %u). Preserving user config.",
                 loaded.version, (unsigned)stored_size, SETTINGS_VERSION, (unsigned)sizeof(EbikeSettings));
        if (loaded.lower_calib_done == 0) {
            loaded.lower_thr_min = 0;
            loaded.lower_thr_max = 0;
            loaded.lower_brk_min = 0;
            loaded.lower_brk_max = 0;
        }
        loaded.version = SETTINGS_VERSION;
        needs_save = true;
    } else {
        // Якщо версія та розмір збігаються, перевіряємо CRC
        if (!validateSettingsCRC(loaded)) {
            ESP_LOGW(TAG, "Settings CRC mismatch (possible old format or CRC algo change), keeping data and recalculating CRC");
            needs_save = true;
        } else {
            ESP_LOGI(TAG, "Settings CRC validation OK (0x%08lX)", (unsigned long)loaded.crc);
        }
    }

    // Санітизація та валідація меж (включно з перевіркою NaN/Inf та всіх 6 режимів):
    if (loaded.battery_cells < 6 || loaded.battery_cells > 32) {
        ESP_LOGW(TAG, "Invalid battery_cells (%d), resetting to %d", loaded.battery_cells, DEFAULT_BATTERY_CELLS);
        loaded.battery_cells = DEFAULT_BATTERY_CELLS;
        needs_save = true;
    }
    if (!isfinite(loaded.battery_min_v) || loaded.battery_min_v < 2.0f || loaded.battery_min_v > 4.0f) {
        loaded.battery_min_v = DEFAULT_CELL_MIN_V;
        needs_save = true;
    }
    if (!isfinite(loaded.battery_max_v) || loaded.battery_max_v < 3.5f || loaded.battery_max_v > 4.5f) {
        loaded.battery_max_v = DEFAULT_CELL_MAX_V;
        needs_save = true;
    }
    if (loaded.wheel_diam_mm < 200 || loaded.wheel_diam_mm > 1000) {
        ESP_LOGW(TAG, "Invalid wheel_diam_mm (%u), resetting to %u", (unsigned)loaded.wheel_diam_mm, (unsigned)DEFAULT_WHEEL_DIAM_MM);
        loaded.wheel_diam_mm = DEFAULT_WHEEL_DIAM_MM;
        needs_save = true;
    }
    if (!isfinite(loaded.gear_ratio) || loaded.gear_ratio < 0.05f || loaded.gear_ratio > 50.0f) {
        loaded.gear_ratio = DEFAULT_GEAR_RATIO;
        needs_save = true;
    }
    if (loaded.motor_poles < 2 || loaded.motor_poles > 200) {
        ESP_LOGW(TAG, "Invalid motor_poles (%d), resetting to %d", loaded.motor_poles, DEFAULT_MOTOR_POLES);
        loaded.motor_poles = DEFAULT_MOTOR_POLES;
        needs_save = true;
    }
    if (loaded.startup_mode >= RIDE_MODE_COUNT) {
        loaded.startup_mode = RIDE_MODE_DEFAULT;
        needs_save = true;
    }
    if (loaded.speedometer_mode < 1 || loaded.speedometer_mode > 3) {
        loaded.speedometer_mode = 1;
        needs_save = true;
    }
    if (!isfinite(loaded.manual_max_current) || loaded.manual_max_current < 0.0f || loaded.manual_max_current > 300.0f) {
        loaded.manual_max_current = 0.0f; needs_save = true;
    }
    if (!isfinite(loaded.manual_max_erpm) || loaded.manual_max_erpm < 0.0f) {
        loaded.manual_max_erpm = 0.0f; needs_save = true;
    }
    if (!isfinite(loaded.fw_current_max) || loaded.fw_current_max < 0.0f || loaded.fw_current_max > 100.0f) {
        loaded.fw_current_max = 0.0f; needs_save = true;
    }
    if (!isfinite(loaded.fw_duty_start) || loaded.fw_duty_start < 0.5f || loaded.fw_duty_start > 1.0f) {
        loaded.fw_duty_start = 0.85f; needs_save = true;
    }
    if (!isfinite(loaded.tune_taper_kmh) || loaded.tune_taper_kmh < 0.5f || loaded.tune_taper_kmh > 30.0f) {
        loaded.tune_taper_kmh = 2.5f; needs_save = true;
    }
    if (!isfinite(loaded.tune_rec_speed) || loaded.tune_rec_speed < 0.005f || loaded.tune_rec_speed > 1.0f) {
        loaded.tune_rec_speed = 0.08f; needs_save = true;
    }
    if (!isfinite(loaded.tune_taper_duty) || loaded.tune_taper_duty < 0.01f || loaded.tune_taper_duty > 0.5f) {
        loaded.tune_taper_duty = 0.05f; needs_save = true;
    }
    if (!isfinite(loaded.tune_rec_duty) || loaded.tune_rec_duty < 0.005f || loaded.tune_rec_duty > 1.0f) {
        loaded.tune_rec_duty = 0.05f; needs_save = true;
    }
    if (!isfinite(loaded.tune_erpm_frac) || loaded.tune_erpm_frac < 0.01f || loaded.tune_erpm_frac > 0.5f) {
        loaded.tune_erpm_frac = 0.10f; needs_save = true;
    }
    if (!isfinite(loaded.tune_ramp) || loaded.tune_ramp < 0.002f || loaded.tune_ramp > 1.0f) {
        loaded.tune_ramp = 0.02f; needs_save = true;
    }

    bool modes_bad = false;
    for (int i = 0; i < RIDE_MODE_COUNT; i++) {
        const RideModeConfig &mc = loaded.modes[i];
        if (!isfinite(mc.current_scale) || mc.current_scale < 0.0f || mc.current_scale > 1.0f ||
            !isfinite(mc.max_duty)      || mc.max_duty < 0.0f      || mc.max_duty > 1.0f ||
            !isfinite(mc.erpm_limit)    || mc.erpm_limit < 0.0f    ||
            !isfinite(mc.max_speed)     || mc.max_speed < 0.0f     || mc.max_speed > 150.0f ||
            !isfinite(mc.fw_current)    || mc.fw_current < 0.0f    || mc.fw_current > 100.0f ||
            !isfinite(mc.fw_duty_start) || mc.fw_duty_start < 0.0f || mc.fw_duty_start > 1.0f) {
            modes_bad = true;
            break;
        }
    }
    if (modes_bad) {
        ESP_LOGW(TAG, "Invalid modes detected, resetting to defaults");
        RideModeConfig defaults[RIDE_MODE_COUNT] = {
            DEFAULT_MODE_N,
            DEFAULT_MODE_1,
            DEFAULT_MODE_2,
            DEFAULT_MODE_3,
            DEFAULT_MODE_4,
            DEFAULT_MODE_5
        };
        memcpy(loaded.modes, defaults, sizeof(defaults));
        loaded.fw_current_max = 0.0f;
        loaded.fw_duty_start = 0.85f;
        needs_save = true;
    }

    if (!isfinite(loaded.reverse_speed_limit) || loaded.reverse_speed_limit < 1.0f || loaded.reverse_speed_limit > 15.0f) {
        loaded.reverse_speed_limit = 6.0f;
        needs_save = true;
    }
    if (!isfinite(loaded.reverse_current_scale) || loaded.reverse_current_scale < 0.05f || loaded.reverse_current_scale > 0.6f) {
        loaded.reverse_current_scale = 0.25f;
        needs_save = true;
    }
    if (loaded.reverse_enabled > 1) {
        loaded.reverse_enabled = 0;
        needs_save = true;
    }
    if (loaded.env_source > EBT_ENV_SRC_MEAN) {
        loaded.env_source = EBT_ENV_SRC_AUTO;
        needs_save = true;
    }
    if (loaded.pas_dir_en > 1) { loaded.pas_dir_en = 1; needs_save = true; }
    if (loaded.pas_dir_invert > 1) { loaded.pas_dir_invert = 0; needs_save = true; }
    if (loaded.pas_duty_fwd_x2 < 60 || loaded.pas_duty_fwd_x2 > 180) { loaded.pas_duty_fwd_x2 = 105; needs_save = true; }
    if (loaded.pas_duty_rev_x2 < 20 || loaded.pas_duty_rev_x2 > 140) { loaded.pas_duty_rev_x2 = 95; needs_save = true; }
    if (loaded.pas_duty_rev_x2 >= loaded.pas_duty_fwd_x2) {
        loaded.pas_duty_fwd_x2 = 105;
        loaded.pas_duty_rev_x2 = 95;
        needs_save = true;
    }
    if (loaded.pas_dir_confirm < 1 || loaded.pas_dir_confirm > 5) { loaded.pas_dir_confirm = 2; needs_save = true; }

    m_settings = loaded;
    m_live.current_mode = m_settings.startup_mode;
    m_limits_update_needed = true;

    if (needs_save) {
        saveSettings();
    }
}


void EbikeData::saveSettings() {
    // Атомарний знімок у купі (0 байт на стеку!) — безпечно викликати з будь-якої задачі
    EbikeSettings *snap = (EbikeSettings *)calloc(1, sizeof(EbikeSettings));
    if (!snap) {
        ESP_LOGE(TAG, "saveSettings: OOM");
        return;
    }
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        *snap = m_settings;
        snap->crc = calculateSettingsCRC(*snap);
        m_settings.crc = snap->crc;
        xSemaphoreGiveRecursive(m_mutex);
    } else {
        free(snap);
        ESP_LOGW(TAG, "saveSettings: mutex timeout, aborting save");
        return;
    }
    nvs_handle_t my_handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &my_handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(my_handle, NVS_KEY_SETTINGS, snap, sizeof(EbikeSettings));
        if (err == ESP_OK) {
            err = nvs_commit(my_handle);
            ESP_LOGI(TAG, "Settings saved to NVS (CRC: 0x%08lX)", (unsigned long)snap->crc);
        }
        nvs_close(my_handle);
    } else {
        ESP_LOGE(TAG, "Error opening NVS handle for saving");
    }
    free(snap);
}

// --- NVS: STATS (Одометр та споживання) ---
void EbikeData::loadStats() {
    m_stats = EbikeStats();   // дефолти; нові поля лишаться нулями

    nvs_handle_t my_handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &my_handle) != ESP_OK) {
        ESP_LOGW(TAG, "No Stats found, starting from 0");
        return;
    }

    // Читаємо ТОЛЕРАНТНО до розміру: якщо структура виросла (додали поле), старий
    // коротший blob усе одно лягає на початок — ODO не губиться. Якщо навпаки
    // зменшилась — беремо стільки, скільки влазить.
    size_t stored = 0;
    esp_err_t err = nvs_get_blob(my_handle, NVS_KEY_STATS, NULL, &stored);
    if (err == ESP_OK && stored > 0) {
        uint8_t *buf = (uint8_t *)calloc(1, stored);
        if (buf) {
            size_t rd = stored;
            err = nvs_get_blob(my_handle, NVS_KEY_STATS, buf, &rd);
            if (err == ESP_OK) {
                size_t n = (rd < sizeof(EbikeStats)) ? rd : sizeof(EbikeStats);
                memcpy(&m_stats, buf, n);
                if (rd != sizeof(EbikeStats))
                    ESP_LOGW(TAG, "Stats size changed (%u -> %u), old part kept",
                             (unsigned)rd, (unsigned)sizeof(EbikeStats));
            }
            free(buf);
        } else {
            err = ESP_ERR_NO_MEM;
        }
    }
    nvs_close(my_handle);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Stats Loaded: ODO=%.1f km, Trip=%.1f km, Trip Wh=%.1f, Total Wh=%.1f, RideTime=%.0f s",
                 m_stats.total_odo_km, m_stats.trip_km, m_stats.trip_wh, m_stats.total_wh, m_stats.trip_sec);
    } else {
        ESP_LOGW(TAG, "Stats read failed, using defaults");
        m_stats = EbikeStats();
    }
}

void EbikeData::saveStats() {
    EbikeStats snap;
    memset(&snap, 0, sizeof(snap));
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        snap = m_stats;
        xSemaphoreGiveRecursive(m_mutex);
    } else {
        return;
    }
    nvs_handle_t my_handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &my_handle) == ESP_OK) {
        nvs_set_blob(my_handle, NVS_KEY_STATS, &snap, sizeof(EbikeStats));
        nvs_commit(my_handle);
        nvs_close(my_handle);
    }
}


void EbikeData::updateFromVesc(float voltage, float current, float erpm, int32_t tacho, float watt_hours, float temp_fet, float temp_motor, float duty) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {

        m_last_packet_time = esp_timer_get_time();
        m_live.is_online = true;

        // === БАЗОВІ ДАНІ ===
        m_live.voltage = voltage;
        m_live.current = current;                    // зі знаком: < 0 при рекуперації
        m_live.power = m_live.voltage * current;     // < 0 Вт при рекуперації
        m_live.temp_mosfet = temp_fet;
        m_live.temp_motor = temp_motor;
        m_live.erpm = fabsf(erpm);
        m_live.duty = duty;

        // === БАТАРЕЯ % ===
        float total_min = m_settings.battery_cells * m_settings.battery_min_v;
        float total_max = m_settings.battery_cells * m_settings.battery_max_v;
        if (total_max > total_min) {
            float pct = (m_live.voltage - total_min) / (total_max - total_min) * 100.0f;
            m_live.battery_percent = (uint8_t)fminf(100.0f, fmaxf(0.0f, pct));
        } else {
            m_live.battery_percent = 0;
        }

        // === ШВИДКІСТЬ ===
        float abs_erpm = fabsf(erpm); 
        float pole_pairs = m_settings.motor_poles / 2.0f;
        if (pole_pairs < 1.0f) pole_pairs = 1.0f;
        
        m_live.rpm = abs_erpm / pole_pairs;                  // механічні оберти МОТОРА
        float gr = m_settings.gear_ratio;                    // редукція мотор -> колесо
        if (gr < 0.01f) gr = 1.0f;
        float wheel_rpm = m_live.rpm / gr;                   // оберти КОЛЕСА
        float wheel_circ_m = (m_settings.wheel_diam_mm * 3.14159f) / 1000.0f;
        m_vesc_speed_kmh = (wheel_rpm * wheel_circ_m * 60.0f) / 1000.0f;
        updateDisplaySpeed();                                // обрати джерело + перевірити fault

        // === ЧАС У РУСІ ===
        // Рахуємо коли реально їдемо або коли крутяться педалі (PAS).
        // Стоянки й світлофори не рахуються.
        // dt обмежуємо: якщо VESC мовчав, не приписуємо всю паузу в поїздку.
        {
            const float TRIP_MOVE_KMH = 1.0f;
            int64_t t_now = esp_timer_get_time();
            if (m_trip_tick_us != 0) {
                int64_t dt = t_now - m_trip_tick_us;
                bool is_moving = (m_live.speed_kmh > TRIP_MOVE_KMH) || m_live.pas_active || (m_live.pas_cadence_rpm > 5.0f);
                if (dt > 0 && dt < 2000000 && is_moving)
                    m_stats.trip_sec += dt / 1000000.0;
            }
            m_trip_tick_us = t_now;
            m_live.trip_min = (uint16_t)(m_stats.trip_sec / 60.0);
        }

        // === ПІКОВІ ЗНАЧЕННЯ ===
        if (m_live.power > m_stats.max_power) {
            m_stats.max_power = m_live.power;
        }
        if (m_live.current > m_stats.max_current) {
            m_stats.max_current = m_live.current;
        }
        if (m_live.speed_kmh > m_stats.max_speed) {
            m_stats.max_speed = m_live.speed_kmh;
        }

        // =====================================================================
        // ІНКРЕМЕНТАЛЬНА ОДОМЕТРІЯ (стійка до ребуту VESC)
        // =====================================================================
        
        const uint32_t cur_wheel_pulses = SpeedSensor::instance().getPulseCount();
        if (m_first_vesc_read) {
            // Перший пакет після старту ESP32 - просто запам'ятовуємо
            m_prev_tacho = tacho;
            m_prev_wheel_pulses = cur_wheel_pulses;
            m_prev_wh = watt_hours;
            m_first_vesc_read = false;
            ESP_LOGI("ODO", "First read: tacho=%ld, wheel_pulses=%lu, wh=%.2f",
                     (long)tacho, (unsigned long)cur_wheel_pulses, watt_hours);
        } else {
            // --- ДЕТЕКЦІЯ РЕБУТУ VESC ---
            // Якщо tacho різко зменшився (і це НЕ рух назад / MODE_R) або watt_hours < prev — це ребут VESC
            bool vesc_rebooted = false;
            bool moving_reverse = (erpm < -50.0f) || (m_live.current_mode == MODE_R);

            if (!moving_reverse && tacho < m_prev_tacho - 5000) {
                // Тахометр скинувся (був 50000, став 100)
                vesc_rebooted = true;
                ESP_LOGW("ODO", "VESC reboot detected (tacho: %ld -> %ld)",
                         (long)m_prev_tacho, (long)tacho);
            }
            
            if (watt_hours < m_prev_wh - 0.5f) {
                // Wh скинувся
                vesc_rebooted = true;
                ESP_LOGW("ODO", "VESC reboot detected (wh: %.2f -> %.2f)", 
                         m_prev_wh, watt_hours);
            }
            
            // Завжди рахуємо дельту імпульсів датчика колеса (незалежно від ребуту VESC)
            uint32_t delta_pulses = cur_wheel_pulses - m_prev_wheel_pulses;
            m_prev_wheel_pulses = cur_wheel_pulses;

            // Режим одометрії слідує за speedometer_mode:
            //   2 (Датчик) -> ТІЛЬКИ імпульси колеса (полюси мотора й редукція не впливають!)
            //   3 (Гібрид) -> імпульси колеса, якщо датчик справний; інакше VESC tacho
            //   1 (VESC)   -> VESC tacho (/ (6 * pole_pairs) / gear_ratio)
            const bool use_wheel_odo = (m_settings.speedometer_mode == 2) ||
                                       (m_settings.speedometer_mode == 3 && !m_live.speed_fault);

            if (use_wheel_odo) {
                if (delta_pulses > 0 && delta_pulses < 500) {
                    double delta_km = ((double)delta_pulses * wheel_circ_m) / 1000.0;
                    m_stats.total_odo_km += delta_km;
                    m_stats.trip_km += delta_km;
                    m_stats_dirty = true;
                }
            }

            if (vesc_rebooted) {
                // Просто оновлюємо prev без додавання дельти від VESC
                m_prev_tacho = tacho;
                m_prev_wh = watt_hours;
            } else {
                // --- НОРМАЛЬНИЙ ПІДРАХУНОК ДЕЛЬТИ ВІД VESC ---
                if (!use_wheel_odo) {
                    // VESC tachometer = 6 кроків комутації на 1 електричний оберт (= 6 * pole_pairs = 3 * motor_poles на оберт мотора)
                    int32_t delta_tacho = tacho - m_prev_tacho;
                    if (abs(delta_tacho) < 100000 && delta_tacho > 0) {
                        double delta_revs = (double)delta_tacho / (pole_pairs * 6.0) / gr;  // оберти КОЛЕСА
                        double delta_km = (delta_revs * wheel_circ_m) / 1000.0;
                        
                        m_stats.total_odo_km += delta_km;
                        m_stats.trip_km += delta_km;
                        m_stats_dirty = true;
                    }
                }
                
                // Дельта Wh -> споживання
                float delta_wh = watt_hours - m_prev_wh;
                if (delta_wh > 0.0f && delta_wh < 10.0f) {
                    // Нормальна дельта (до 10 Wh за один цикл - розумний максимум)
                    m_stats.trip_wh += delta_wh;
                    m_stats.total_wh += delta_wh;
                    m_stats_dirty = true;
                }
                
                m_prev_tacho = tacho;
                m_prev_wh = watt_hours;
            }
        }

        // === КОПІЮЄМО В LIVE ДЛЯ UI ===
        m_live.odo_km = (float)m_stats.total_odo_km;
        m_live.trip_km = (float)m_stats.trip_km;
        m_live.trip_wh = (float)m_stats.trip_wh;
        m_live.total_wh = (float)m_stats.total_wh;
        
        // === ЕФЕКТИВНІСТЬ (Wh/km) ===
        if (m_stats.trip_km > 0.1) {
            m_live.efficiency = (float)(m_stats.trip_wh / m_stats.trip_km);
        } else {
            m_live.efficiency = 0.0f;
        }

        // === АВТОЗБЕРЕЖЕННЯ В NVS (тільки якщо статистика реально змінилась!) ===
        if (m_stats_dirty) {
            int64_t now = esp_timer_get_time();
            // Кожні 60 секунд під час руху або через 5 сек після зупинки
            if ((now - m_last_stats_save_time) > NVS_AUTOSAVE_INTERVAL ||
                (m_live.speed_kmh < 1.0f && (now - m_last_stats_save_time) > NVS_STOP_SAVE_DELAY)) {
                saveStats();
                m_last_stats_save_time = now;
                m_stats_dirty = false;
            }
        }

        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setSpeedFromSensor(float speed_kmh) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_sensor_speed_kmh = speed_kmh;                 // сире значення з холла на колесі
        m_sensor_last_us   = esp_timer_get_time();
        updateDisplaySpeed();                           // обрати джерело + fault
        if (m_live.speed_kmh > m_stats.max_speed) {
            m_stats.max_speed = m_live.speed_kmh;
        }
        xSemaphoreGiveRecursive(m_mutex);
    }
}

// Обирає джерело швидкості за speedometer_mode і виставляє m_live.speed_kmh.
// Ставить speed_fault, якщо VESC бачить оберти, а обране джерело — 0.
// ВАЖЛИВО: викликається лише коли m_mutex ВЖЕ взято.
void EbikeData::updateDisplaySpeed() {
    const float FAULT_SPEED_KMH = 6.0f;       // VESC явно «їде» (>6 км/год, щоб 1 магніт на плавному старті не давав хибний fault)
    int64_t now = esp_timer_get_time();

    float sensor = m_sensor_speed_kmh;
    if (now - m_sensor_last_us > 1500000) sensor = 0.0f;   // 1.5 с без імпульсу = стоїмо
    float vesc = m_vesc_speed_kmh;

    uint8_t src = m_settings.speedometer_mode;             // 1=VESC, 2=датчик, 3=гібрид
    float shown;
    if      (src == 2) shown = sensor;                          // тільки датчик
    else if (src == 3) shown = (vesc > 0.5f) ? vesc : sensor;   // гібрид: VESC коли крутить, інакше датчик
    else               shown = vesc;                            // VESC (дефолт)
    m_live.speed_kmh = shown;

    // FAULT має сенс лише коли джерело НЕ VESC (для VESC швидкість похідна від erpm).
    bool moving_by_vesc = (vesc > FAULT_SPEED_KMH);
    bool stopped_by_src = (shown < 0.5f);
    if (src != 1 && moving_by_vesc && stopped_by_src) {
        if (m_fault_since_us == 0) m_fault_since_us = now;
        if (now - m_fault_since_us > 2500000) {            // тримається > 2.5 с (запас під 1 магніт на колесі)
            if (!m_live.speed_fault)
                ESP_LOGW(TAG, "Спідометр: VESC бачить ~%.0f км/год, а датчик 0 — несправний датчик або не той напрямок руху", vesc);
            m_live.speed_fault = true;
        }
    } else {
        m_fault_since_us = 0;
        m_live.speed_fault = false;
    }
}

// Зберігає налаштування в NVS, ЯКЩО змінився стартовий режим (debounce проти зносу флеша).
// Викликати періодично (раз на ~1-2 с) з будь-якої задачі. saveSettings мьютекс не бере,
// тож читаємо/чистимо прапорець під локом, а сам запис робимо поза ним.
void EbikeData::flushSettings() {
    bool dirty = false;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        dirty = m_startup_mode_dirty;
        m_startup_mode_dirty = false;
        xSemaphoreGiveRecursive(m_mutex);
    }
    if (dirty) saveSettings();
}

void EbikeData::toggleMode() {
    nextMode();  // toggleMode тепер просто викликає nextMode
}

void EbikeData::nextMode() {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        // З режиму R виходимо завжди в N
        if (m_live.current_mode == MODE_R) {
            m_live.current_mode = MODE_N;
        } else {
            m_live.current_mode = (m_live.current_mode + 1) % RIDE_MODE_COUNT;
        }
        
        m_settings.startup_mode = m_live.current_mode;
        m_startup_mode_dirty = true;   // збережемо у NVS через flushSettings()
        m_limits_update_needed = true;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::prevMode() {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (m_live.current_mode == MODE_R) {
            m_live.current_mode = MODE_N;
        } else if (m_live.current_mode == MODE_N) {
            // Вхід у задній хід ТІЛЬКИ якщо він дозволений у налаштуваннях та байк повністю зупинено (<= 0.8 км/год)
            if (m_settings.reverse_enabled && m_live.speed_kmh <= 0.8f && fabsf(m_vesc_speed_kmh) <= 0.8f) {
                m_live.current_mode = MODE_R;
            } else {
                m_live.current_mode = RIDE_MODE_COUNT - 1;  // 5
            }
        } else {
            m_live.current_mode--;
        }
        
        if (m_live.current_mode != MODE_R) {
            m_settings.startup_mode = m_live.current_mode;
            m_startup_mode_dirty = true;
        }
        
        m_limits_update_needed = true;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setMode(uint8_t mode) {
    if (mode != MODE_R && mode >= RIDE_MODE_COUNT) mode = RIDE_MODE_COUNT - 1;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (mode == MODE_R && (!m_settings.reverse_enabled || m_live.speed_kmh > 0.8f)) {
            xSemaphoreGiveRecursive(m_mutex);
            return; // Захист: не перемикати у задній хід на ходу або якщо вимкнено
        }
        m_live.current_mode = mode;
        if (mode != MODE_R) {
            m_settings.startup_mode = m_live.current_mode;
            m_startup_mode_dirty = true;
        }
        m_limits_update_needed = true;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

uint8_t EbikeData::getMode() const {
    return m_live.current_mode;
}

EbikeStats EbikeData::getStats() {
    static EbikeStats last_valid;
    EbikeStats temp;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        temp = m_stats;
        last_valid = temp;
        xSemaphoreGiveRecursive(m_mutex);
        return temp;
    }
    return last_valid;
}

EbikeLive EbikeData::getLiveData() {
    static EbikeLive last_valid;
    EbikeLive temp;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        temp = m_live;

        // Перевірка таймауту (2 секунди = 2 000 000 мкс)
        int64_t now = esp_timer_get_time();
        if ((now - m_last_packet_time) > 2000000) {
            temp.is_online = false; // Зв'язок втрачено
        }

        last_valid = temp;
        xSemaphoreGiveRecursive(m_mutex);
        return temp;
    }
    return last_valid;
}

EbikeSettings EbikeData::getSettings() {
    static EbikeSettings last_valid;
    EbikeSettings temp;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        temp = m_settings;
        last_valid = temp;
        xSemaphoreGiveRecursive(m_mutex);
        return temp;
    }
    return last_valid;
}

bool EbikeData::isLimitsUpdateNeeded() {
    bool needed = false;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        needed = m_limits_update_needed;
        xSemaphoreGiveRecursive(m_mutex);
    }
    return needed;
}

void EbikeData::clearLimitsUpdateFlag() {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_limits_update_needed = false;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::getCurrentModeLimits(float &current, float &speed_kmh) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        
      // 1. Спочатку беремо АВТОМАТИЧНИЙ ліміт (наші 69А з NVS)
        float base_current_limit = m_hw_max_current; 
        
        // 2. Перевіряємо: чи вписав користувач щось вручну?
        // Якщо там 0 -> умова не спрацює, залишиться 69А.
        // Якщо там 30 -> умова спрацює, стане 30А.
        if (m_settings.manual_max_current > 1.0f) {
            base_current_limit = m_settings.manual_max_current;
        }
    // --- ІНІЦІАЛІЗАЦІЯ (Щоб не було нулів) ---
        // Якщо switch провалиться, у нас будуть хоча б ці значення
        current = base_current_limit * 0.5f; // 50%
        speed_kmh = 25.0f; 
        // ----------------------------------------
        
        // Страховка від повного нуля (якщо і NVS пустий, і вручну 0)
        if (base_current_limit < 1.0f) base_current_limit = 20.0f;
        
        // КРОК 2: Беремо параметри з масиву режимів
        uint8_t mode_idx = m_live.current_mode;
        if (mode_idx >= RIDE_MODE_COUNT) mode_idx = MODE_3;
        
        const RideModeConfig& mode = m_settings.modes[mode_idx];
        current = base_current_limit * mode.current_scale;
        speed_kmh = mode.max_speed;
        
        // КРОК 3: Обмежуємо абсолютним максимумом VESC
        // Навіть якщо ти вручну впишеш 100А, а VESC знає, що він на 69А - 
        // ми не маємо права слати більше, ніж залізо дозволяє (safety first).
        // Хоча VESC сам це обріже, краще і тут підстрахувати, якщо ми знаємо HW ліміт.
        
        if (m_hw_max_current > 1.0f && current > m_hw_max_current) {
            // Але якщо ти ТЕСТУЄШ і хочеш обманути систему... 
            // VESC все одно обріже. Тож цей if можна залишити або прибрати.
            // Давай залишимо, щоб бачити реальну картину.
            current = m_hw_max_current; 
        }

        xSemaphoreGiveRecursive(m_mutex);
    }
}

// Копія конфіга активного режиму — для drive_ctrl_task (масштаб струму, ліміт швидкості).
RideModeConfig EbikeData::getActiveMode() {
    RideModeConfig cfg = {};
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        uint8_t i = m_live.current_mode;
        if (i == MODE_R) {
            // Конфігурація для безпечного заднього ходу:
            cfg.current_scale = m_settings.reverse_current_scale;
            cfg.max_speed = m_settings.reverse_speed_limit;
            cfg.max_duty = 0.35f;
            cfg.erpm_limit = 0.0f;
            cfg.fw_current = 0.0f;
            cfg.fw_duty_start = 0.99f;
        } else {
            if (i >= RIDE_MODE_COUNT) i = MODE_3;
            cfg = m_settings.modes[i];
        }
        xSemaphoreGiveRecursive(m_mutex);
    }
    return cfg;
}

// Копія конфіга довільного режиму (для веб-форми).
RideModeConfig EbikeData::getModeConfig(uint8_t idx) {
    RideModeConfig cfg = {};
    if (idx >= RIDE_MODE_COUNT) return cfg;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        cfg = m_settings.modes[idx];
        xSemaphoreGiveRecursive(m_mutex);
    }
    return cfg;
}

// Записати конфіг режиму idx. saveSettings() викликає той, хто міняє (щоб не
// смикати NVS на кожен із 6 режимів окремо).
void EbikeData::setModeConfig(uint8_t idx, const RideModeConfig &cfg) {
    if (idx >= RIDE_MODE_COUNT) return;
    RideModeConfig c = cfg;
    // клампи: захист від кривих значень із форми
    if (c.current_scale < 0.0f) c.current_scale = 0.0f;
    if (c.current_scale > 1.0f) c.current_scale = 1.0f;
    if (c.max_duty     < 0.0f)  c.max_duty     = 0.0f;
    if (c.max_duty     > 1.0f)  c.max_duty     = 1.0f;
    if (c.erpm_limit   < 0.0f)  c.erpm_limit   = 0.0f;
    if (c.max_speed    < 0.0f)  c.max_speed    = 0.0f;
    if (c.fw_current   < 0.0f)  c.fw_current   = 0.0f;
    if (c.fw_current   > 100.0f) c.fw_current  = 100.0f;
    if (c.fw_duty_start < 0.5f) c.fw_duty_start = 0.5f;
    if (c.fw_duty_start > 0.99f) c.fw_duty_start = 0.99f;

    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.modes[idx] = c;
        // ВАЖЛИВО: drive_ctrl_task КЕШУЄ конфіг режиму й перечитує його лише за цим
        // прапорцем. Без нього правки з веб-форми лягають у NVS, але тяга далі
        // працює за старою копією (напр. міняєш режим 5, сидячи в режимі 5).
        m_limits_update_needed = true;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setManualLimits(float current, float erpm) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.manual_max_current = current;
        m_settings.manual_max_erpm = erpm;
        
        // Одразу кажемо системі, що треба перерахувати поточні режими
        m_limits_update_needed = true;
        
        xSemaphoreGiveRecursive(m_mutex);
        // saveSettings(); // Можна розкоментувати, якщо хочеш зберігати одразу
    }
}

void EbikeData::getEffectiveBaseLimits(float &base_current, float &base_erpm) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        
        // ЛОГІКА ПРІОРИТЕТІВ:
        
        // 1. Струм
        if (m_settings.manual_max_current > 1.0f) {
            base_current = m_settings.manual_max_current; // Ручний
        } else {
            base_current = m_hw_max_current; // Авто (з VESC/NVS)
        }

        // 2. ERPM
        if (m_settings.manual_max_erpm > 1000.0f) {
            base_erpm = m_settings.manual_max_erpm; // Ручний
        } else {
            base_erpm = m_hw_max_erpm; // Авто
        }

        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setWheelDiameter(uint16_t mm) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.wheel_diam_mm = mm;
        xSemaphoreGiveRecursive(m_mutex);
        //saveSettings();
    }
}

void EbikeData::setMotorPoles(uint8_t poles) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.motor_poles = poles;
        xSemaphoreGiveRecursive(m_mutex);
        //saveSettings();
    }
}

// Режим спідометра: 1=VESC(ERPM), 2=Датчик(GPIO14), 3=Гібрид
void EbikeData::setSpeedometerMode(uint8_t mode) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        // Валідація: тільки 1, 2, 3
        if (mode < 1 || mode > 3) mode = 1;
        m_settings.speedometer_mode = mode;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setPasMagnets(uint8_t m) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (m < 4) m = 4;
        if (m > 36) m = 36;
        m_settings.pas_magnets = m;
        xSemaphoreGiveRecursive(m_mutex);
        saveSettings();
    }
}

void EbikeData::setScreensaverTimeout(uint8_t minutes) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (minutes > 60) minutes = 60;
        m_settings.screensaver_timeout_min = minutes;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

// Тюнінг контуру тяги. Клампи — щоб криве значення з веб-форми не зламало драйв:
// нульове вікно = ліміт стає bang-bang, нульова швидкість відновлення = газ
// «залипає» вимкненим назавжди після першого ж спрацювання.
void EbikeData::setDriveTuning(float taper_kmh, float rec_speed,
                               float taper_duty, float rec_duty,
                               float erpm_frac, float ramp) {
    taper_kmh  = fminf(fmaxf(taper_kmh,  1.0f),    50.0f);
    rec_speed  = fminf(fmaxf(rec_speed,  0.0005f),  1.0f);
    taper_duty = fminf(fmaxf(taper_duty, 0.005f),   0.5f);
    rec_duty   = fminf(fmaxf(rec_duty,   0.0005f),  1.0f);
    erpm_frac  = fminf(fmaxf(erpm_frac,  0.01f),    0.9f);
    ramp       = fminf(fmaxf(ramp,       0.001f),   1.0f);

    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.tune_taper_kmh  = taper_kmh;
        m_settings.tune_rec_speed  = rec_speed;
        m_settings.tune_taper_duty = taper_duty;
        m_settings.tune_rec_duty   = rec_duty;
        m_settings.tune_erpm_frac  = erpm_frac;
        m_settings.tune_ramp       = ramp;
        m_limits_update_needed = true;   // drive_ctrl_task перечитає кеш
        xSemaphoreGiveRecursive(m_mutex);
    }
}

// Оновлений сеттер (тепер він приймає float для напруги банки)
void EbikeData::setBatterySpec(uint8_t cells, float min_v, float max_v) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.battery_cells = cells;
        m_settings.battery_min_v = min_v;
        m_settings.battery_max_v = max_v;
        xSemaphoreGiveRecursive(m_mutex);
        // saveSettings(); // Закоментовано, бо зберігаємо кнопкою
    }
}

// Додаємо ініціалізацію змінних trip у конструктор, якщо треба, але краще при отриманні перших даних


void EbikeData::resetTrip() {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        // Скидаємо trip в статистиці
        m_stats.trip_km = 0.0;
        m_stats.trip_wh = 0.0;
        m_stats.trip_sec = 0.0;
        m_trip_tick_us = 0;
        m_stats.max_speed = 0.0f;
        m_stats.max_current = 0.0f;
        m_stats.max_power = 0.0f;
        
        // Оновлюємо live дані
        m_live.trip_km = 0.0f;
        m_live.trip_wh = 0.0f;
        m_live.trip_min = 0;
        m_live.efficiency = 0.0f;
        
        ESP_LOGI(TAG, "Trip reset");
        
        xSemaphoreGiveRecursive(m_mutex);
        saveStats(); 
    }
}

void EbikeData::setFWSettings(float fw_current, float fw_duty_start) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.fw_current_max = fw_current;
        m_settings.fw_duty_start = fw_duty_start;
        ESP_LOGI(TAG, "FW settings updated: current=%.1fA, duty_start=%.0f%%", 
                 fw_current, fw_duty_start * 100);
        xSemaphoreGiveRecursive(m_mutex);
    }
}
// ============================================================================
// ЧАСОВИЙ ПОЯС / ЛІТНІЙ ЧАС (DST)
// GPS дає UTC; ці хелпери рахують ефективний зсув до місцевого часу.
// Правило DST — європейське: з останньої неділі березня по останню неділю
// жовтня, перехід о 01:00 UTC. Застосовується лише в режимі tz_dst_mode=1 (auto).
// ============================================================================

// Високосний рік?
static bool tz_is_leap(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

// День тижня за датою (алгоритм Сакамото): 0 = неділя ... 6 = субота.
static int tz_dow(int y, int m, int d) {
    static const int t[] = {0,3,2,5,0,3,5,1,4,6,2,4};
    if (m < 3) y -= 1;
    return (y + y/4 - y/100 + y/400 + t[m-1] + d) % 7;
}

// Дата (число місяця) останньої неділі заданого місяця.
static int tz_last_sunday(int y, int m) {
    int days_in[] = {31, tz_is_leap(y) ? 29 : 28, 31,30,31,30,31,31,30,31,30,31};
    int last = days_in[m-1];
    int dow  = tz_dow(y, m, last);    // день тижня останнього числа
    return last - dow;                // відняти зсув до найближчої попередньої неділі
}

// Чи діє європейський літній час для заданого UTC (y,m,d,h)?
static bool tz_is_dst_eu(int y, int m, int d, int h_utc) {
    if (m < 3 || m > 10) return false;          // січ,лют,лис,гру — зима
    if (m > 3 && m < 10) return true;           // кві..вер — літо
    if (m == 3) {                               // березень: після останньої неділі 01:00 UTC
        int ls = tz_last_sunday(y, 3);
        return (d > ls) || (d == ls && h_utc >= 1);
    }
    int ls = tz_last_sunday(y, 10);             // жовтень: до останньої неділі 01:00 UTC
    return (d < ls) || (d == ls && h_utc < 1);
}

// Ефективний зсув від UTC у хвилинах: базовий + 60, якщо діє DST.
// Режим: 0=off (ніколи), 1=auto (за євро-правилом), 2=on (завжди).
int EbikeData::effectiveTzOffsetMin(const RtcTime &utc) {
    int year = utc.year < 100 ? 2000 + utc.year : utc.year;   // 26 -> 2026
    int off  = m_settings.tz_offset_min;
    switch (m_settings.tz_dst_mode) {
        case 1:   // auto
            if (tz_is_dst_eu(year, utc.month, utc.date, utc.hour)) off += 60;
            break;
        case 2:   // on — DST завжди
            off += 60;
            break;
        default:  // 0 (off) і будь-яке сміття -> без DST
            break;
    }
    return off;
}

// Геттер базового зсуву (без DST).
int16_t EbikeData::getTzOffsetMin() {
    return m_settings.tz_offset_min;
}

// Сеттер часового поясу + збереження в NVS.
void EbikeData::setTimezone(int16_t offset_min, uint8_t dst_mode) {
    if (dst_mode > 2) dst_mode = 0;             // клампимо тут, як в інших сеттерах
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.tz_offset_min = offset_min;
        m_settings.tz_dst_mode   = dst_mode;
        xSemaphoreGiveRecursive(m_mutex);
    }
    saveSettings();
    static const char *DST_NAME[] = { "off", "auto", "on" };
    ESP_LOGI(TAG, "Timezone set: offset=%d min, DST=%s", offset_min, DST_NAME[dst_mode]);
}

void EbikeData::setReverseConfig(uint8_t enabled, float speed_limit, float current_scale) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.reverse_enabled = enabled ? 1 : 0;
        if (speed_limit >= 1.0f && speed_limit <= 15.0f) {
            m_settings.reverse_speed_limit = speed_limit;
        }
        if (current_scale >= 0.05f && current_scale <= 0.8f) {
            m_settings.reverse_current_scale = current_scale;
        }
        // Якщо задній хід вимкнули, а байк був у MODE_R -> повертаємо в MODE_N
        if (!m_settings.reverse_enabled && m_live.current_mode == MODE_R) {
            m_live.current_mode = MODE_N;
            m_limits_update_needed = true;
        }
        xSemaphoreGiveRecursive(m_mutex);
    }
    saveSettings();
    ESP_LOGI(TAG, "Reverse mode config: enabled=%d, speed_limit=%.1f, scale=%.2f",
             m_settings.reverse_enabled, m_settings.reverse_speed_limit, m_settings.reverse_current_scale);
}

void EbikeData::setPasState(bool active, float cadence_rpm) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_live.pas_active = active;
        m_live.pas_cadence_rpm = cadence_rpm;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setWs2812Color(uint8_t r, uint8_t g, uint8_t b) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.ws2812_r = r;
        m_settings.ws2812_g = g;
        m_settings.ws2812_b = b;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::getWs2812Color(uint8_t &r, uint8_t &g, uint8_t &b) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        r = m_settings.ws2812_r;
        g = m_settings.ws2812_g;
        b = m_settings.ws2812_b;
        xSemaphoreGiveRecursive(m_mutex);
    } else {
        r = m_settings.ws2812_r;
        g = m_settings.ws2812_g;
        b = m_settings.ws2812_b;
    }
}

void EbikeData::setWledConfig(uint8_t w1_mode, uint8_t w1_cnt, uint8_t w1_br,
                              uint8_t w2_mode, uint8_t w2_cnt, uint8_t w2_br, uint8_t w2_zz, uint8_t swap) {
    if (w1_mode > 4) w1_mode = 2;
    if (w1_cnt < 1) w1_cnt = 1;
    if (w1_cnt > 120) w1_cnt = 120;
    if (w1_br < 5) w1_br = 5;
    if (w1_br > 50) w1_br = 50;
    if (w2_mode > 2) w2_mode = 1;
    if (w2_cnt < 1) w2_cnt = 1;
    if (w2_cnt > 64) w2_cnt = 64;
    if (w2_br < 5) w2_br = 5;
    if (w2_br > 50) w2_br = 50;
    w2_zz = w2_zz ? 1 : 0;
    swap  = swap  ? 1 : 0;

    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.wled1_mode   = w1_mode;
        m_settings.wled1_count  = w1_cnt;
        m_settings.wled1_bright = w1_br;
        m_settings.wled2_mode   = w2_mode;
        m_settings.wled2_count  = w2_cnt;
        m_settings.wled2_bright = w2_br;
        m_settings.wled2_zigzag = w2_zz;
        m_settings.wled_swap    = swap;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setLowerCalibParam(uint8_t key, uint32_t val) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        switch (key) {
            case EBT_SET_LOWER_THR_MIN: m_settings.lower_thr_min = (uint16_t)val; break;
            case EBT_SET_LOWER_THR_MAX: m_settings.lower_thr_max = (uint16_t)val; break;
            case EBT_SET_LOWER_THR_DB:  m_settings.lower_thr_deadband = (uint16_t)val; break;
            case EBT_SET_LOWER_BRK_MIN: m_settings.lower_brk_min = (uint16_t)val; break;
            case EBT_SET_LOWER_BRK_MAX: m_settings.lower_brk_max = (uint16_t)val; break;
            case EBT_SET_LOWER_BRK_DB:  m_settings.lower_brk_deadband = (uint16_t)val; break;
            default: break;
        }
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::saveCalibToNvs() {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        bool thr_ok = (m_settings.lower_thr_max > m_settings.lower_thr_min + m_settings.lower_thr_deadband);
        m_settings.lower_calib_done = thr_ok ? 1 : 0;
        xSemaphoreGiveRecursive(m_mutex);
    }
    saveSettings();
}

void EbikeData::setPasDirConfig(uint8_t magnets, uint8_t dir_en, uint8_t dir_invert,
                                float duty_fwd_pct, float duty_rev_pct, uint8_t confirm_pulses) {
    if (magnets < 4) magnets = 4;
    if (magnets > 36) magnets = 36;
    if (confirm_pulses < 1) confirm_pulses = 1;
    if (confirm_pulses > 5) confirm_pulses = 5;
    int fwd_x2 = (int)(duty_fwd_pct * 2.0f + 0.5f);
    int rev_x2 = (int)(duty_rev_pct * 2.0f + 0.5f);
    if (fwd_x2 < 60) fwd_x2 = 60;
    if (fwd_x2 > 180) fwd_x2 = 180;
    if (rev_x2 < 20) rev_x2 = 20;
    if (rev_x2 > 140) rev_x2 = 140;
    if (rev_x2 >= fwd_x2) { fwd_x2 = 105; rev_x2 = 95; }

    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.pas_magnets     = magnets;
        m_settings.pas_dir_en      = dir_en ? 1 : 0;
        m_settings.pas_dir_invert  = dir_invert ? 1 : 0;
        m_settings.pas_duty_fwd_x2 = (uint8_t)fwd_x2;
        m_settings.pas_duty_rev_x2 = (uint8_t)rev_x2;
        m_settings.pas_dir_confirm = confirm_pulses;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

void EbikeData::setEnvSource(uint8_t src) {
    if (src > EBT_ENV_SRC_MEAN) src = EBT_ENV_SRC_AUTO;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_settings.env_source = src;
        xSemaphoreGiveRecursive(m_mutex);
    }
}

uint8_t EbikeData::getEnvSource() {
    uint8_t src = EBT_ENV_SRC_AUTO;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        src = m_settings.env_source;
        xSemaphoreGiveRecursive(m_mutex);
    }
    return src;
}

void EbikeData::setDispEnv(float temp_c, float press_hpa, float hum_pct, bool valid) {
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        m_disp_env_valid = valid;
        if (valid) {
            m_disp_temp      = temp_c;
            m_disp_press     = press_hpa;
            m_disp_hum       = hum_pct;
            m_disp_env_ts_us = esp_timer_get_time();
        } else {
            m_disp_env_ts_us = 0;
        }
        xSemaphoreGiveRecursive(m_mutex);
    }
}

bool EbikeData::getDispEnv(float *out_temp_c, float *out_press_hpa, float *out_hum_pct) {
    bool ok = false;
    if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (m_disp_env_valid && m_disp_env_ts_us != 0 &&
            (esp_timer_get_time() - m_disp_env_ts_us) < 5000000LL) {
            if (out_temp_c)    *out_temp_c    = m_disp_temp;
            if (out_press_hpa) *out_press_hpa = m_disp_press;
            if (out_hum_pct)   *out_hum_pct   = m_disp_hum;
            ok = true;
        }
        xSemaphoreGiveRecursive(m_mutex);
    }
    return ok;
}

bool EbikeData::resolveEnvData(float *out_temp_c, float *out_press_hpa, float *out_hum_pct, uint8_t *out_active_src) {
    float tl = 0.0f, pl = 0.0f, hl = 0.0f;
    float td = 0.0f, pd = 0.0f, hd = 0.0f;
    bool lwr_ok  = bme280_get_data(&tl, &pl, &hl);
    bool disp_ok = getDispEnv(&td, &pd, &hd);
    uint8_t src  = getEnvSource();

    bool ok = false;
    float t = 0.0f, p = 0.0f, h = 0.0f;
    uint8_t active = EBT_ENV_ACTIVE_NONE;

    switch (src) {
        case EBT_ENV_SRC_DISPLAY:
            if (disp_ok) { t = td; p = pd; h = hd; active = EBT_ENV_ACTIVE_DISP; ok = true; }
            break;
        case EBT_ENV_SRC_LOWER:
            if (lwr_ok)  { t = tl; p = pl; h = hl; active = EBT_ENV_ACTIVE_LWR;  ok = true; }
            break;
        case EBT_ENV_SRC_MEAN:
            if (disp_ok && lwr_ok) {
                t = (td + tl) * 0.5f;
                p = (pd + pl) * 0.5f;
                h = (hd + hl) * 0.5f;
                active = EBT_ENV_ACTIVE_MEAN;
                ok = true;
            } else if (disp_ok) {
                t = td; p = pd; h = hd; active = EBT_ENV_ACTIVE_DISP; ok = true;
            } else if (lwr_ok) {
                t = tl; p = pl; h = hl; active = EBT_ENV_ACTIVE_LWR;  ok = true;
            }
            break;
        case EBT_ENV_SRC_AUTO:
        default:
            if (disp_ok)      { t = td; p = pd; h = hd; active = EBT_ENV_ACTIVE_DISP; ok = true; }
            else if (lwr_ok)  { t = tl; p = pl; h = hl; active = EBT_ENV_ACTIVE_LWR;  ok = true; }
            break;
    }

    if (out_temp_c)     *out_temp_c     = ok ? t : 0.0f;
    if (out_press_hpa)  *out_press_hpa  = ok ? p : 0.0f;
    if (out_hum_pct)    *out_hum_pct    = ok ? h : 0.0f;
    if (out_active_src) *out_active_src = active;
    return ok;
}
