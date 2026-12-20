#pragma once
#include <stdint.h>
#include <stdbool.h>

#define EBT_BLE_SVC_UUID        0xEB70
#define EBT_BLE_CHR_TELEMETRY   0xEB71
#define EBT_BLE_CHR_CONTROL     0xEB72
#define EBT_BLE_CHR_AUTH        0xEB73
#define EBT_BLE_CHR_SETTINGS    0xEB74
#define EBT_BLE_CHR_LOGS        0xEB75

// Auth Protocol Commands & Statuses
#define EBT_BLE_AUTH_CMD_HELLO      0x01   // App -> Lower: [0x01, name_len, name_bytes..., token_8B]
#define EBT_BLE_AUTH_RSP_OK         0x02   // Lower -> App: [0x02, token_8B]
#define EBT_BLE_AUTH_RSP_PIN_REQ    0x03   // Lower -> App: [0x03, timeout_sec]
#define EBT_BLE_AUTH_CMD_SUBMIT_PIN 0x04   // App -> Lower: [0x04, pin_u32 (4B LE)]
#define EBT_BLE_AUTH_RSP_REJ_MOVING 0x05   // Lower -> App: [0x05] (speed > 0)
#define EBT_BLE_AUTH_RSP_BLACKLIST  0x06   // Lower -> App: [0x06] (ignored 5 min)
#define EBT_BLE_AUTH_RSP_PIN_FAIL   0x07   // Lower -> App: [0x07] (wrong pin / timeout)
#define EBT_BLE_AUTH_CMD_UNPAIR     0x08   // App -> Lower: [0x08]

// Log Protocol Commands & Responses (over EBT_BLE_CHR_LOGS)
#define EBT_BLE_LOG_CMD_LIST_REQ     0x01   // App -> Lower: [0x01]
#define EBT_BLE_LOG_RSP_FILE         0x02   // Lower -> App: [0x02, idx_u8, total_u8, size_u32_LE, name_str_null_term]
#define EBT_BLE_LOG_RSP_LIST_END     0x03   // Lower -> App: [0x03, total_u8]
#define EBT_BLE_LOG_CMD_SUMMARY_REQ  0x04   // App -> Lower: [0x04, filename_str_null_term]
#define EBT_BLE_LOG_RSP_SUMMARY      0x05   // Lower -> App: [0x05, BleRideLogSummary]
#define EBT_BLE_LOG_RSP_ERR          0x06   // Lower -> App: [0x06, err_code_u8]

#pragma pack(push, 1)
struct BleTelemetryPacket {
    uint8_t  magic;          // 0xEB
    uint8_t  version;        // 1
    uint16_t seq;            // sequence counter

    // Dynamics & Power
    float    speed_kmh;
    float    voltage_v;
    float    current_a;
    int16_t  power_w;
    int32_t  erpm;
    float    duty;

    // Temps (°C)
    float    temp_mosfet_c;
    float    temp_motor_c;
    float    temp_ambient_c;

    // Battery & Modes
    uint8_t  battery_pct;
    uint8_t  ride_mode;
    uint8_t  fault_code;
    uint8_t  flags;          // bit0: head, bit1: high, bit2: brake, bit3: turnL, bit4: turnR, bit5: horn, bit6: pas, bit7: vesc_online

    // Distance & Time
    float    trip_km;
    float    odo_km;
    uint16_t trip_min;

    // Diagnostic ADC
    uint16_t thr_raw;
    uint16_t brk_raw;
    uint8_t  thr_pct;
    uint8_t  brk_pct;

    // Lower system metrics
    uint8_t  cpu_pct;
    uint16_t heap_free_kb;
    uint16_t can_bus_err;

    // Extended v2 metrics for Android Dash & Stats
    uint8_t  flags2;         // bit0: fw_active, bit1: portal_active, bit2: vesc_bt_active, bit3: env_valid, bit4: lux_valid
    float    pressure_hpa;   // BME280 pressure or 0.0f
    float    ambient_lux;    // VEML7700 lux from display or -1.0f
    uint8_t  humidity_pct;   // BME280 humidity or 0
    uint16_t trip_sec;       // exact ride seconds

    // Extended v3 dual-ENV metrics (appended for backwards compatibility)
    uint8_t  env_src_active; // 0=none, 1=Disp [D], 2=Lower [L], 3=Mean [M]
    uint8_t  env_avail_mask; // bit0=lower_valid, bit1=disp_valid
    int16_t  temp_lwr_x10;   // Lower BME280 temp * 10
    uint16_t press_lwr_x10;  // Lower BME280 pressure * 10 (hPa)
    uint8_t  hum_lwr_pct;    // Lower BME280 humidity %
    int16_t  temp_disp_x10;  // Display BME280 temp * 10
    uint16_t press_disp_x10; // Display BME280 pressure * 10 (hPa)
    uint8_t  hum_disp_pct;   // Display BME280 humidity %

    // Extended v4 RTC + GPS + Wi-Fi STA + Hall BT_BTN (appended for backwards compatibility)
    uint8_t  rtc_hour;       // локальний час (з TZ/DST)
    uint8_t  rtc_min;
    uint8_t  rtc_sec;
    uint8_t  rtc_date;
    uint8_t  rtc_month;      // 0 = RTC недоступний
    uint8_t  rtc_year;       // 26 = 2026
    uint8_t  rtc_dow;        // 1=Пн..7=Нд
    uint8_t  gps_flags;      // EBT_GPS_FLAGS_MAKE(state, sats)
    uint8_t  wifi_sta_flags; // bit0=sta_on, bit1=ip_valid
    uint8_t  wifi_sta_ip[4];
    uint8_t  bt_btn_pressed; // 1 = GPIO2 == LOW (магніт/кнопка)
};

struct BleControlPacket {
    uint8_t cmd;             // 1=SET_MODE, 2=SET_LIGHT, 3=SET_HAZARD, 4=SET_TURN, 5=HORN, 6=RESET_TRIP, 7=POWEROFF, 8=SET_FW
    uint8_t arg1;
    uint8_t arg2;
};

struct BleSettingsPacket {
    uint8_t  magic;             // 0xEB
    uint8_t  version;           // 1
    uint8_t  thr_src;           // 0=Display(CAN), 1=Lower ADC, 2=VESC/Off
    uint8_t  speed_src;         // 1=VESC, 2=Sensor, 3=Hybrid
    uint8_t  vesc_bt;           // 0/1
    uint8_t  lower_bt;          // 0/1
    uint8_t  portal;            // 0/1
    uint8_t  autolight;         // 0/1
    uint8_t  auto_thr_fallback; // 0/1 (Dev mode)
    uint8_t  pas_magnets;       // 4..36
    uint16_t wheel_diam_mm;     // e.g. 2150
    uint8_t  motor_poles;       // e.g. 23
    uint16_t thr_min;
    uint16_t thr_max;
    uint16_t thr_deadband;
    uint16_t brk_min;
    uint16_t brk_max;
    uint16_t brk_deadband;
    uint8_t  calib_active;      // 0/1
    uint8_t  horn_active;       // 0/1
    uint8_t  env_src;           // 0=Auto, 1=Display, 2=Lower, 3=Mean
    uint8_t  wifi_sta;          // 0/1 (Home Wi-Fi STA / Dev mode)
    uint8_t  reverse_enabled;   // 0/1 (дозвіл режиму заднього ходу MODE_R)
    uint8_t  wifi_sta_keep;     // 0/1 (зберігати Wi-Fi STA після ребуту)
};

struct BleRideLogSummary {
    char     filename[24];      // e.g. "20261116_143000.csv\0"
    uint32_t duration_sec;      // total ride seconds
    uint32_t sample_count;      // number of rows
    uint32_t distance_m;        // meters
    uint32_t energy_dwh;        // deci-Wh (Wh * 10)
    uint16_t max_speed_dkmh;    // 0.1 km/h
    uint16_t avg_speed_dkmh;    // 0.1 km/h
    uint16_t max_current_da;    // 0.1 A
    uint16_t max_power_w;       // Watts
    int16_t  max_temp_fet_dc;   // 0.1 °C
    int16_t  max_temp_mot_dc;   // 0.1 °C
    uint16_t min_voltage_dv;    // 0.01 V
    uint16_t max_voltage_dv;    // 0.01 V
};
#pragma pack(pop)

void ble_server_start(void);
bool ble_server_is_connected(void);
void ble_server_set_enabled(bool en);
bool ble_server_is_enabled(void);
void ble_server_handle_pair_resp(uint8_t action);
void ble_server_clear_bonds(void);
void ble_server_notify_settings(void);
