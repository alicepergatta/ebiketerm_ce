#include <stdint.h>
#pragma once
// TWAI-клієнт на екрані: RX даних щитка (0x100..0x10E),
// TX кнопок (0x200) і heartbeat (0x20E). Піни — DISP_CAN_TX/RX у config.h.
void can_link_start(void);
void can_send_std(uint16_t id, const uint8_t d[8]);
void screen_hb_pause(bool pause); // пауза відправки heartbeat на час OTA


// Останні отримані дані для UI (мінімальна модель, заповнюється з CAN):
struct DisplayRxData {
    float speed_kmh;
    unsigned char hour, min, sec;
    float motor_current_a;
    int   power_w;
    float voltage_v;
    unsigned char soc_pct;
    float    t_fet, t_mot;
    float    t_amb;
    uint8_t  humidity;
    float    press_hpa;
    bool     env_valid;
    uint8_t  env_src_active; // 0=none, 1=Disp [D], 2=Lower [L], 3=Mean [M]
    bool     env_frame_seen; // отримано 0x108 (авторитетне джерело env_valid)
    float    duty;
    unsigned char ride_mode;
    unsigned char ind_flags;
    unsigned char fault_code;
    bool  lower_online;     // бачимо LOWER_HB?
    bool  vesc_online;      // прапорець vesc_ok з низу
    bool  portal_on;        // captive portal піднятий на низу
    bool  wifi_sta_on;      // домашній Wi-Fi STA (Dev-режим) активний на низу
    bool  wifi_sta_ip_ok;   // Wi-Fi STA отримав IP від роутера
    bool  wifi_sta_keep;    // Dev: зберігати Wi-Fi STA увімкненим після ребуту
    uint8_t wifi_ip[4];     // IPv4 адреса Lower у домашній мережі
    uint32_t odo_m;
    uint16_t trip_dm;     // ×10 м
    uint16_t trip_min;
    int32_t  erpm;
    bool     lower_ver_valid;
    uint16_t lower_build_num;
    char     lower_build_str[32]; // e.g. "b16 (2026-10-15 07:54)"
    uint16_t lower_thr_raw;       // сирий ADC газу на низу (0..4095)
    uint16_t lower_brk_raw;       // сирий ADC гальма на низу (0..4095)
    uint16_t lower_thr_pm;        // 0..1000
    uint16_t lower_brk_pm;        // 0..1000
    uint16_t wheel_pulses;        // сирі імпульси датчика колеса (16-біт)
    uint16_t pas_pulses;          // сирі імпульси датчика PAS (16-біт)
    float    pas_cadence_rpm;     // каденс PAS (об/хв)
    uint8_t  pas_magnets;         // конфігурація кількості магнітів PAS

    // BT Pairing стан з CAN
    uint32_t bt_pair_pin;
    uint8_t  bt_pair_timeout_s;
    uint8_t  bt_status;           // 0=idle, 1=pairing, 2=paired, 3=failed, 4=disabled
    uint8_t  bt_client_count;
    uint8_t  bt_activity;         // 0=idle, 1=streaming/data transfer
    bool     bt_pair_req_new;
    bool     bt_status_new;
    bool     bt_status_seen;      // отримано хоча б один EBT_ID_BT_STATUS від низу
    char     bt_dev_name[24];

    // Дата з 0x105 (RTC локальний) + стан GPS
    uint8_t  date, month, year, dow;
    uint8_t  gps_state;           // 0=NA, 1=NO_FIX, 2=OK
    uint8_t  gps_sats;
    bool     bt_btn_pressed;      // апаратна кнопка / Холл BT на Lower (GPIO2 == LOW)
    bool     vesc_bt_on;          // реальний стан живлення BT-модуля VESC на Lower (PIN_VESC_BT_EN)
    bool     indic_seen;          // отримано хоча б один EBT_ID_DASH_INDIC від низу
    bool     bb_active;           // Blackbox 25 Гц запис активний на Lower
    uint16_t bb_rem_s;            // залишок часу Blackbox, с (0..600)
};
const DisplayRxData& display_rx(void);
DisplayRxData display_rx_copy(void);
bool can_link_lower_online(void);
void can_send_display_version(void);
void can_send_bt_pair_resp(uint8_t action);