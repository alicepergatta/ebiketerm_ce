#pragma once
// ============================================================================
//  ebt_edition — контракт розділення Community Edition (CE) / Business Edition (BE)
//  За замовчуванням лінкується CE-реалізація з edition/ebt_edition/ebt_edition_ce.c.
//  Комерційні білди перекривають цей компонент через EBT_OVERLAY_DIR без змін ядра.
// ============================================================================
#include <stdbool.h>
#include <stdint.h>
#include "ebt_can_msgs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EBT_FEAT_DEV_MENU        = 0,  // Доступ до Dev Menu на дисплеї
    EBT_FEAT_PORTAL          = 1,  // Запуск Wi-Fi AP Captive Portal на Lower
    EBT_FEAT_BLE_CONFIG      = 2,  // Зміна конфігурації через BLE (читання телеметрії лишається)
    EBT_FEAT_SETTINGS_EDIT   = 3,  // Зміна налаштувань із меню дисплея
    EBT_FEAT_REVERSE         = 4,  // Дозвіл режиму MODE_R
    EBT_FEAT_FIELD_WEAKENING = 5,  // Дозвіл Field Weakening
} ebt_feature_t;

typedef enum {
    EBT_DRIVE_ALLOW     = 0,  // Звичайна їзда
    EBT_DRIVE_LIMP_HOME = 1,  // Безпечне обмеження швидкості (~5-6 км/год)
    EBT_DRIVE_LOCKED    = 2,  // Тяга заборонена (нейтраль)
} ebt_drive_gate_t;

typedef struct {
    ebt_drive_gate_t gate;
    float   max_speed_kmh;     // 0.0f = без додаткового обмеження зверху
    float   max_current_scale; // 0.0f = без додаткового обмеження (інакше 0.05..1.0)
    uint8_t max_ride_mode;     // 5 = усі режими, менше = стеля режиму
} ebt_policy_drive_t;

// Ініціалізація компонента (викликається один раз на старті app_main на Core 0)
void        ebt_edition_init(void);

// Коротка мітка редакції ("CE" або "BE") та числовий ID (0=CE, 1=BE)
const char* ebt_edition_tag(void);
uint8_t     ebt_edition_id(void);

// Перевірка дозволу функції для поточного профілю
bool        ebt_edition_allow(ebt_feature_t feat);

// Швидке читання активних лімітів тяги (безпечно для 500 Гц Core 1 без NVS/I2C)
void        ebt_edition_get_drive_policy(ebt_policy_drive_t *out);

// Обробка вхідних CAN-кадрів T-Box (викликається при наявності T-Box на шині)
void        ebt_edition_on_tbox_cmd(const ebt_tbox_cmd_t *cmd, float current_speed_kmh);
void        ebt_edition_on_tbox_policy(const ebt_tbox_policy_t *pol);

// Сповіщення про системні події (може буферизуватись для відправки 0x380 у T-Box)
void        ebt_edition_notify_event(uint8_t event_id, uint8_t severity, uint32_t arg);

#ifdef __cplusplus
}
#endif
