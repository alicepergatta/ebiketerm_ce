#pragma once
#include <stdint.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_timer.h"
#include "config.h"

// Індекси режимів
enum RideMode {
    MODE_N = 0,   // Нейтральний (мотор не крутить)
    MODE_1 = 1,   // Найслабший
    MODE_2 = 2,
    MODE_3 = 3,   // Середній
    MODE_4 = 4,
    MODE_5 = 5,   // Максимум
    MODE_R = 6    // Задній хід (Reverse)
};

// Конфігурація одного режиму
struct RideModeConfig {
    float current_scale;   // 0.0-1.0 (множник струму)
    float max_duty;        // 0.0-1.0 (макс duty cycle)
    float erpm_limit;      // 0 = без ліміту
    float max_speed;       // км/год для відображення
    float fw_current;      // струм Field Weakening, А (0 = вимкнено)
    float fw_duty_start;   // поріг активації duty cycle (напр. 0.94)
};

// Дефолтні значення режимів (з config.h)
#define DEFAULT_MODE_N  DEFAULT_MODE_N_CFG
#define DEFAULT_MODE_1  DEFAULT_MODE_1_CFG
#define DEFAULT_MODE_2  DEFAULT_MODE_2_CFG
#define DEFAULT_MODE_3  DEFAULT_MODE_3_CFG
#define DEFAULT_MODE_4  DEFAULT_MODE_4_CFG
#define DEFAULT_MODE_5  DEFAULT_MODE_5_CFG

// ============================================================================
// ПРАВИЛА ЗБЕРЕЖЕННЯ NVS ТА УПРАВЛІННЯ РИЗИКАМИ:
// 1. ПОРЯДОК ПОЛІВ: Ніколи не міняти місцями і не видаляти існуючі поля!
//    NVS завантажується толерантно: байти зі старого Flash накладаються на початок
//    структури. Якщо змінити порядок або тип полів, старі байти ляжуть на чужі змінні.
// 2. РОЗШИРЕННЯ: Будь-які нові параметри ДОПИСУВАТИ ВИКЛЮЧНО В КІНЕЦЬ структури!
//    Тоді нові поля при читанні старого блобу залишаються зі своїми дефолтними значеннями.
// 3. СТИРАННЯ FLASH: Флешер (flash_bike.py) прошиває тільки app/bootloader і НЕ чіпає NVS.
//    Повне стирання чіпа (erase_flash) або зміна partitions.csv затирає Flash фізично.
// 4. РЕСУРС FLASH (WEAR LEVELING): Запис у NVS виконувати тільки за явною подією
//    (зміна в меню, збереження конфігу), ніколи не писати в швидких циклах (напр. 500 Гц).
// ============================================================================
struct EbikeSettings {
    // --- Версія структури (для міграції налаштувань) ---
    uint8_t version = SETTINGS_VERSION;
    // Фізичні параметри
    uint8_t motor_poles = DEFAULT_MOTOR_POLES;      
    uint16_t wheel_diam_mm = DEFAULT_WHEEL_DIAM_MM;   
    float gear_ratio = DEFAULT_GEAR_RATIO;  // обертів МОТОРА на 1 оберт КОЛЕСА (прямий = 1.0)

    // Параметри батареї дефолтні
    uint8_t battery_cells = DEFAULT_BATTERY_CELLS;
    float battery_min_v = DEFAULT_CELL_MIN_V;   // Напруга ОДНІЄЇ банки (3.0V)
    float battery_max_v = DEFAULT_CELL_MAX_V;   // Напруга ОДНІЄЇ банки (4.2V)

    // --- Ручні ліміти (0 = АВТО/VESC) ---
    float manual_max_current = 0.0f; 
    float manual_max_erpm = 0.0f;

    // --- Field Weakening налаштування (записуються в VESC EEPROM) ---
    float fw_current_max = 0.0f;      // Струм FW (0 = вимкнено)
    float fw_duty_start = 0.85f;      // Поріг активації FW (85%)

    // --- Запам'ятовуємо останній режим ---
    uint8_t startup_mode = RIDE_MODE_DEFAULT;

    // --- Режим спідометра ---
    // 1 = VESC (швидкість по ERPM контролера, для hub-моторів)
    // 2 = Датчик (зовнішній Hall датчик на колесі, GPIO14)  
    // 3 = Гібрид (VESC коли мотор крутить, датчик коли накат/гальмування)
    uint8_t speedometer_mode = 1;     // Дефолт - VESC
    // --- Часовий пояс ---
    int16_t tz_offset_min = DEFAULT_TZ_OFFSET_MIN;  // базовий зсув від UTC
    // Тип НАВМИСНО лишається uint8_t: розмір EbikeSettings не міняється,
    // CRC у loadSettings не ламається, налаштування низу не скидаються.
    uint8_t tz_dst_mode   = DEFAULT_TZ_DST_MODE;    // DST: 0=off, 1=auto, 2=on

    // --- Таймаут скрінсейвера (хвилини, 0 = вимкнено) ---
    uint8_t screensaver_timeout_min = 1;  // Дефолт 1 хвилина

    // --- Тюнінг контуру тяги (крутиться з веб-форми, без перепрошивки) ---
    // Ліміти працюють так: у ВІКНІ перед лімітом газ плавно спадає до 0.
    // Ріжемо завжди миттєво (безпека), а відновлюємо зі швидкістю rec_* —
    // це головний важіль проти автоколивань.
    float tune_taper_kmh   = 2.5f;    // вікно спаду перед max_speed, км/год (2.5 замість 13 для чіткої тяги)
    float tune_rec_speed   = 0.08f;   // швидкість відновлення після ліміту швидкості
    float tune_taper_duty  = 0.05f;   // вікно спаду перед max_duty (абсолютне)
    float tune_rec_duty    = 0.05f;   // швидкість відновлення після ліміту duty
    float tune_erpm_frac   = 0.10f;   // вікно спаду перед erpm_limit = частка від ліміту
    float tune_ramp        = 0.02f;   // загальна плавність наростання газу (крок уставки за цикл)
    
    // --- CRC для валідації налаштувань ---
    uint32_t crc = 0;

    // --- Масив режимів N, 1, 2, 3, 4, 5 ---
    RideModeConfig modes[RIDE_MODE_COUNT] = {
        DEFAULT_MODE_N,
        DEFAULT_MODE_1,
        DEFAULT_MODE_2,
        DEFAULT_MODE_3,
        DEFAULT_MODE_4,
        DEFAULT_MODE_5
    };

    // --- WS2812 RGB підсвітка / матриця (0-255) ---
    uint8_t ws2812_r = 0;
    uint8_t ws2812_g = 120;
    uint8_t ws2812_b = 255;

    // --- Задній хід (Reverse) ---
    uint8_t reverse_enabled = 0;          // 0 = вимкнено (R режим недоступний), 1 = дозволено
    float   reverse_speed_limit = 6.0f;   // ліміт швидкості заднього ходу (км/год)
    float   reverse_current_scale = 0.25f;// обмеження сили тяги заднього ходу (25%)

    // --- Калібрування газу та гальма для локального АЦП (main / lower: GPIO1 / GPIO4) ---
    uint16_t lower_thr_min = 0;
    uint16_t lower_thr_max = 0;
    uint16_t lower_thr_deadband = 40;
    uint16_t lower_brk_min = 0;
    uint16_t lower_brk_max = 0;
    uint16_t lower_brk_deadband = 40;

    // --- Датчик PAS ---
    uint8_t pas_magnets = 12; // Кількість магнітів на диску PAS (4..36)

    // --- Прапорець валідного калібрування локального АЦП Lower ---
    uint8_t lower_calib_done = 0; // 0 = не калібровано (тяга з Lower ADC заблокована), 1 = калібровано

    // --- Джерело ENV-сенсора (BME280): 0=Auto(Disp->Lwr), 1=Display, 2=Lower, 3=Mean ---
    uint8_t env_source = 0;

    // --- Детектор напряму 3-провідного Hall-effect PAS (за асиметрією Duty_H%) ---
    uint8_t pas_dir_en      = 1;   // 0 = ігнорувати напрям, 1 = розрізняти FWD/REV
    uint8_t pas_dir_invert  = 0;   // 0 = FWD має вищий Duty_H%, 1 = FWD має нижчий Duty_H%
    uint8_t pas_duty_fwd_x2 = 105; // поріг FWD у піввідсотках (105 => 52.5% Duty_H)
    uint8_t pas_duty_rev_x2 = 95;  // поріг REV у піввідсотках (95 => 47.5% Duty_H)
    uint8_t pas_dir_confirm = 2;   // поспіль FWD-імпульсів для підтвердження FWD (1..5)

    // --- WLED1 (рама / гірлянда, GPIO11) та WLED2 (задня матриця 8x8 / стоп, GPIO12) ---
    uint8_t wled1_mode   = 2;   // 0=OFF, 1=Static, 2=Rainbow, 3=Garland, 4=Breathe
    uint8_t wled1_count  = 1;   // 1..120
    uint8_t wled1_bright = 30;  // 5..100%
    uint8_t wled2_mode   = 1;   // 0=OFF, 1=Matrix 8x8 (Heart/Brake/Turn), 2=Simple Tail/Stop
    uint8_t wled2_count  = 8;   // 1..64 (для Simple Tail/Stop)
    uint8_t wled2_bright = 20;  // 5..100%
    uint8_t wled2_zigzag = 1;   // 1=змійка (zigzag), 0=рядкова (progressive)
    uint8_t wled_swap    = 0;   // 0=WLED1->GPIO11, WLED2->GPIO12; 1=поміняти місцями
};

struct EbikeLive {
    float voltage = 0.0f;
    float current = 0.0f;
    float power = 0.0f;
    float rpm = 0.0f;
    float erpm = 0.0f;          // Електричні RPM (сирі)
    float speed_kmh = 0.0f;
    float temp_mosfet = 0.0f;
    float temp_motor = 0.0f;
    uint8_t battery_percent = 0;
    
    // Одометрія (копіюється з m_stats для UI)
    float odo_km = 0.0f;        // Загальний пробіг
    float trip_km = 0.0f;       // Поточна поїздка км
    float trip_wh = 0.0f;       // Поточна поїздка Wh
    float efficiency = 0.0f;    // Ефективність (Wh/km)
    float total_wh = 0.0f;      // Загальне споживання
    
    uint16_t trip_min = 0;      // час у русі за поїздку, хвилини

    float duty = 0.0f;          // заповнення ШІМ VESC (-1.0..1.0)
    bool pas_active = false;    // чи активне педалювання
    float pas_cadence_rpm = 0.0f; // каденс педалювання

    uint8_t current_mode = MODE_3;  // Поточний режим (індекс 0-5)
    bool is_online = false;
    bool speed_fault = false;       // ERPM є, а швидкість з обраного джерела = 0
    float ambient_lux = -1.0f;      // Освітленість з сенсора дисплея (VEML7700), lux (<0 = NA)
};

struct EbikeStats {
    double total_odo_km = 0.0;  // Загальний пробіг (double для точності)
    double trip_km = 0.0;       // Поїздка км
    double trip_wh = 0.0;       // Поїздка Wh (double для точності)
    double total_wh = 0.0;      // Загальне споживання Wh
    
    // Пікові значення за поїздку
    float max_speed = 0.0f;   
    float max_current = 0.0f; 
    float max_power = 0.0f;

    // Час у РУСІ за поїздку (стоянки не рахуються). Додано в КІНЕЦЬ структури
    // навмисно: loadStats() читає старий, коротший blob і кладе його на початок,
    // а нове поле лишається нулем — так ODO не губиться при оновленні прошивки.
    double trip_sec = 0.0;
};

struct RtcTime;   // повне визначення — у rtc_ds3231.h (підключають у .cpp-викликачах)

class EbikeData {
private:
    EbikeSettings m_settings;
    EbikeLive m_live;
    EbikeStats m_stats;
    SemaphoreHandle_t m_mutex;
    bool m_limits_update_needed = false; 

    // --- ЗМІННІ ДЛЯ ІНКРЕМЕНТАЛЬНОГО ПІДРАХУНКУ ---
    int32_t  m_prev_tacho = 0;
    uint32_t m_prev_wheel_pulses = 0; // Попередній лічильник імпульсів датчика колеса (GPIO14)
    float    m_prev_wh = 0.0f;        // Попереднє значення Wh для дельти
    bool m_first_vesc_read = true;    // Перше читання після старту
    int64_t m_last_stats_save_time = 0;
    bool m_stats_dirty = false;       // true лише коли статистика реально змінилась (захист NVS від зносу)

    int64_t m_last_packet_time = 0;   // Час останнього пакету від VESC
    int64_t m_trip_tick_us     = 0;   // попередній тік для накопичення часу поїздки

    // Базові ліміти ("залізна" прошивка VESC)
    float m_hw_max_current = 0.0f;  
    float m_hw_max_erpm = 0.0f;
    bool m_hw_limits_loaded = false; // Прапорець, чи ми вже зчитали базу

    // --- Швидкість: сирі джерела + селектор ---
    float   m_vesc_speed_kmh   = 0.0f;   // швидкість з VESC erpm (з урахуванням редукції)
    float   m_sensor_speed_kmh = 0.0f;   // швидкість з холла на колесі
    int64_t m_sensor_last_us   = 0;      // час останнього імпульсу датчика
    int64_t m_fault_since_us   = 0;      // відколи тримається розбіжність (для debounce fault)
    bool    m_startup_mode_dirty = false;// режим змінився, треба зберегти у NVS

    // --- Датчики дисплея (VEML7700 + BME280 по CAN) з контролем свіжості (5 с) ---
    int64_t m_lux_ts_us        = 0;
    float   m_disp_temp        = 0.0f;
    float   m_disp_press       = 0.0f;
    float   m_disp_hum         = 0.0f;
    bool    m_disp_env_valid   = false;
    int64_t m_disp_env_ts_us   = 0;

    EbikeData(); 

    // --- НОВЕ: Внутрішні методи для NVS ---
    void loadSettings();
    void updateDisplaySpeed();   // обирає джерело швидкості + ставить fault (мьютекс має бути взято)
    

    void loadStats();
    

public:
    static EbikeData& instance();
    // Оновлений сеттер (додаємо min/max voltage)
    void setBatterySpec(uint8_t cells, float min_v, float max_v);
    void updateFromVesc(float voltage, float current, float erpm, int32_t tacho, float watt_hours, float temp_fet, float temp_motor, float duty = 0.0f);
    void setPasState(bool active, float cadence_rpm = 0.0f);
    void setSpeedFromSensor(float speed_kmh);  // Швидкість з зовнішнього датчика
    void saveSettings();
    void flushSettings();   // зберегти в NVS, якщо змінився режим (кликати періодично)
    EbikeLive getLiveData();
    EbikeSettings getSettings();

    void saveStats(); // зберегти у NVS (кликати періодично)

    void setManualLimits(float current, float erpm);
    EbikeStats getStats();
    // Геттер, який повертає АКТУАЛЬНУ базу (або ручну, або VESC)
    // Це знадобиться для відображення в меню "Base Limit: 69A (Auto)"
    void getEffectiveBaseLimits(float &base_current, float &base_erpm);

    //для RTC
    int     effectiveTzOffsetMin(const RtcTime &utc);  // зсув з урахуванням DST, хв
    int16_t getTzOffsetMin();                          // базовий зсув (без DST)
    void    setTimezone(int16_t offset_min, uint8_t dst_mode);   // dst_mode: 0=off,1=auto,2=on

    // Задній хід (Reverse)
    void    setReverseConfig(uint8_t enabled, float speed_limit = 6.0f, float current_scale = 0.25f);

    // Конфігурація детектора напряму 3-провідного Hall-effect PAS
    void    setPasDirConfig(uint8_t magnets, uint8_t dir_en, uint8_t dir_invert,
                            float duty_fwd_pct, float duty_rev_pct, uint8_t confirm_pulses);
    
    // Перемикач режимів
    void toggleMode();  // Циклічний (для сумісності)
    void nextMode();    // Наступний режим (+)
    void prevMode();    // Попередній режим (-) 
    void setMode(uint8_t mode); // Прямий вибір режиму (0..5)
    uint8_t getMode() const;
    // --- НОВЕ: Скидання поїздки ---
    void resetTrip();
    // Методи для синхронізації з VESC
    bool isLimitsUpdateNeeded();
    void clearLimitsUpdateFlag();
    void getCurrentModeLimits(float &current, float &speed_kmh);
    RideModeConfig getActiveMode();   // копія конфіга поточного режиму (для drive_ctrl_task)
    RideModeConfig getModeConfig(uint8_t idx);              // копія конфіга режиму idx
    void setModeConfig(uint8_t idx, const RideModeConfig &cfg);  // записати режим idx (без saveSettings!)

    // Сеттери
    void setWheelDiameter(uint16_t mm);
    void setMotorPoles(uint8_t poles);
    void setSpeedometerMode(uint8_t mode);  // 1=VESC, 2=Датчик, 3=Гібрид
    void setScreensaverTimeout(uint8_t minutes);  // 0=вимкнено, 1-60 хв

    // Тюнінг контуру тяги (одним махом; піднімає прапорець оновлення для drive_ctrl_task)
    void setDriveTuning(float taper_kmh, float rec_speed,
                        float taper_duty, float rec_duty,
                        float erpm_frac, float ramp);
    
    // Field Weakening налаштування
    void setFWSettings(float fw_current, float fw_duty_start);
    float getFWCurrentMax() const { return m_settings.fw_current_max; }
    float getFWDutyStart() const { return m_settings.fw_duty_start; }

    // Сеттер для базових лімітів (викликаємо один раз при старті)
    void setHardwareLimits(float current, float erpm) {
        m_hw_max_current = current;
        m_hw_max_erpm = erpm;
        m_hw_limits_loaded = true;
    }

    bool isHardwareLimitsLoaded() const { return m_hw_limits_loaded; }

    float getHardwareMaxCurrent() const { return m_hw_max_current; }

    void setWs2812Color(uint8_t r, uint8_t g, uint8_t b);
    void getWs2812Color(uint8_t &r, uint8_t &g, uint8_t &b);
    void setWledConfig(uint8_t w1_mode, uint8_t w1_cnt, uint8_t w1_br,
                       uint8_t w2_mode, uint8_t w2_cnt, uint8_t w2_br, uint8_t w2_zz, uint8_t swap = 0);

    // Калібрування АЦП низу
    void setLowerCalibParam(uint8_t key, uint32_t val);
    void saveCalibToNvs();

    // Налаштування PAS
    void setPasMagnets(uint8_t m);
    uint8_t getPasMagnets() const { return m_settings.pas_magnets; }

    // Джерело ENV-сенсора (BME280): 0=Auto, 1=Display, 2=Lower, 3=Mean
    void setEnvSource(uint8_t src);
    uint8_t getEnvSource();
    void setDispEnv(float temp_c, float press_hpa, float hum_pct, bool valid);
    bool getDispEnv(float *out_temp_c, float *out_press_hpa, float *out_hum_pct);
    bool resolveEnvData(float *out_temp_c, float *out_press_hpa, float *out_hum_pct, uint8_t *out_active_src);

    void setAmbientLux(float lux) {
        if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            m_live.ambient_lux = lux;
            m_lux_ts_us = (lux >= 0.0f) ? esp_timer_get_time() : 0;
            xSemaphoreGiveRecursive(m_mutex);
        }
    }
    float getAmbientLux() {
        float l = -1.0f;
        if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            if (m_lux_ts_us != 0 && (esp_timer_get_time() - m_lux_ts_us) < 5000000LL) {
                l = m_live.ambient_lux;
            }
            xSemaphoreGiveRecursive(m_mutex);
        }
        return l;
    }

    uint32_t getTripSec() {
        uint32_t s = 0;
        if (xSemaphoreTakeRecursive(m_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            s = (uint32_t)m_stats.trip_sec;
            xSemaphoreGiveRecursive(m_mutex);
        }
        return s;
    }
};