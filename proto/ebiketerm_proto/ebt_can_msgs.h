#pragma once
// ============================================================================
//  ebiketerm — розкладка кадрів + pack/unpack.
//  Big-endian (як у VESC). НЕ використовуй memcpy packed-структур по дроту:
//  S3 (Xtensa) і C6 (RISC-V) — пакуй/розпаковуй цими функціями з обох боків.
// ============================================================================
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "ebt_can_ids.h"
#include "ebt_enums.h"

// ---- байтові помічники (big-endian) ----
static inline void ebt_put_u16(uint8_t *b, int *i, uint16_t v){ b[(*i)++]=(uint8_t)(v>>8); b[(*i)++]=(uint8_t)v; }
static inline void ebt_put_i16(uint8_t *b, int *i, int16_t  v){ ebt_put_u16(b,i,(uint16_t)v); }
static inline void ebt_put_u32(uint8_t *b, int *i, uint32_t v){ b[(*i)++]=(uint8_t)(v>>24); b[(*i)++]=(uint8_t)(v>>16); b[(*i)++]=(uint8_t)(v>>8); b[(*i)++]=(uint8_t)v; }
static inline uint16_t ebt_get_u16(const uint8_t *b, int *i){ uint16_t v=(uint16_t)((b[*i]<<8)|b[*i+1]); *i+=2; return v; }
static inline int16_t  ebt_get_i16(const uint8_t *b, int *i){ return (int16_t)ebt_get_u16(b,i); }
static inline uint32_t ebt_get_u32(const uint8_t *b, int *i){ uint32_t v=((uint32_t)b[*i]<<24)|((uint32_t)b[*i+1]<<16)|((uint32_t)b[*i+2]<<8)|b[*i+3]; *i+=4; return v; }
static inline int16_t  ebt_si16(float v, float scale){
    if (!isfinite(v)) return 0;
    float s = v * scale;
    if (s > 32767.0f) return 32767;
    if (s < -32768.0f) return -32768;
    return (int16_t)lroundf(s);
}

// ---- 0x100 DASH_PRIMARY ----
typedef struct { float speed_kmh; float motor_current_a; int16_t power_w; uint8_t ride_mode; uint8_t flags; } ebt_dash_primary_t;
static inline void ebt_dash_primary_pack(uint8_t b[8], const ebt_dash_primary_t *m){
    int i=0; ebt_put_i16(b,&i, ebt_si16(m->speed_kmh,10.0f));
    ebt_put_i16(b,&i, ebt_si16(m->motor_current_a,10.0f));
    ebt_put_i16(b,&i, m->power_w); b[i++]=m->ride_mode; b[i++]=m->flags;
}
static inline void ebt_dash_primary_unpack(const uint8_t b[8], ebt_dash_primary_t *m){
    int i=0; m->speed_kmh=ebt_get_i16(b,&i)/10.0f; m->motor_current_a=ebt_get_i16(b,&i)/10.0f;
    m->power_w=ebt_get_i16(b,&i); m->ride_mode=b[i++]; m->flags=b[i++];
}

// ---- 0x101 DASH_BATTERY ----
typedef struct { float voltage_v; uint8_t soc_pct; float current_in_a; uint16_t wh_used; uint8_t flags; } ebt_dash_batt_t;
static inline void ebt_dash_batt_pack(uint8_t b[8], const ebt_dash_batt_t *m){
    int i=0; ebt_put_i16(b,&i, ebt_si16(m->voltage_v,100.0f)); b[i++]=m->soc_pct;
    ebt_put_i16(b,&i, ebt_si16(m->current_in_a,10.0f)); ebt_put_u16(b,&i, m->wh_used); b[i++]=m->flags;
}
static inline void ebt_dash_batt_unpack(const uint8_t b[8], ebt_dash_batt_t *m){
    int i=0; m->voltage_v=ebt_get_i16(b,&i)/100.0f; m->soc_pct=b[i++];
    m->current_in_a=ebt_get_i16(b,&i)/10.0f; m->wh_used=ebt_get_u16(b,&i); m->flags=b[i++];
}

// ---- 0x102 DASH_TEMPS ----
typedef struct { float t_fet; float t_mot; float t_amb; uint8_t humidity; uint8_t flags; } ebt_dash_temps_t;
static inline void ebt_dash_temps_pack(uint8_t b[8], const ebt_dash_temps_t *m){
    int i=0; ebt_put_i16(b,&i, ebt_si16(m->t_fet,10.0f)); ebt_put_i16(b,&i, ebt_si16(m->t_mot,10.0f));
    ebt_put_i16(b,&i, ebt_si16(m->t_amb,10.0f)); b[i++]=m->humidity; b[i++]=m->flags;
}
static inline void ebt_dash_temps_unpack(const uint8_t b[8], ebt_dash_temps_t *m){
    int i=0; m->t_fet=ebt_get_i16(b,&i)/10.0f; m->t_mot=ebt_get_i16(b,&i)/10.0f;
    m->t_amb=ebt_get_i16(b,&i)/10.0f; m->humidity=b[i++]; m->flags=b[i++];
}

// ---- 0x103 DASH_TRIP ----
typedef struct { uint32_t odo_m; uint16_t trip_dm; uint16_t trip_min; } ebt_dash_trip_t; // trip_dm = десятки метрів
static inline void ebt_dash_trip_pack(uint8_t b[8], const ebt_dash_trip_t *m){
    int i=0; ebt_put_u32(b,&i, m->odo_m); ebt_put_u16(b,&i, m->trip_dm); ebt_put_u16(b,&i, m->trip_min);
}
static inline void ebt_dash_trip_unpack(const uint8_t b[8], ebt_dash_trip_t *m){
    int i=0; m->odo_m=ebt_get_u32(b,&i); m->trip_dm=ebt_get_u16(b,&i); m->trip_min=ebt_get_u16(b,&i);
}

// RTC + GPS status (byte 7: bits 0..1 = gps_state [0=NA, 1=NO_FIX, 2=OK], bits 2..7 = sats 0..63)
#define EBT_GPS_STATE_NA      0
#define EBT_GPS_STATE_NO_FIX  1
#define EBT_GPS_STATE_OK      2
#define EBT_GPS_STATE_GET(f)  ((uint8_t)((f) & 0x03u))
#define EBT_GPS_SATS_GET(f)   ((uint8_t)(((f) >> 2) & 0x3Fu))
#define EBT_GPS_FLAGS_MAKE(st, sats) ((uint8_t)(((st) & 0x03u) | ((((sats) > 63 ? 63 : (sats)) & 0x3Fu) << 2)))

typedef struct { uint8_t hour, min, sec, date, month, year, dow, gps_flags; } ebt_dash_time_t;
static inline void ebt_dash_time_pack(uint8_t b[8], const ebt_dash_time_t *m){
    b[0]=m->hour; b[1]=m->min; b[2]=m->sec; b[3]=m->date; b[4]=m->month; b[5]=m->year; b[6]=m->dow; b[7]=m->gps_flags;
}
static inline void ebt_dash_time_unpack(const uint8_t b[8], ebt_dash_time_t *m){
    m->hour=b[0]; m->min=b[1]; m->sec=b[2]; m->date=b[3]; m->month=b[4]; m->year=b[5]; m->dow=b[6]; m->gps_flags=b[7];
}

//throttle over CAN (legacy 3-byte permille)
typedef struct { uint16_t permille; uint8_t counter; } ebt_throttle_cmd_t;
static inline void ebt_throttle_pack(uint8_t b[8], const ebt_throttle_cmd_t *m){
    memset(b, 0, 8);
    int i=0; ebt_put_u16(b,&i,m->permille); b[i++]=m->counter;
}
static inline void ebt_throttle_unpack(const uint8_t b[8], ebt_throttle_cmd_t *m){
    int i=0; m->permille=ebt_get_u16(b,&i); m->counter=b[i++];
}

// ---- 0x202 DRIVE_CMD (Об'єднаний контур газу та гальма 12-біт, 8 байт) ----
typedef struct {
    uint16_t throttle_12b; // 0..4095 (повна 12-біт роздільна здатність АЦП)
    uint16_t brake_12b;    // 0..4095 (повна 12-біт роздільна здатність АЦП)
    uint8_t  counter;      // лічильник кадрів (контроль таймаутів)
    uint8_t  flags;        // біти стану: bit 0: brake active, bit 1: uncalibrated
    uint16_t reserved;     // резерв під допоміжний аналог/температуру
} ebt_drive_cmd_t;

static inline void ebt_drive_cmd_pack(uint8_t b[8], const ebt_drive_cmd_t *m){
    int i=0;
    ebt_put_u16(b, &i, m->throttle_12b);
    ebt_put_u16(b, &i, m->brake_12b);
    b[i++] = m->counter;
    b[i++] = m->flags;
    ebt_put_u16(b, &i, m->reserved);
}

static inline void ebt_drive_cmd_unpack(const uint8_t b[8], ebt_drive_cmd_t *m){
    int i=0;
    m->throttle_12b = ebt_get_u16(b, &i);
    m->brake_12b    = ebt_get_u16(b, &i);
    m->counter      = b[i++];
    m->flags        = b[i++];
    m->reserved     = ebt_get_u16(b, &i);
}

// ---- 0x106 DASH_MOTOR ----
typedef struct { int32_t erpm; float duty; uint8_t flags; } ebt_dash_motor_t;
static inline void ebt_dash_motor_pack(uint8_t b[8], const ebt_dash_motor_t *m){
    int i=0; ebt_put_u32(b,&i,(uint32_t)m->erpm); ebt_put_i16(b,&i, ebt_si16(m->duty,1000.0f)); b[i++]=m->flags; b[i++]=0;
}
static inline void ebt_dash_motor_unpack(const uint8_t b[8], ebt_dash_motor_t *m){
    int i=0; m->erpm=(int32_t)ebt_get_u32(b,&i); m->duty=ebt_get_i16(b,&i)/1000.0f; m->flags=b[i++];
}

// ---- 0x104 DASH_INDIC ----
typedef struct {
    uint8_t  ind;
    uint8_t  pas_level;
    uint8_t  fault_code;
    uint8_t  link;
    uint8_t  bb_active;   // b[4]: 0/1 — Blackbox 25 Гц запис активний на Lower
    uint16_t bb_rem_s;    // b[5..6]: залишок часу Blackbox, с (0..600)
} ebt_dash_indic_t;
static inline void ebt_dash_indic_pack(uint8_t b[8], const ebt_dash_indic_t *m){
    b[0]=m->ind; b[1]=m->pas_level; b[2]=m->fault_code; b[3]=m->link;
    b[4]=m->bb_active;
    b[5]=(uint8_t)(m->bb_rem_s & 0xFFu);
    b[6]=(uint8_t)((m->bb_rem_s >> 8) & 0xFFu);
    b[7]=0;
}
static inline void ebt_dash_indic_unpack(const uint8_t b[8], ebt_dash_indic_t *m){
    m->ind=b[0]; m->pas_level=b[1]; m->fault_code=b[2]; m->link=b[3];
    m->bb_active=b[4];
    m->bb_rem_s=(uint16_t)b[5] | ((uint16_t)b[6] << 8);
}

// ---- 0x107 LOWER_VER / 0x207 SCREEN_VER ----
typedef struct {
    uint16_t build_num;
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  min;
} ebt_board_ver_t;

static inline void ebt_board_ver_pack(uint8_t b[8], const ebt_board_ver_t *m){
    int i = 0;
    ebt_put_u16(b, &i, m->build_num);
    ebt_put_u16(b, &i, m->year);
    b[i++] = m->month;
    b[i++] = m->day;
    b[i++] = m->hour;
    b[i++] = m->min;
}

static inline void ebt_board_ver_unpack(const uint8_t b[8], ebt_board_ver_t *m){
    int i = 0;
    m->build_num = ebt_get_u16(b, &i);
    m->year      = ebt_get_u16(b, &i);
    m->month     = b[i++];
    m->day       = b[i++];
    m->hour      = b[i++];
    m->min       = b[i++];
}

// ---- 0x108 DASH_ENV (LOWER -> DISPLAY) & 0x206 DISP_ENV (DISPLAY -> LOWER) ----
#define EBT_ENV_SRC_AUTO     0   // Пріоритет Display, фолбек на Lower
#define EBT_ENV_SRC_DISPLAY  1   // Тільки датчик на дисплеї (кермо)
#define EBT_ENV_SRC_LOWER    2   // Тільки датчик на нижній платі (бокс)
#define EBT_ENV_SRC_MEAN     3   // Середнє арифметичне обох (або єдиний доступний)

#define EBT_ENV_FLAG_VALID   (1u << 0) // Дані валідні (якщо 0 -> NA)
#define EBT_ENV_ACTIVE_NONE  0
#define EBT_ENV_ACTIVE_DISP  1   // [D]
#define EBT_ENV_ACTIVE_LWR   2   // [L]
#define EBT_ENV_ACTIVE_MEAN  3   // [M]
#define EBT_ENV_ACTIVE_GET(f)   (((f) >> 1) & 0x03u)
#define EBT_ENV_ACTIVE_SET(s)   ((uint8_t)((((uint8_t)(s)) & 0x03u) << 1))

typedef struct {
    float   t_amb;
    float   press_hpa;
    uint8_t humidity;
    uint8_t flags;
} ebt_dash_env_t;

static inline void ebt_dash_env_pack(uint8_t b[8], const ebt_dash_env_t *m){
    int i = 0;
    ebt_put_i16(b, &i, ebt_si16(m->t_amb, 10.0f));
    int32_t px10 = (m->press_hpa > 0.0f) ? (int32_t)lroundf(m->press_hpa * 10.0f) : 0;
    if (px10 < 0) px10 = 0;
    if (px10 > 655350) px10 = 655350;
    ebt_put_u16(b, &i, (uint16_t)(px10 / 10));
    b[i++] = m->humidity;
    b[i++] = m->flags;
    b[i++] = (uint8_t)(px10 % 10); // десяті частки гПа (0..9), зворотно сумісно
    b[i++] = 0;
}

static inline void ebt_dash_env_unpack(const uint8_t b[8], ebt_dash_env_t *m){
    int i = 0;
    m->t_amb = ebt_get_i16(b, &i) / 10.0f;
    uint16_t p_int = ebt_get_u16(b, &i);
    m->humidity = b[i++];
    m->flags = b[i++];
    uint8_t p_dec = b[i++];
    m->press_hpa = (float)p_int + ((p_dec <= 9) ? (p_dec * 0.1f) : 0.0f);
}

// ---- 0x109 CALIB_TELE (LOWER -> DISPLAY: телеметрія АЦП низу для калібрування) ----
typedef struct {
    uint16_t thr_raw;  // 0..4095
    uint16_t brk_raw;  // 0..4095
    uint16_t thr_pm;   // 0..1000
    uint16_t brk_pm;   // 0..1000
} ebt_calib_tele_t;

static inline void ebt_calib_tele_pack(uint8_t b[8], const ebt_calib_tele_t *m){
    int i = 0;
    ebt_put_u16(b, &i, m->thr_raw);
    ebt_put_u16(b, &i, m->brk_raw);
    ebt_put_u16(b, &i, m->thr_pm);
    ebt_put_u16(b, &i, m->brk_pm);
}

static inline void ebt_calib_tele_unpack(const uint8_t b[8], ebt_calib_tele_t *m){
    int i = 0;
    m->thr_raw = ebt_get_u16(b, &i);
    m->brk_raw = ebt_get_u16(b, &i);
    m->thr_pm  = ebt_get_u16(b, &i);
    m->brk_pm  = ebt_get_u16(b, &i);
}

// ---- 0x10A PULSE_TELE (LOWER -> DISPLAY) ----
typedef struct {
    uint16_t wheel_pulses;    // сирі імпульси колеса (16-біт)
    uint16_t pas_pulses;      // сирі імпульси PAS (16-біт)
    uint16_t pas_cadence_x10; // каденс PAS * 10
    uint8_t  pas_active;      // 1=pedaling, 0=stopped
    uint8_t  pas_magnets;     // збережена кількість магнітів
} ebt_pulse_tele_t;

static inline void ebt_pulse_tele_pack(uint8_t b[8], const ebt_pulse_tele_t *m){
    int i = 0;
    ebt_put_u16(b, &i, m->wheel_pulses);
    ebt_put_u16(b, &i, m->pas_pulses);
    ebt_put_u16(b, &i, m->pas_cadence_x10);
    b[i++] = m->pas_active;
    b[i++] = m->pas_magnets;
}

static inline void ebt_pulse_tele_unpack(const uint8_t b[8], ebt_pulse_tele_t *m){
    int i = 0;
    m->wheel_pulses = ebt_get_u16(b, &i);
    m->pas_pulses = ebt_get_u16(b, &i);
    m->pas_cadence_x10 = ebt_get_u16(b, &i);
    m->pas_active = b[i++];
    m->pas_magnets = b[i++];
}

// ---- 0x10E LOWER_HB ----
typedef struct { uint8_t counter; uint16_t uptime_s; uint8_t state; uint8_t flags; uint8_t fw_ver; uint8_t proto_ver; } ebt_lower_hb_t;
static inline void ebt_lower_hb_pack(uint8_t b[8], const ebt_lower_hb_t *m){
    int i=0; b[i++]=m->counter; ebt_put_u16(b,&i,m->uptime_s); b[i++]=m->state;
    b[i++]=m->flags; b[i++]=m->fw_ver; b[i++]=m->proto_ver; b[i++]=0;
}
static inline void ebt_lower_hb_unpack(const uint8_t b[8], ebt_lower_hb_t *m){
    int i=0; m->counter=b[i++]; m->uptime_s=ebt_get_u16(b,&i); m->state=b[i++];
    m->flags=b[i++]; m->fw_ver=b[i++]; m->proto_ver=b[i++];
}

// ---- 0x200 BTN_EVENT ----
typedef struct { uint8_t button_id; uint8_t event; uint8_t counter; } ebt_btn_evt_t;
static inline void ebt_btn_evt_pack(uint8_t b[8], const ebt_btn_evt_t *m){ memset(b,0,8); b[0]=m->button_id; b[1]=m->event; b[2]=m->counter; }
static inline void ebt_btn_evt_unpack(const uint8_t b[8], ebt_btn_evt_t *m){ m->button_id=b[0]; m->event=b[1]; m->counter=b[2]; }

// ---- 0x201 USER_CMD ----
typedef struct { uint8_t cmd_id; uint8_t arg; uint8_t counter; } ebt_user_cmd_msg_t;
static inline void ebt_user_cmd_pack(uint8_t b[8], const ebt_user_cmd_msg_t *m){ memset(b,0,8); b[0]=m->cmd_id; b[1]=m->arg; b[2]=m->counter; }
static inline void ebt_user_cmd_unpack(const uint8_t b[8], ebt_user_cmd_msg_t *m){ m->cmd_id=b[0]; m->arg=b[1]; m->counter=b[2]; }

// ---- 0x203 SETTINGS_WR (DISPLAY -> LOWER): key-value налаштування ----
#define EBT_SET_THR_SRC    1   // val: 0=display, 1=main(локальний ADC низу), 2=off
#define EBT_SET_VESC_BT    2   // val: 0/1  (GPIO PIN_BT_KILL)
#define EBT_SET_AUTOLIGHT  3   // val: 0/1                       — TODO
#define EBT_SET_PORTAL     4   // val: 0/1  captive portal на низу (WiFi AP)
#define EBT_SET_BRAKE_SIG  5   // val: 0/1  примусово ввімкнути стоп-сигнал (тест GPIO
                               //           без підключеної гальмівної ручки); OR з гальмом
#define EBT_SET_TURN       6   // val: 0=off, 1=left, 2=right, 3=both (аварійка).
                               // Дисплей шле лише НАМІР; блимає низ сам (turn_blink_task),
                               // щоб поворотники не гасли разом із дисплеєм.
#define EBT_SET_SPEED_SRC  7   // val: 1=VESC (ERPM), 2=Sensor (GPIO14), 3=Hybrid (VESC+Sensor)
#define EBT_SET_PAS_PULSES_PER_REV 8 // val: 4..36 магнітів на диску PAS

// Калібрування газу та гальма для локального АЦП на НИЗУ (LOWER):
#define EBT_SET_LOWER_THR_MIN    10  // val: raw min (0..4095)
#define EBT_SET_LOWER_THR_MAX    11  // val: raw max (0..4095)
#define EBT_SET_LOWER_THR_DB     12  // val: deadband (0..1000)
#define EBT_SET_LOWER_BRK_MIN    13  // val: raw min (0..4095)
#define EBT_SET_LOWER_BRK_MAX    14  // val: raw max (0..4095)
#define EBT_SET_LOWER_BRK_DB     15  // val: deadband (0..1000)
#define EBT_SET_LOWER_CALIB_SAVE 16  // val: 1 -> зберегти у NVS низу
#define EBT_SET_CALIB_ACTIVE     17  // val: 1=active, 0=inactive (примусова заборона тяги та перехід у MODE_N)
#define EBT_SET_LOWER_BT         18  // val: 0/1  (BLE на нижній платі: 0=off, 1=on)
#define EBT_SET_AUTO_THR_FALLBACK 19 // val: 0/1  (Dev: автоперехід джерела газу на Lower ADC при зникненні CAN)
#define EBT_SET_WHEEL_DIAM_MM    20  // val: діаметр колеса в мм (200..1000, дефолт 735 для 29")
#define EBT_SET_MOTOR_POLES      21  // val: повна кількість полюсів мотора (2..200, дефолт 88)
#define EBT_SET_ENV_SRC          22  // val: 0=Auto, 1=Display, 2=Lower, 3=Mean (джерело BME280)
#define EBT_SET_WIFI_STA         23  // val: 0/1 (Dev: підключення Lower до домашнього Wi-Fi STA + TCP-дебаг)
#define EBT_SET_RTC_EPOCH        24  // val: uint32_t Unix UTC seconds (BLE синхронізація RTC з телефона)
#define EBT_SET_WIFI_STA_KEEP    25  // val: 0/1 (Dev: зберігати Wi-Fi STA увімкненим після ребуту)
#define EBT_SET_REVERSE_EN       26  // val: 0/1 (дозвіл режиму заднього ходу MODE_R)
#define EBT_SET_BLACKBOX_REC     27  // val: 0=STOP, 1..600=START Blackbox запис (секунди, макс 10 хв)

typedef struct { uint8_t key; uint32_t val; } ebt_settings_wr_t;
static inline void ebt_settings_wr_pack(uint8_t b[8], const ebt_settings_wr_t *m){
    memset(b, 0, 8);
    int i=0; b[i++]=m->key; ebt_put_u32(b,&i,m->val);
}
static inline void ebt_settings_wr_unpack(const uint8_t b[8], ebt_settings_wr_t *m){
    int i=0; m->key=b[i++]; m->val=ebt_get_u32(b,&i);
}

// ---- 0x20E SCREEN_HB ----
// uptime_s: повні 32 біти (до 136 років!): low16 у байтах 1..2, high16 у байтах 6..7 (100% сумісно зі старими прошивками!)
typedef struct { uint8_t counter; uint32_t uptime_s; uint8_t state; uint8_t brightness; uint8_t reset_reason; } ebt_screen_hb_t;
static inline void ebt_screen_hb_pack(uint8_t b[8], const ebt_screen_hb_t *m){
    int i=0; b[i++]=m->counter; ebt_put_u16(b,&i,(uint16_t)(m->uptime_s & 0xFFFFu));
    b[i++]=m->state; b[i++]=m->brightness; b[i++]=m->reset_reason;
    ebt_put_u16(b,&i,(uint16_t)((m->uptime_s >> 16) & 0xFFFFu));
}
static inline void ebt_screen_hb_unpack(const uint8_t b[8], ebt_screen_hb_t *m){
    int i=0; m->counter=b[i++]; uint16_t lo=ebt_get_u16(b,&i);
    m->state=b[i++]; m->brightness=b[i++]; m->reset_reason=b[i++];
    uint16_t hi=ebt_get_u16(b,&i);
    m->uptime_s = ((uint32_t)hi << 16) | (uint32_t)lo;
}

// ---- 0x010 PAS_CMD (LOWER -> Lisp) ----
typedef struct { uint8_t flags; uint8_t level; uint8_t mode; float max_speed_kmh; } ebt_pas_cmd_t; // flags b0=pas_en b1=walk
static inline void ebt_pas_cmd_pack(uint8_t b[8], const ebt_pas_cmd_t *m){
    memset(b, 0, 8);
    int i=0; b[i++]=m->flags; b[i++]=m->level; b[i++]=m->mode; ebt_put_i16(b,&i, ebt_si16(m->max_speed_kmh,10.0f));
}
static inline void ebt_pas_cmd_unpack(const uint8_t b[8], ebt_pas_cmd_t *m){
    int i=0; m->flags=b[i++]; m->level=b[i++]; m->mode=b[i++]; m->max_speed_kmh=ebt_get_i16(b,&i)/10.0f;
}

// ---- 0x040 PAS_TELE (Lisp -> LOWER) ----
typedef struct { float cadence_rpm; uint8_t direction; uint8_t flags; float i_applied_a; } ebt_pas_tele_t;
static inline void ebt_pas_tele_pack(uint8_t b[8], const ebt_pas_tele_t *m){
    memset(b, 0, 8);
    int i=0; ebt_put_i16(b,&i, ebt_si16(m->cadence_rpm,10.0f)); b[i++]=m->direction; b[i++]=m->flags;
    ebt_put_i16(b,&i, ebt_si16(m->i_applied_a,10.0f));
}
static inline void ebt_pas_tele_unpack(const uint8_t b[8], ebt_pas_tele_t *m){
    int i=0; m->cadence_rpm=ebt_get_i16(b,&i)/10.0f; m->direction=b[i++]; m->flags=b[i++]; m->i_applied_a=ebt_get_i16(b,&i)/10.0f;
}

// ---- OTA helpers and messages ----
#define EBT_OTA_CHUNK_DATA_SIZE   7
#define EBT_OTA_CHUNKS_PER_BLOCK  32
#define EBT_OTA_BLOCK_SIZE        (EBT_OTA_CHUNK_DATA_SIZE * EBT_OTA_CHUNKS_PER_BLOCK) // 224 байти

static inline uint16_t ebt_crc16(const uint8_t *buf, int len) {
    uint16_t crc = 0;
    for (int i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i] << 8;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

// ---- 0x1E0 OTA_CMD (LOWER -> DISPLAY) ----
typedef struct {
    uint8_t  cmd;         // ebt_ota_cmd_t
    uint32_t arg_u32;     // total_size або crc32
    uint16_t arg_u16_a;   // block_idx або total_blocks
    uint16_t arg_u16_b;   // block_len або crc16
} ebt_ota_cmd_msg_t;

static inline void ebt_ota_cmd_pack(uint8_t b[8], const ebt_ota_cmd_msg_t *m) {
    int i = 0;
    b[i++] = m->cmd;
    if (m->cmd == EBT_OTA_CMD_START) {
        ebt_put_u32(b, &i, m->arg_u32);    // total_size
        ebt_put_u16(b, &i, m->arg_u16_a);  // total_blocks
        b[i++] = 0;
    } else if (m->cmd == EBT_OTA_CMD_BLOCK_COMMIT) {
        ebt_put_u16(b, &i, m->arg_u16_a);  // block_idx
        ebt_put_u16(b, &i, m->arg_u16_b);  // block_len
        ebt_put_u16(b, &i, (uint16_t)m->arg_u32); // crc16
        b[i++] = 0;
    } else if (m->cmd == EBT_OTA_CMD_END) {
        ebt_put_u32(b, &i, m->arg_u32);    // total_crc32
        b[i++] = 0; b[i++] = 0; b[i++] = 0;
    } else if (m->cmd == EBT_OTA_CMD_ENTER_MODE) {
        // b[1] = 1/0 (зворотна сумісність зі старими дисплеями), b[2..5] = повний uint32_t total_size
        b[i++] = (m->arg_u32 > 0) ? 1 : 0;
        ebt_put_u32(b, &i, m->arg_u32);
        while (i < 8) b[i++] = 0;
    } else {
        b[i++] = (uint8_t)m->arg_u32;      // abort reason
        while (i < 8) b[i++] = 0;
    }
}

static inline void ebt_ota_cmd_unpack(const uint8_t b[8], ebt_ota_cmd_msg_t *m) {
    int i = 0;
    m->cmd = b[i++];
    if (m->cmd == EBT_OTA_CMD_START) {
        m->arg_u32   = ebt_get_u32(b, &i);
        m->arg_u16_a = ebt_get_u16(b, &i);
        m->arg_u16_b = 0;
    } else if (m->cmd == EBT_OTA_CMD_BLOCK_COMMIT) {
        m->arg_u16_a = ebt_get_u16(b, &i); // block_idx
        m->arg_u16_b = ebt_get_u16(b, &i); // block_len
        m->arg_u32   = ebt_get_u16(b, &i); // crc16
    } else if (m->cmd == EBT_OTA_CMD_END) {
        m->arg_u32   = ebt_get_u32(b, &i);
        m->arg_u16_a = 0; m->arg_u16_b = 0;
    } else if (m->cmd == EBT_OTA_CMD_ENTER_MODE) {
        uint8_t flag = b[i++];
        uint32_t sz  = ebt_get_u32(b, &i);
        m->arg_u32   = (sz != 0) ? sz : (uint32_t)flag;
        m->arg_u16_a = 0; m->arg_u16_b = 0;
    } else {
        m->arg_u32 = b[i++];
        m->arg_u16_a = 0; m->arg_u16_b = 0;
    }
}

// ---- 0x2E0 OTA_ACK (DISPLAY -> LOWER) ----
typedef struct {
    uint8_t  status;      // ebt_ota_ack_t
    uint16_t block_idx;
    uint8_t  progress_pct; // 0..100%
    uint32_t info;        // error_code або bytes_written
} ebt_ota_ack_msg_t;

static inline void ebt_ota_ack_pack(uint8_t b[8], const ebt_ota_ack_msg_t *m) {
    int i = 0;
    b[i++] = m->status;
    ebt_put_u16(b, &i, m->block_idx);
    b[i++] = m->progress_pct;
    ebt_put_u32(b, &i, m->info);
}

static inline void ebt_ota_ack_unpack(const uint8_t b[8], ebt_ota_ack_msg_t *m) {
    int i = 0;
    m->status       = b[i++];
    m->block_idx    = ebt_get_u16(b, &i);
    m->progress_pct = b[i++];
    m->info         = ebt_get_u32(b, &i);
}

// ---- 0x205 DISP_SENSORS (DISPLAY -> LOWER) ----
typedef struct {
    float lux;             // освітленість у люксах (0.0 .. 120000.0)
    uint16_t raw_als;      // сирий відлік ALS
    uint16_t raw_white;    // сирий відлік White
} ebt_disp_sensors_t;

static inline void ebt_disp_sensors_pack(uint8_t b[8], const ebt_disp_sensors_t *m) {
    int i = 0;
    uint32_t lux_u32 = (uint32_t)lroundf(fmaxf(0.0f, m->lux) * 10.0f);
    ebt_put_u32(b, &i, lux_u32);
    ebt_put_u16(b, &i, m->raw_als);
    ebt_put_u16(b, &i, m->raw_white);
}

static inline void ebt_disp_sensors_unpack(const uint8_t b[8], ebt_disp_sensors_t *m) {
    int i = 0;
    m->lux = ebt_get_u32(b, &i) / 10.0f;
    m->raw_als = ebt_get_u16(b, &i);
    m->raw_white = ebt_get_u16(b, &i);
}

// ---- 0x120 BT_PAIR_REQ (LOWER -> DISPLAY) ----
typedef struct {
    uint32_t pin;          // 6-значний PIN (напр. 849201)
    uint8_t  timeout_s;    // таймаут у секундах (зазв. 60)
    uint8_t  flags;        // біти стану
} ebt_bt_pair_req_t;

static inline void ebt_bt_pair_req_pack(uint8_t b[8], const ebt_bt_pair_req_t *m) {
    int i = 0;
    ebt_put_u32(b, &i, m->pin);
    b[i++] = m->timeout_s;
    b[i++] = m->flags;
    b[i++] = 0;
    b[i++] = 0;
}

static inline void ebt_bt_pair_req_unpack(const uint8_t b[8], ebt_bt_pair_req_t *m) {
    int i = 0;
    m->pin = ebt_get_u32(b, &i);
    m->timeout_s = b[i++];
    m->flags = b[i++];
}

// ---- 0x121 BT_DEV_NAME (LOWER -> DISPLAY) ----
typedef struct {
    char name[8];          // назва пристрою (до 8 символів UTF-8)
} ebt_bt_dev_name_t;

static inline void ebt_bt_dev_name_pack(uint8_t b[8], const ebt_bt_dev_name_t *m) {
    memcpy(b, m->name, 8);
}

static inline void ebt_bt_dev_name_unpack(const uint8_t b[8], ebt_bt_dev_name_t *m) {
    memcpy(m->name, b, 8);
}

// ---- 0x122 BT_STATUS (LOWER -> DISPLAY) ----
// 0=Idle, 1=PairingActive, 2=PairedSuccess, 3=FailedOrTimeout, 4=Disabled
// activity: 0=Idle, 1=Streaming/DataTransfer
typedef struct {
    uint8_t state;
    uint8_t client_count;
    uint8_t activity;
} ebt_bt_status_t;

static inline void ebt_bt_status_pack(uint8_t b[8], const ebt_bt_status_t *m) {
    memset(b, 0, 8);
    b[0] = m->state;
    b[1] = m->client_count;
    b[2] = m->activity;
}

static inline void ebt_bt_status_unpack(const uint8_t b[8], ebt_bt_status_t *m) {
    m->state = b[0];
    m->client_count = b[1];
    m->activity = b[2];
}

// ---- 0x220 BT_PAIR_RESP (DISPLAY -> LOWER) ----
// action: 0=Dismiss/Cancel, 1=Ignore 5 min, 2=Disable BT
typedef struct {
    uint8_t action;
} ebt_bt_pair_resp_t;

static inline void ebt_bt_pair_resp_pack(uint8_t b[8], const ebt_bt_pair_resp_t *m) {
    memset(b, 0, 8);
    b[0] = m->action;
}

static inline void ebt_bt_pair_resp_unpack(const uint8_t b[8], ebt_bt_pair_resp_t *m) {
    m->action = b[0];
}

// ---- 0x10B WIFI_IP (LOWER -> DISPLAY) ----
// state: 0=OFF, 1=Connecting, 2=Connected (IP valid)
typedef struct {
    uint8_t ip[4];
    uint8_t state;
} ebt_wifi_ip_t;

static inline void ebt_wifi_ip_pack(uint8_t b[8], const ebt_wifi_ip_t *m) {
    memset(b, 0, 8);
    b[0] = m->ip[0]; b[1] = m->ip[1]; b[2] = m->ip[2]; b[3] = m->ip[3];
    b[4] = m->state;
}

static inline void ebt_wifi_ip_unpack(const uint8_t b[8], ebt_wifi_ip_t *m) {
    m->ip[0] = b[0]; m->ip[1] = b[1]; m->ip[2] = b[2]; m->ip[3] = b[3];
    m->state = b[4];
}

// ============================================================================
//  T-Box (0x300..0x3FF) та BMS / AUX (0x400..0x4FF) — опціональні CAN-вузли
// ============================================================================

// ---- 0x300 TBOX_NAV_POS (T-BOX -> BUS) ----
typedef struct {
    int32_t lat_e7; // широта * 1e7
    int32_t lon_e7; // довгота * 1e7
} ebt_tbox_nav_pos_t;

static inline void ebt_tbox_nav_pos_pack(uint8_t b[8], const ebt_tbox_nav_pos_t *m) {
    int i = 0;
    ebt_put_u32(b, &i, (uint32_t)m->lat_e7);
    ebt_put_u32(b, &i, (uint32_t)m->lon_e7);
}
static inline void ebt_tbox_nav_pos_unpack(const uint8_t b[8], ebt_tbox_nav_pos_t *m) {
    int i = 0;
    m->lat_e7 = (int32_t)ebt_get_u32(b, &i);
    m->lon_e7 = (int32_t)ebt_get_u32(b, &i);
}

// ---- 0x301 TBOX_NAV_META (T-BOX -> BUS) ----
typedef struct {
    uint32_t utc_epoch; // Unix UTC seconds
    uint8_t  hdop_x10;  // HDOP * 10
    uint8_t  sats;
    uint8_t  fix_src;   // ebt_nav_src_t
    uint8_t  flags;     // EBT_NAV_FLAG_*
} ebt_tbox_nav_meta_t;

static inline void ebt_tbox_nav_meta_pack(uint8_t b[8], const ebt_tbox_nav_meta_t *m) {
    int i = 0;
    ebt_put_u32(b, &i, m->utc_epoch);
    b[i++] = m->hdop_x10;
    b[i++] = m->sats;
    b[i++] = m->fix_src;
    b[i++] = m->flags;
}
static inline void ebt_tbox_nav_meta_unpack(const uint8_t b[8], ebt_tbox_nav_meta_t *m) {
    int i = 0;
    m->utc_epoch = ebt_get_u32(b, &i);
    m->hdop_x10  = b[i++];
    m->sats      = b[i++];
    m->fix_src   = b[i++];
    m->flags     = b[i++];
}

// ---- 0x302 TBOX_CMD (T-BOX -> LOWER) ----
typedef struct {
    uint8_t  cmd_id;    // ebt_tbox_cmd_id_t
    uint8_t  arg;
    uint8_t  seq;
    uint32_t auth_tag;  // 0 у CE або 32-бітний сесійний тег у BE
    uint8_t  flags;
} ebt_tbox_cmd_t;

static inline void ebt_tbox_cmd_pack(uint8_t b[8], const ebt_tbox_cmd_t *m) {
    int i = 0;
    b[i++] = m->cmd_id;
    b[i++] = m->arg;
    b[i++] = m->seq;
    ebt_put_u32(b, &i, m->auth_tag);
    b[i++] = m->flags;
}
static inline void ebt_tbox_cmd_unpack(const uint8_t b[8], ebt_tbox_cmd_t *m) {
    int i = 0;
    m->cmd_id   = b[i++];
    m->arg      = b[i++];
    m->seq      = b[i++];
    m->auth_tag = ebt_get_u32(b, &i);
    m->flags    = b[i++];
}

// ---- 0x303 TBOX_POLICY (T-BOX -> LOWER/DISPLAY) ----
typedef struct {
    uint8_t  max_speed_kmh;   // 0 = без додаткового ліміту
    uint8_t  max_current_pct; // 0 = без додаткового ліміту (1..100%)
    uint8_t  max_mode;        // 0..5 (5 = усі режими)
    uint8_t  lock_mask;       // EBT_POL_LOCK_*
    uint16_t profile_id;
    uint8_t  policy_ver;
    uint8_t  flags;           // EBT_POL_FLAG_*
} ebt_tbox_policy_t;

static inline void ebt_tbox_policy_pack(uint8_t b[8], const ebt_tbox_policy_t *m) {
    int i = 0;
    b[i++] = m->max_speed_kmh;
    b[i++] = m->max_current_pct;
    b[i++] = m->max_mode;
    b[i++] = m->lock_mask;
    ebt_put_u16(b, &i, m->profile_id);
    b[i++] = m->policy_ver;
    b[i++] = m->flags;
}
static inline void ebt_tbox_policy_unpack(const uint8_t b[8], ebt_tbox_policy_t *m) {
    int i = 0;
    m->max_speed_kmh   = b[i++];
    m->max_current_pct = b[i++];
    m->max_mode        = b[i++];
    m->lock_mask       = b[i++];
    m->profile_id      = ebt_get_u16(b, &i);
    m->policy_ver      = b[i++];
    m->flags           = b[i++];
}

// ---- 0x30E TBOX_HB (T-BOX -> BUS) ----
typedef struct {
    uint8_t counter;
    uint8_t rssi_abs_dbm; // напр. 85 => -85 dBm
    uint8_t net_state;    // 0=OFF, 1=SEARCH, 2=LTE, 3=CLOUD_OK
    uint8_t batt_pct;     // заряд резервної АКБ T-Box (0..100%)
    uint8_t alarm_state;  // 0=DISARMED, 1=ARMED, 2=TRIGGERED
    uint8_t fw_ver;
    uint8_t flags;        // EBT_TBOX_FLAG_*
} ebt_tbox_hb_t;

static inline void ebt_tbox_hb_pack(uint8_t b[8], const ebt_tbox_hb_t *m) {
    memset(b, 0, 8);
    b[0] = m->counter;
    b[1] = m->rssi_abs_dbm;
    b[2] = m->net_state;
    b[3] = m->batt_pct;
    b[4] = m->alarm_state;
    b[5] = m->fw_ver;
    b[6] = m->flags;
}
static inline void ebt_tbox_hb_unpack(const uint8_t b[8], ebt_tbox_hb_t *m) {
    m->counter      = b[0];
    m->rssi_abs_dbm = b[1];
    m->net_state    = b[2];
    m->batt_pct     = b[3];
    m->alarm_state  = b[4];
    m->fw_ver       = b[5];
    m->flags        = b[6];
}

// ---- 0x380 LOWER_EVENT (LOWER -> T-BOX) ----
typedef struct {
    uint8_t  event_id; // ebt_lower_event_id_t
    uint8_t  severity; // 0=INFO, 1=WARN, 2=CRIT
    uint8_t  seq;
    uint32_t arg_u32;
    uint8_t  flags;
} ebt_lower_event_t;

static inline void ebt_lower_event_pack(uint8_t b[8], const ebt_lower_event_t *m) {
    int i = 0;
    b[i++] = m->event_id;
    b[i++] = m->severity;
    b[i++] = m->seq;
    ebt_put_u32(b, &i, m->arg_u32);
    b[i++] = m->flags;
}
static inline void ebt_lower_event_unpack(const uint8_t b[8], ebt_lower_event_t *m) {
    int i = 0;
    m->event_id = b[i++];
    m->severity = b[i++];
    m->seq      = b[i++];
    m->arg_u32  = ebt_get_u32(b, &i);
    m->flags    = b[i++];
}

// ---- 0x381 POLICY_ACK (LOWER -> T-BOX) ----
typedef struct {
    uint16_t profile_id;
    uint8_t  policy_ver;
    uint8_t  drive_gate; // 0=ALLOW, 1=LIMP_HOME, 2=LOCKED
    uint8_t  lock_mask;
    uint8_t  edition_id; // 0=CE, 1=BE
    uint8_t  flags;
} ebt_policy_ack_t;

static inline void ebt_policy_ack_pack(uint8_t b[8], const ebt_policy_ack_t *m) {
    memset(b, 0, 8);
    int i = 0;
    ebt_put_u16(b, &i, m->profile_id);
    b[i++] = m->policy_ver;
    b[i++] = m->drive_gate;
    b[i++] = m->lock_mask;
    b[i++] = m->edition_id;
    b[i++] = m->flags;
}
static inline void ebt_policy_ack_unpack(const uint8_t b[8], ebt_policy_ack_t *m) {
    int i = 0;
    m->profile_id = ebt_get_u16(b, &i);
    m->policy_ver = b[i++];
    m->drive_gate = b[i++];
    m->lock_mask  = b[i++];
    m->edition_id = b[i++];
    m->flags      = b[i++];
}

// ---- 0x410 AUX_SERVO_CMD (MASTER -> AUX) ----
typedef struct {
    int16_t steer_pm; // -1000..+1000 (0 = центр)
    int16_t aux1_pm;  // -1000..+1000 (додатковий канал)
    uint8_t flags;    // bit0=enable
    uint8_t counter;
} ebt_aux_servo_cmd_t;

static inline void ebt_aux_servo_cmd_pack(uint8_t b[8], const ebt_aux_servo_cmd_t *m) {
    memset(b, 0, 8);
    int i = 0;
    ebt_put_i16(b, &i, m->steer_pm);
    ebt_put_i16(b, &i, m->aux1_pm);
    b[i++] = m->flags;
    b[i++] = m->counter;
}
static inline void ebt_aux_servo_cmd_unpack(const uint8_t b[8], ebt_aux_servo_cmd_t *m) {
    int i = 0;
    m->steer_pm = ebt_get_i16(b, &i);
    m->aux1_pm  = ebt_get_i16(b, &i);
    m->flags    = b[i++];
    m->counter  = b[i++];
}

// ============================================================================
//  Скріншот дисплея по CAN (RLE RGB565) + дистанційні кнопки/mock (0x1E2/0x2E1/0x2E2)
// ============================================================================
#define EBT_SNAP_CHUNK_DATA_SIZE   7
#define EBT_SNAP_CHUNKS_PER_BLOCK  32
#define EBT_SNAP_BLOCK_SIZE        (EBT_SNAP_CHUNK_DATA_SIZE * EBT_SNAP_CHUNKS_PER_BLOCK) // 224 байти

// ---- 0x1E2 SNAP_CMD (LOWER -> DISPLAY) ----
typedef struct {
    uint8_t  cmd;       // ebt_snap_cmd_t
    uint8_t  a;         // flags / btn_id / rcmd_flags
    uint8_t  b;         // btn_event
    uint16_t block_idx; // для BLOCK_ACK / BLOCK_NACK
    uint8_t  text[6];   // для REMOTE_CMD (до 6 байт ASCII, не обов'язково NUL-terminated)
} ebt_snap_cmd_msg_t;

static inline void ebt_snap_cmd_pack(uint8_t out[8], const ebt_snap_cmd_msg_t *m) {
    memset(out, 0, 8);
    out[0] = m->cmd;
    if (m->cmd == EBT_SNAP_CMD_BLOCK_ACK || m->cmd == EBT_SNAP_CMD_BLOCK_NACK) {
        int i = 1;
        ebt_put_u16(out, &i, m->block_idx);
    } else if (m->cmd == EBT_SNAP_CMD_REMOTE_BTN) {
        out[1] = m->a;
        out[2] = m->b;
    } else if (m->cmd == EBT_SNAP_CMD_REMOTE_CMD) {
        out[1] = m->a;
        memcpy(&out[2], m->text, 6);
    } else {
        out[1] = m->a;
    }
}

static inline void ebt_snap_cmd_unpack(const uint8_t in[8], ebt_snap_cmd_msg_t *m) {
    memset(m, 0, sizeof(*m));
    m->cmd = in[0];
    if (m->cmd == EBT_SNAP_CMD_BLOCK_ACK || m->cmd == EBT_SNAP_CMD_BLOCK_NACK) {
        int i = 1;
        m->block_idx = ebt_get_u16(in, &i);
    } else if (m->cmd == EBT_SNAP_CMD_REMOTE_BTN) {
        m->a = in[1];
        m->b = in[2];
    } else if (m->cmd == EBT_SNAP_CMD_REMOTE_CMD) {
        m->a = in[1];
        memcpy(m->text, &in[2], 6);
    } else {
        m->a = in[1];
    }
}

// ---- 0x2E1 SNAP_META (DISPLAY -> LOWER) ----
typedef struct {
    uint8_t  type;      // ebt_snap_meta_t
    uint16_t u16_a;     // BEGIN: width  | COMMIT: block_idx | END: total_blocks | ERR: err_code
    uint16_t u16_b;     // BEGIN: height | COMMIT: block_len
    uint16_t u16_c;     // BEGIN: fmt    | COMMIT: crc16
    uint32_t u32_a;     // END: total_rle_bytes
} ebt_snap_meta_msg_t;

static inline void ebt_snap_meta_pack(uint8_t out[8], const ebt_snap_meta_msg_t *m) {
    memset(out, 0, 8);
    int i = 0;
    out[i++] = m->type;
    if (m->type == EBT_SNAP_META_BEGIN) {
        ebt_put_u16(out, &i, m->u16_a); // width
        ebt_put_u16(out, &i, m->u16_b); // height
        out[i++] = (uint8_t)m->u16_c;   // fmt
    } else if (m->type == EBT_SNAP_META_BLOCK_COMMIT) {
        ebt_put_u16(out, &i, m->u16_a); // block_idx
        ebt_put_u16(out, &i, m->u16_b); // block_len
        ebt_put_u16(out, &i, m->u16_c); // crc16
    } else if (m->type == EBT_SNAP_META_END) {
        ebt_put_u32(out, &i, m->u32_a); // total_rle_bytes
        ebt_put_u16(out, &i, m->u16_a); // total_blocks
    } else {
        out[i++] = (uint8_t)m->u16_a;   // err_code
    }
}

static inline void ebt_snap_meta_unpack(const uint8_t in[8], ebt_snap_meta_msg_t *m) {
    memset(m, 0, sizeof(*m));
    int i = 0;
    m->type = in[i++];
    if (m->type == EBT_SNAP_META_BEGIN) {
        m->u16_a = ebt_get_u16(in, &i);
        m->u16_b = ebt_get_u16(in, &i);
        m->u16_c = in[i++];
    } else if (m->type == EBT_SNAP_META_BLOCK_COMMIT) {
        m->u16_a = ebt_get_u16(in, &i);
        m->u16_b = ebt_get_u16(in, &i);
        m->u16_c = ebt_get_u16(in, &i);
    } else if (m->type == EBT_SNAP_META_END) {
        m->u32_a = ebt_get_u32(in, &i);
        m->u16_a = ebt_get_u16(in, &i);
    } else {
        m->u16_a = in[i++];
    }
}



