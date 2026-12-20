#include "ebt_edition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

// ============================================================================
//  Community Edition (CE) — дефолтна реалізація.
//  Власник велосипеда має повний доступ до меню, порталу і налаштувань.
//  Підтримується лише базовий власницький soft-lock (антикрадіжка через T-Box).
// ============================================================================

static portMUX_TYPE s_pol_mux = portMUX_INITIALIZER_UNLOCKED;
static ebt_policy_drive_t s_drive_pol = {
    .gate = EBT_DRIVE_ALLOW,
    .max_speed_kmh = 0.0f,
    .max_current_scale = 0.0f,
    .max_ride_mode = 5,
};
static bool s_lock_on_next_stop = false;

void ebt_edition_init(void) {
    portENTER_CRITICAL(&s_pol_mux);
    s_drive_pol.gate = EBT_DRIVE_ALLOW;
    s_drive_pol.max_speed_kmh = 0.0f;
    s_drive_pol.max_current_scale = 0.0f;
    s_drive_pol.max_ride_mode = 5;
    s_lock_on_next_stop = false;
    portEXIT_CRITICAL(&s_pol_mux);
}

const char* ebt_edition_tag(void) {
    return "CE";
}

uint8_t ebt_edition_id(void) {
    return 0;
}

bool ebt_edition_allow(ebt_feature_t feat) {
    (void)feat;
    return true;
}

void ebt_edition_get_drive_policy(ebt_policy_drive_t *out) {
    if (!out) return;
    portENTER_CRITICAL(&s_pol_mux);
    *out = s_drive_pol;
    portEXIT_CRITICAL(&s_pol_mux);
}

void ebt_edition_on_tbox_cmd(const ebt_tbox_cmd_t *cmd, float current_speed_kmh) {
    if (!cmd) return;
    if (cmd->cmd_id != EBT_TBOX_CMD_LOCK_SET) return;

    portENTER_CRITICAL(&s_pol_mux);
    switch (cmd->arg) {
        case EBT_LOCK_UNLOCK:
            s_lock_on_next_stop = false;
            s_drive_pol.gate = EBT_DRIVE_ALLOW;
            s_drive_pol.max_speed_kmh = 0.0f;
            break;
        case EBT_LOCK_NEXT_STOP:
            if (current_speed_kmh < 2.0f) {
                s_drive_pol.gate = EBT_DRIVE_LOCKED;
                s_lock_on_next_stop = false;
            } else {
                s_lock_on_next_stop = true;
            }
            break;
        case EBT_LOCK_LIMP_HOME:
            s_lock_on_next_stop = false;
            s_drive_pol.gate = EBT_DRIVE_LIMP_HOME;
            s_drive_pol.max_speed_kmh = 6.0f;
            break;
        case EBT_LOCK_IMMEDIATE_SAFE:
            if (current_speed_kmh < 2.0f) {
                s_lock_on_next_stop = false;
                s_drive_pol.gate = EBT_DRIVE_LOCKED;
            } else {
                // Безпека: на ходу ніколи не клинити колесо — переводимо у м'який LIMP_HOME
                s_lock_on_next_stop = true;
                s_drive_pol.gate = EBT_DRIVE_LIMP_HOME;
                s_drive_pol.max_speed_kmh = 6.0f;
            }
            break;
        default:
            break;
    }
    portEXIT_CRITICAL(&s_pol_mux);
}

void ebt_edition_on_tbox_policy(const ebt_tbox_policy_t *pol) {
    // У Community Edition корпоративні MDM-політики ігноруються.
    (void)pol;
}

void ebt_edition_notify_event(uint8_t event_id, uint8_t severity, uint32_t arg) {
    (void)event_id;
    (void)severity;
    (void)arg;
}
