#pragma once
#include <stdint.h>

// Режими їзди (дзеркало RideMode на нижній платі)
typedef enum {
    EBT_MODE_N = 0, EBT_MODE_1, EBT_MODE_2, EBT_MODE_3, EBT_MODE_4, EBT_MODE_5,
    EBT_MODE_R = 6   // Режим заднього ходу (Reverse)
} ebt_ride_mode_t;

// BTN_EVENT.event
typedef enum {
    EBT_BTN_PRESS = 1, EBT_BTN_RELEASE = 2, EBT_BTN_SHORT = 3,
    EBT_BTN_LONG = 4, EBT_BTN_REPEAT = 5
} ebt_btn_event_t;

// BTN_EVENT.button_id
typedef enum {
    EBT_BTN_MODE = 0, EBT_BTN_PLUS = 1, EBT_BTN_MINUS = 2, EBT_BTN_AUX = 3
} ebt_btn_id_t;

// USER_CMD.cmd_id
typedef enum {
    EBT_CMD_SET_MODE = 1, EBT_CMD_MODE_NEXT = 2, EBT_CMD_MODE_PREV = 3,
    EBT_CMD_LIGHT_TOGGLE = 4, EBT_CMD_TURN_L = 5, EBT_CMD_TURN_R = 6,
    EBT_CMD_HORN = 7, EBT_CMD_FW_TOGGLE = 8, EBT_CMD_TRIP_RESET = 9,
    EBT_CMD_POWEROFF = 10   // MODE-long: дисплей гасить систему; низ чисто вимикається
} ebt_user_cmd_t;

// DASH_INDIC байт0 — прапорці індикаторів
#define EBT_IND_TURN_L  (1u << 0)
#define EBT_IND_TURN_R  (1u << 1)
#define EBT_IND_HEAD    (1u << 2)
#define EBT_IND_HIGH    (1u << 3)
#define EBT_IND_BRAKE   (1u << 4)
#define EBT_IND_HORN    (1u << 5)
#define EBT_IND_PAS     (1u << 6)
#define EBT_IND_FWEAK   (1u << 7)

// DASH_INDIC байт3 / LOWER_HB — прапорці лінків
#define EBT_LINK_VESC_OK (1u << 0)
#define EBT_LINK_PORTAL_ON (1u << 1)   // captive portal піднятий на низу
#define EBT_LINK_REVERSE_ENABLED (1u << 2) // задній хід дозволено в налаштуваннях низу
#define EBT_LINK_WIFI_STA_ON (1u << 3)     // домашній Wi-Fi STA (Dev-режим) активний на низу
#define EBT_LINK_WIFI_STA_IP (1u << 4)     // Wi-Fi STA отримав IP від роутера
#define EBT_LINK_BT_BTN      (1u << 5)     // апаратна кнопка / Холл BT на Lower (GPIO2 == LOW)
#define EBT_LINK_WIFI_STA_KEEP (1u << 6)   // Dev: зберігати Wi-Fi STA увімкненим після перезавантаження
#define EBT_LINK_VESC_BT_ON  (1u << 7)     // живлення BT-модуля VESC фактично увімкнено (PIN_VESC_BT_EN)

// OTA команди (EBT_ID_OTA_CMD)
typedef enum {
    EBT_OTA_CMD_ENTER_MODE   = 1,   // перейти в режим OTA (зупинити звичайний обмін по CAN)
    EBT_OTA_CMD_START        = 2,   // почати OTA: total_size (u32), total_blocks (u16)
    EBT_OTA_CMD_BLOCK_COMMIT = 3,   // комміт блоку: block_idx (u16), block_len (u16), crc16 (u16)
    EBT_OTA_CMD_END          = 4,   // завершити OTA: crc32 (u32)
    EBT_OTA_CMD_EXIT_MODE    = 5,   // вийти з режиму OTA (повернутись до звичайної роботи)
    EBT_OTA_CMD_ABORT        = 6,   // скасувати OTA
    EBT_OTA_CMD_LOWER_UPDATED = 7   // Lower успішно оновився і перезавантажується -> Display показує екранчик і теж ребутається
} ebt_ota_cmd_t;

// OTA відповіді (EBT_ID_OTA_ACK)
typedef enum {
    EBT_OTA_ACK_MODE_ENTERED = 1,   // підтвердження входу в режим OTA
    EBT_OTA_ACK_READY        = 2,   // готовий приймати прошивку
    EBT_OTA_ACK_BLOCK_OK     = 3,   // блок прийнято й записано успішно
    EBT_OTA_ACK_BLOCK_NACK   = 4,   // помилка CRC блоку, переслати block_idx
    EBT_OTA_ACK_COMPLETE     = 5,   // перевірка успішна, перезавантаження
    EBT_OTA_ACK_ERROR        = 6    // помилка (помилка флешу або валідації)
} ebt_ota_ack_t;

// Короткі назви причин перезавантаження (esp_reset_reason_t, 0..15)
static inline const char* ebt_reset_reason_str(uint8_t r) {
    switch (r) {
        case 1:  return "PWRON";
        case 2:  return "EXT";
        case 3:  return "SW";
        case 4:  return "PANIC";
        case 5:  return "INT_WDT";
        case 6:  return "TASK_WDT";
        case 7:  return "WDT";
        case 8:  return "DSLEEP";
        case 9:  return "BROWNOUT";
        case 10: return "SDIO";
        case 11: return "USB";
        case 12: return "JTAG";
        case 13: return "EFUSE";
        case 14: return "PWR_GLITCH";
        case 15: return "CPU_LOCKUP";
        default: return "UNK";
    }
}

// ---- T-Box: джерела навігації (0x301 fix_src) ----
typedef enum {
    EBT_NAV_SRC_NONE           = 0,
    EBT_NAV_SRC_GNSS           = 1, // чистий валідований GNSS
    EBT_NAV_SRC_GNSS_FUSED     = 2, // GNSS + одометрія колеса з CAN + IMU
    EBT_NAV_SRC_CELL_WIFI      = 3, // опорні БС LTE/GSM + пасивний Wi-Fi BSSID (анти-РЕБ)
    EBT_NAV_SRC_DEAD_RECKONING = 4  // одометрія CAN + IMU при повному глушінні
} ebt_nav_src_t;

// 0x301 TBOX_NAV_META flags
#define EBT_NAV_FLAG_VALID       (1u << 0)
#define EBT_NAV_FLAG_SPOOFED     (1u << 1) // виявлено GPS-спуфінг (анти-РЕБ)
#define EBT_NAV_FLAG_JAMMED      (1u << 2) // виявлено глушіння GNSS
#define EBT_NAV_FLAG_TIME_VALID  (1u << 3) // utc_epoch валідний для синхронізації RTC

// ---- T-Box: команди (0x302 cmd_id) ----
typedef enum {
    EBT_TBOX_CMD_FIND_ME   = 1, // arg = тривалість сек (фара + аварійка + гудок)
    EBT_TBOX_CMD_ALARM_SET = 2, // arg: 0=DISARM, 1=ARM_SILENT, 2=ARM_LOUD
    EBT_TBOX_CMD_LOCK_SET  = 3, // arg: 0=UNLOCK, 1=LOCK_NEXT_STOP, 2=LIMP_HOME, 3=LOCK_SAFE
    EBT_TBOX_CMD_LIGHT     = 4, // arg: 0=AUTO/OFF, 1=FORCE_ON, 2=BLINK
    EBT_TBOX_CMD_REBOOT    = 5  // arg: 1=LOWER, 2=DISPLAY
} ebt_tbox_cmd_id_t;

// 0x302 LOCK_SET arg
typedef enum {
    EBT_LOCK_UNLOCK         = 0,
    EBT_LOCK_NEXT_STOP      = 1, // заборона наступного старту після зупинки
    EBT_LOCK_LIMP_HOME      = 2, // плавне зниження ліміту до ~5-6 км/год
    EBT_LOCK_IMMEDIATE_SAFE = 3  // негайне блокування (лише коли speed < 2 км/год)
} ebt_lock_mode_t;

// 0x303 TBOX_POLICY lock_mask (біти блокування функцій для BE/MDM)
#define EBT_POL_LOCK_DEV_MENU   (1u << 0)
#define EBT_POL_LOCK_PORTAL     (1u << 1)
#define EBT_POL_LOCK_BLE_CFG    (1u << 2)
#define EBT_POL_LOCK_REVERSE    (1u << 3)
#define EBT_POL_LOCK_FWEAK      (1u << 4)
#define EBT_POL_LOCK_SETTINGS   (1u << 5)

// 0x303 TBOX_POLICY flags
#define EBT_POL_FLAG_ACTIVE      (1u << 0)
#define EBT_POL_FLAG_SIGNED_OK   (1u << 1)
#define EBT_POL_FLAG_PERSIST_NVS (1u << 2)

// 0x30E TBOX_HB flags
#define EBT_TBOX_FLAG_SIM_OK        (1u << 0)
#define EBT_TBOX_FLAG_GNSS_OK       (1u << 1)
#define EBT_TBOX_FLAG_ANTISPOOF_ON  (1u << 2)
#define EBT_TBOX_FLAG_MAIN_PWR_LOST (1u << 3)

// 0x380 LOWER_EVENT event_id
typedef enum {
    EBT_EVT_BOOT         = 1,
    EBT_EVT_POWEROFF     = 2,
    EBT_EVT_VESC_FAULT   = 3,
    EBT_EVT_ALARM_MOTION = 4,
    EBT_EVT_CRASH_SOS    = 5,
    EBT_EVT_BATT_LOW     = 6,
    EBT_EVT_CMD_ACK      = 7
} ebt_lower_event_id_t;

// ---- Скріншот по CAN + дистанційне керування дисплеєм (0x1E2 / 0x2E1 / 0x2E2) ----
typedef enum {
    EBT_SNAP_CMD_START       = 1, // arg0: flags (bit0 = wake screensaver)
    EBT_SNAP_CMD_BLOCK_ACK   = 2, // arg16: block_idx підтверджено
    EBT_SNAP_CMD_BLOCK_NACK  = 3, // arg16: block_idx переслати повторно
    EBT_SNAP_CMD_ABORT       = 4, // перервати захоплення
    EBT_SNAP_CMD_REMOTE_BTN  = 5, // віртуальна кнопка: b1=btn_id, b2=btn_event (SHORT/LONG)
    EBT_SNAP_CMD_REMOTE_CMD  = 6  // ASCII-команда (mock/scr): b1=flags (b0=first, b1=last), b2..b7=до 6 байт тексту
} ebt_snap_cmd_t;

typedef enum {
    EBT_SNAP_META_BEGIN        = 1, // w(u16), h(u16), fmt(u8: 1=RLE_RGB565)
    EBT_SNAP_META_BLOCK_COMMIT = 2, // block_idx(u16), block_len(u16), crc16(u16)
    EBT_SNAP_META_END          = 3, // total_rle_bytes(u32), total_blocks(u16)
    EBT_SNAP_META_ERR          = 4  // err_code(u8): 1=busy, 2=no_disp, 3=aborted, 4=ota_active
} ebt_snap_meta_t;

#define EBT_SNAP_FMT_RLE_RGB565 1
#define EBT_SNAP_FLAG_WAKE_SS   (1u << 0)
#define EBT_SNAP_RCMD_FIRST     (1u << 0)
#define EBT_SNAP_RCMD_LAST      (1u << 1)
