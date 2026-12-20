#ifndef CONFIG_H
#define CONFIG_H

// ============================================================================
// КОНФІГУРАЦІЙНИЙ ФАЙЛ ПРОЄКТУ E-BIKE DASHBOARD — НИЖНЯ ПЛАТА (ESP32-S3)
// Всі константи в одному місці для зручності налаштування.
// Двоплатна архітектура: дисплей окремо (ESP32-C6), тут — VCU біля VESC.
// ============================================================================

// --- ВЕРСІЯ НАЛАШТУВАНЬ ---
// Збільшити при зміні структури EbikeSettings або дефолтних значень режимів!
// При невідповідності версії - NVS скидається до дефолтів
#define SETTINGS_VERSION        15

//для VESC-протоколу
#define VESC_OWN_CAN_ID   100    // наш controller-id для відповідей від VESC
// ============================================================================
// GPIO — ВХОДИ / ЖИВЛЕННЯ (Rev 1.4)
// ============================================================================
#define IGN_EN_LWR              GPIO_NUM_5      // Самопідхват живлення (MOSFET Q2)
#define PIN_IGNITION            IGN_EN_LWR      // аліас для сумісності

#define PIN_SPD_SENS            GPIO_NUM_14     // Датчик швидкості (Wheel Hall через U2 KL817)
#define PIN_SPEED_SENSOR        PIN_SPD_SENS    // аліас для сумісності

#define PIN_PAS_SENS            GPIO_NUM_13     // PAS (Hall/імпульс через U3 KL817)
#define PIN_PAS                 PIN_PAS_SENS    // аліас для сумісності

// --- Фара: ближнє / дальнє ---
#define PIN_HEADLOW             GPIO_NUM_7      // фара ближнє (U1 KL817 -> Q1)
#define PIN_HEADHIGH            GPIO_NUM_6      // фара дальнє
#define PIN_HEAD_LOW            PIN_HEADLOW     // аліас для сумісності
#define PIN_HEAD_HIGH           PIN_HEADHIGH    // аліас для сумісності
#define PIN_HEADLIGHT           PIN_HEADLOW     // сумісність зі старим ім'ям

// ============================================================================
// GPIO — ВИХОДИ СВІТЛА / СИГНАЛІВ (двоплатна архітектура, Rev 1.4)
// ============================================================================
#define PIN_TURN_L              GPIO_NUM_41     // поворот лівий   (MTDI — ок без JTAG)
#define PIN_TURN_R              GPIO_NUM_42     // поворот правий  (MTMS — ок без JTAG)
#define PIN_STOP                GPIO_NUM_47     // стоп-сигнал
#define PIN_BOARD_RGB_LED       GPIO_NUM_48     // адресний RGB WS2812 світлодіод на платі ESP32-S3
#define PIN_HORN                GPIO_NUM_8      // звуковий сигнал / клаксон (CN1 Pin 8, active-high)
#define PIN_WLED1               GPIO_NUM_11     // адресна стрічка 1 (WS2812, RMT)
#define PIN_WLED2               GPIO_NUM_12     // адресна стрічка 2 (WS2812, RMT)
#define PIN_STRIP1              PIN_WLED1       // аліас для сумісності
#define PIN_STRIP2              PIN_WLED2       // аліас для сумісності
#define PIN_LOWER_BT_EN         GPIO_NUM_2      // Аварійна кнопка вмикання/вимикання BT нижньої плати (LOWER_BT_EN, hold 3s)
#define PIN_VESC_BT_EN          GPIO_NUM_21     // увімк/вимк BT-модуля VESC (active-high: 1 = enable)
#define PIN_BT_EN               PIN_VESC_BT_EN  // аліас для сумісності
#define PIN_BT_KILL             PIN_VESC_BT_EN  // аліас для сумісності

// --- Запасні виходи (ADC1-придатні: можна повісити аналог) ---
#define PIN_SPARE1              GPIO_NUM_1      // ADC1_CH0
#define PIN_SPARE2              GPIO_NUM_4      // ADC1_CH3

// ============================================================================
// GPS — апаратний UART1 (Rev 1.8)
// ============================================================================
#define GPS_UART_NUM            UART_NUM_1
#define GPS_UART_RX             GPIO_NUM_9      // S3 <- GPS TX (CN8 Pin 4)
#define GPS_UART_TX             GPIO_NUM_10     // S3 -> GPS RX (CN8 Pin 3, для конфігу)
#define GPS_RX                  GPS_UART_RX     // аліас
#define GPS_TX                  GPS_UART_TX     // аліас
#define GPS_UART_BAUD           9600            // типовий NMEA; підбери під свій модуль

// ============================================================================
// SD (бортовий слот, SDMMC) — піни визначені платою.
// Порядок CLK/CMD/D0 ЗВІР з документацією твоєї S3-плати перед увімкненням SD.
// ============================================================================
#define PIN_SD_CLK            GPIO_NUM_39
#define PIN_SD_CMD            GPIO_NUM_38
#define PIN_SD_D0             GPIO_NUM_40

// ============================================================================
// CAN (TWAI) -> SN65HVD230
// За замовчуванням (HW > 1.1, нова плата на велосипеді): TX=17, RX=18.
// Якщо в NVS ("ebt_hw" / "ver") прописано 11 (HW 1.1, стенд на столі): TX=18, RX=17.
// ============================================================================
#define LOWER_CAN_TX            GPIO_NUM_17     // TWAI TX -> SN65HVD230 (Pin 1 D, нова плата)
#define LOWER_CAN_RX            GPIO_NUM_18     // TWAI RX <- SN65HVD230 (Pin 4 R, нова плата)
#define LOWER_CAN_TX_HW11       GPIO_NUM_18     // TWAI TX -> SN65HVD230 (стенд HW 1.1)
#define LOWER_CAN_RX_HW11       GPIO_NUM_17     // TWAI RX <- SN65HVD230 (стенд HW 1.1)
#define LOWER_CAN_BITRATE_KBPS  500             // узгодити з VESC Tool
#define VESC_NODE_ID            91              // твій VESC ID для CAN (узгодити з VESC Tool)

// ============================================================================
// I2C0 — DS3231 RTC, BMI160 IMU, BME280 (Rev 1.4 / перемички SDA/SCL)
// ============================================================================
#define I2C0_PORT               I2C_NUM_0
#define I2C0_SDA                15              // SDA на GPIO15
#define I2C0_SCL                16              // SCL на GPIO16
#define RTC_I2C_PORT            I2C0_PORT
#define RTC_SDA                 I2C0_SDA
#define RTC_SCL                 I2C0_SCL
#define DS3231_ADDR             0x68

//ще для RTC ssss
#define DEFAULT_TZ_OFFSET_MIN  120
#define DEFAULT_TZ_DST_MODE    1        // 0=off, 1=auto (євро-правило), 2=on
// ============================================================================
// ЛЕГАСІ (одноплатна версія) — НЕ використовується на низу.
// Лишено лише для довідки. Кнопки тепер на дисплеї; дисплея на низу немає;
// зв'язок з VESC — по CAN, не UART. Піни цих блоків переюзані вище.
// ============================================================================
#if 0
// --- Старий дисплей (QSPI) ---
#define PIN_LCD_BK_LIGHT        GPIO_NUM_1
#define PIN_LCD_RST             GPIO_NUM_47
#define PIN_LCD_CS              GPIO_NUM_21
#define PIN_LCD_PCLK            GPIO_NUM_48
#define PIN_LCD_DATA0           GPIO_NUM_38
#define PIN_LCD_DATA1           GPIO_NUM_39
#define PIN_LCD_DATA2           GPIO_NUM_40
#define PIN_LCD_DATA3           GPIO_NUM_45
#define PIN_LCD_TE              GPIO_NUM_NC
#define LCD_H_RES               480
#define LCD_V_RES               480

// --- Старий VESC UART (замінено на CAN) ---
#define VESC_UART_NUM           UART_NUM_1
#define VESC_UART_TX            GPIO_NUM_17
#define VESC_UART_RX            GPIO_NUM_18
#define VESC_UART_BAUD          115200
#define VESC_UART_TIMEOUT_MS    100
#define VESC_POLL_INTERVAL_MS   20

// --- Старі кнопки через ADC-драбинку (тепер на дисплеї) ---
#define PIN_BUTTONS_ADC         ADC1_CHANNEL_8  // GPIO9
#define BTN_ADC_MODE_MIN        590
#define BTN_ADC_MODE_MAX        650
#define BTN_ADC_MINUS_MIN       350
#define BTN_ADC_MINUS_MAX       400
#define BTN_ADC_PLUS_MIN        2900
#define BTN_ADC_PLUS_MAX        3200
#define BTN_ADC_NONE_MIN        1500
#endif // ЛЕГАСІ

// --- ПАРАМЕТРИ КНОПОК (тайминги — лишаються, можуть знадобитись) ---
#define BTN_POLL_INTERVAL_MS    50              // Інтервал опитування кнопок
#define BTN_DEBOUNCE_COUNT      2               // Кількість стабільних читань
#define BTN_LONG_PRESS_MS       800             // Поріг довгого натискання
#define BTN_SHUTDOWN_HOLD_MS    2000            // Час утримання для вимкнення

// --- ДАТЧИК ШВИДКОСТІ ---
#define SPEED_PULSES_PER_REV    1               // Кількість магнітів на колесі
#define SPEED_TIMEOUT_US        2000000         // Таймаут (2 сек) - швидкість = 0
#define SPEED_MAX_KMH           150.0f          // Максимальна валідна швидкість

// --- РЕЖИМИ ЇЗДИ ---
#define RIDE_MODE_COUNT         6               // Кількість режимів (N,1,2,3,4,5)
#define RIDE_MODE_DEFAULT       3               // Режим за замовчуванням (MODE_3)

// --- БАТАРЕЯ (дефолти) ---
#define DEFAULT_BATTERY_CELLS   14
#define DEFAULT_CELL_MIN_V      3.0f
#define DEFAULT_CELL_MAX_V      4.2f

// --- МОТОР (дефолти) ---
#define DEFAULT_MOTOR_POLES     88
#define DEFAULT_WHEEL_DIAM_MM   735
#define DEFAULT_GEAR_RATIO   1.0f   // прямий привід; редуктор/ланцюг = передавальне число (мотор/колесо)

// --- NVS ---
#define NVS_NAMESPACE           "storage"
#define NVS_KEY_SETTINGS        "settings"
#define NVS_KEY_STATS           "stats"
#define NVS_AUTOSAVE_INTERVAL   60000000        // Автозбереження кожні 60 сек (мкс)
#define NVS_STOP_SAVE_DELAY     5000000         // Зберегти через 5 сек після зупинки

// --- WATCHDOG ---
#define WDT_TIMEOUT_SEC         10              // Таймаут watchdog (секунди)

// --- UI ---
#define UI_UPDATE_INTERVAL_MS   50              // Інтервал оновлення UI
#define UI_LOG_INTERVAL_MS      5000            // Інтервал логування (5 сек)

// --- SCREENSAVER ---
#define SCREENSAVER_TIMEOUT_MS  60000           // Час до screensaver (1 хв)
#define SCREENSAVER_DIM_LEVEL   10              // Рівень яскравості (0-255)

// ============================================================================
// РЕЖИМИ ЇЗДИ - ДЕФОЛТНІ НАЛАШТУВАННЯ
// Формат: {current_scale, max_duty, erpm_limit, max_speed_display, fw_current, fw_duty_start}
// ============================================================================
#define DEFAULT_MODE_N_CFG      {0.00f, 0.001f, 1.0f,    0.0f,  0.0f, 0.85f}   // Нейтральний
#define DEFAULT_MODE_1_CFG      {0.20f, 0.60f,  0.0f,   15.0f,  0.0f, 0.85f}   // Слабкий
#define DEFAULT_MODE_2_CFG      {0.40f, 0.70f,  0.0f,   25.0f,  0.0f, 0.85f}   // Легкий
#define DEFAULT_MODE_3_CFG      {0.60f, 0.80f,  0.0f,   35.0f,  0.0f, 0.85f}   // Середній
#define DEFAULT_MODE_4_CFG      {0.80f, 0.90f,  0.0f,   45.0f,  0.0f, 0.85f}   // Потужний
#define DEFAULT_MODE_5_CFG      {1.00f, 0.99f,  0.0f,  100.0f, 15.0f, 0.94f}   // Максимум (15A @ 0.94)

#endif // CONFIG_H
