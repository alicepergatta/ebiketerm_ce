#include "dev_mock.h"
#include "ui.h"
#include "screenshot.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ebt_enums.h"
#include "esp_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static bool s_active = false;
static bool s_sim = false;
static bool s_statbar_all = false;
static uint32_t s_sim_tick = 0;

static DisplayRxData s_mock_rx = {
    .speed_kmh = 24.0f,
    .hour = 14, .min = 25, .sec = 0,
    .motor_current_a = 6.5f,
    .power_w = 340,
    .voltage_v = 52.4f,
    .soc_pct = 82,
    .t_fet = 35.0f, .t_mot = 49.0f,
    .t_amb = 21.0f, .humidity = 52, .press_hpa = 1014.0f,
    .env_valid = true,
    .env_src_active = EBT_ENV_ACTIVE_DISP,
    .env_frame_seen = true,
    .duty = 0.45f,
    .ride_mode = 2,
    .ind_flags = EBT_IND_HEAD,
    .fault_code = 0,
    .lower_online = true,
    .vesc_online = true,
    .portal_on = false,
    .wifi_sta_on = false,
    .wifi_sta_ip_ok = false,
    .wifi_sta_keep = false,
    .wifi_ip = {0, 0, 0, 0},
    .odo_m = 142500,
    .trip_dm = 340,
    .trip_min = 24,
    .erpm = 2380,
    .lower_ver_valid = true,
    .lower_build_num = 86,
    .lower_build_str = "b86_sim",
    .lower_thr_raw = 1850,
    .lower_brk_raw = 950,
    .lower_thr_pm = 350,
    .lower_brk_pm = 0,
    .wheel_pulses = 120,
    .pas_pulses = 60,
    .pas_cadence_rpm = 65.0f,
    .pas_magnets = 12,
    .bt_pair_pin = 0,
    .bt_pair_timeout_s = 0,
    .bt_status = 0,
    .bt_client_count = 0,
    .bt_activity = 0,
    .bt_pair_req_new = false,
    .bt_status_new = false,
    .bt_status_seen = true,
    .bt_dev_name = "",
    .date = 18,
    .month = 12,
    .year = 26,
    .dow = 5,
    .gps_state = 2,
    .gps_sats = 8,
    .bt_btn_pressed = false,
    .vesc_bt_on = false,
    .indic_seen = true,
    .bb_active = false,
    .bb_rem_s = 0
};

bool dev_mock_is_active(void)
{
    return s_active;
}

bool dev_mock_statbar_all(void)
{
    return s_active && s_statbar_all;
}

void dev_mock_apply(DisplayRxData &rx)
{
    if (!s_active) return;
    rx = s_mock_rx;
    rx.lower_online = true;
}

void dev_mock_tick(void)
{
    if (!s_active || !s_sim) return;

    s_sim_tick++;
    uint32_t phase = s_sim_tick % 600; // ~20 секунд повний цикл при 30 Гц

    // 0..150: Розгін (0 -> 29 км/год), PAS активний
    if (phase < 150) {
        float progress = (float)phase / 150.0f;
        s_mock_rx.speed_kmh = progress * 29.0f;
        s_mock_rx.power_w = (int)(progress * 520.0f);
        s_mock_rx.motor_current_a = progress * 10.5f;
        s_mock_rx.duty = progress * 0.55f;
        s_mock_rx.erpm = (int32_t)(s_mock_rx.speed_kmh * 100.0f);
        s_mock_rx.ride_mode = 2;
        s_mock_rx.ind_flags &= ~(EBT_IND_BRAKE | EBT_IND_FWEAK | EBT_IND_TURN_L | EBT_IND_TURN_R);
        s_mock_rx.lower_brk_pm = 0;
        s_mock_rx.lower_thr_pm = (uint16_t)(progress * 600.0f);

        // Пульсація PAS датчика (миготіння)
        if ((phase / 6) % 2 == 0) s_mock_rx.ind_flags |= EBT_IND_PAS;
        else                      s_mock_rx.ind_flags &= ~EBT_IND_PAS;
    }
    // 150..270: Стабільний круїзинг (~29 км/год)
    else if (phase < 270) {
        float noise = sinf((float)phase * 0.1f) * 1.2f;
        s_mock_rx.speed_kmh = 29.0f + noise;
        s_mock_rx.power_w = 230 + (int)(noise * 20.0f);
        s_mock_rx.motor_current_a = 4.6f;
        s_mock_rx.duty = 0.48f;
        s_mock_rx.erpm = (int32_t)(s_mock_rx.speed_kmh * 100.0f);
        s_mock_rx.ind_flags &= ~(EBT_IND_BRAKE | EBT_IND_FWEAK);
        if ((phase / 8) % 2 == 0) s_mock_rx.ind_flags |= EBT_IND_PAS;
        else                      s_mock_rx.ind_flags &= ~EBT_IND_PAS;
    }
    // 270..360: Гальмування (29 -> 14 км/год)
    else if (phase < 360) {
        float p = (float)(phase - 270) / 90.0f;
        s_mock_rx.speed_kmh = 29.0f - p * 15.0f;
        s_mock_rx.power_w = 0;
        s_mock_rx.motor_current_a = 0.0f;
        s_mock_rx.duty = 0.0f;
        s_mock_rx.erpm = (int32_t)(s_mock_rx.speed_kmh * 100.0f);
        s_mock_rx.ind_flags |= EBT_IND_BRAKE;
        s_mock_rx.ind_flags &= ~(EBT_IND_PAS | EBT_IND_FWEAK);
        s_mock_rx.lower_brk_pm = 650;
        s_mock_rx.lower_thr_pm = 0;
    }
    // 360..480: Динамічний ривок на 3 режимі з ослабленням поля (14 -> 38 км/год)
    else if (phase < 480) {
        float p = (float)(phase - 360) / 120.0f;
        s_mock_rx.ride_mode = 3;
        s_mock_rx.speed_kmh = 14.0f + p * 24.0f;
        s_mock_rx.power_w = 500 + (int)(p * 350.0f);
        s_mock_rx.motor_current_a = 10.0f + p * 7.0f;
        s_mock_rx.duty = 0.50f + p * 0.40f;
        s_mock_rx.erpm = (int32_t)(s_mock_rx.speed_kmh * 100.0f);
        s_mock_rx.ind_flags &= ~EBT_IND_BRAKE;
        s_mock_rx.lower_brk_pm = 0;
        s_mock_rx.lower_thr_pm = 950;
        if (s_mock_rx.speed_kmh > 32.0f) s_mock_rx.ind_flags |= EBT_IND_FWEAK;
        if ((phase / 5) % 2 == 0) s_mock_rx.ind_flags |= EBT_IND_PAS;
        else                      s_mock_rx.ind_flags &= ~EBT_IND_PAS;
    }
    // 480..560: Зупинка перед поворотом, лівий поворотник
    else if (phase < 560) {
        float p = (float)(phase - 480) / 80.0f;
        s_mock_rx.speed_kmh = 38.0f * (1.0f - p);
        s_mock_rx.power_w = 0;
        s_mock_rx.motor_current_a = 0.0f;
        s_mock_rx.duty = 0.0f;
        s_mock_rx.erpm = (int32_t)(s_mock_rx.speed_kmh * 100.0f);
        s_mock_rx.ind_flags |= EBT_IND_BRAKE;
        s_mock_rx.ind_flags &= ~(EBT_IND_PAS | EBT_IND_FWEAK);
        s_mock_rx.lower_brk_pm = 800;
        s_mock_rx.lower_thr_pm = 0;

        // Блимання поворотника 1.5 Гц
        if ((phase / 10) % 2 == 0) s_mock_rx.ind_flags |= EBT_IND_TURN_L;
        else                       s_mock_rx.ind_flags &= ~EBT_IND_TURN_L;
    }
    // 560..600: Стоїмо на світлофорі (0 км/год)
    else {
        s_mock_rx.speed_kmh = 0.0f;
        s_mock_rx.power_w = 0;
        s_mock_rx.motor_current_a = 0.0f;
        s_mock_rx.duty = 0.0f;
        s_mock_rx.erpm = 0;
        s_mock_rx.ride_mode = 1;
        s_mock_rx.ind_flags |= EBT_IND_BRAKE;
        s_mock_rx.ind_flags &= ~(EBT_IND_PAS | EBT_IND_FWEAK | EBT_IND_TURN_L | EBT_IND_TURN_R);
        s_mock_rx.lower_brk_pm = 400;
        s_mock_rx.lower_thr_pm = 0;
    }
}

static void print_mock_status(void)
{
    printf("\n=== MOCK STATE (%s, sim=%s) ===\n",
           s_active ? "ACTIVE" : "DISABLED",
           s_sim ? "ON" : "OFF");
    printf("  Speed:     %.1f km/h (ERPM: %ld)\n", s_mock_rx.speed_kmh, (long)s_mock_rx.erpm);
    printf("  Power:     %d W (%.1f A, Duty: %.0f%%)\n", s_mock_rx.power_w, s_mock_rx.motor_current_a, s_mock_rx.duty * 100.0f);
    printf("  Battery:   %u%% (%.1f V)\n", s_mock_rx.soc_pct, s_mock_rx.voltage_v);
    printf("  Mode:      %u\n", s_mock_rx.ride_mode);
    printf("  Indicators: 0x%02X [Head:%d High:%d Brake:%d PAS:%d FW:%d TurnL:%d TurnR:%d]\n",
           s_mock_rx.ind_flags,
           (s_mock_rx.ind_flags & EBT_IND_HEAD) ? 1 : 0,
           (s_mock_rx.ind_flags & EBT_IND_HIGH) ? 1 : 0,
           (s_mock_rx.ind_flags & EBT_IND_BRAKE) ? 1 : 0,
           (s_mock_rx.ind_flags & EBT_IND_PAS) ? 1 : 0,
           (s_mock_rx.ind_flags & EBT_IND_FWEAK) ? 1 : 0,
           (s_mock_rx.ind_flags & EBT_IND_TURN_L) ? 1 : 0,
           (s_mock_rx.ind_flags & EBT_IND_TURN_R) ? 1 : 0);
    printf("  Temps:     FET=%.0f C, Mot=%.0f C, Amb=%.1f C\n", s_mock_rx.t_fet, s_mock_rx.t_mot, s_mock_rx.t_amb);
    printf("  Trip/ODO:  Trip=%.1f km, ODO=%.0f km\n", s_mock_rx.trip_dm / 100.0f, s_mock_rx.odo_m / 1000.0f);
    printf("  Fault:     %u\n", s_mock_rx.fault_code);
    printf("===================================\n");
    fflush(stdout);
}

static void print_help(void)
{
    printf("\n=== EBIKETERM DISPLAY SERIAL CLI ===\n");
    printf("Команди діагностики:\n");
    printf("  screenshot / snap  - Зняти скріншот LCD і вивести Base64\n");
    printf("  version / ver      - Версія прошивки та плати\n");
    printf("  lux / veml         - Поточні показники датчика освітленості\n");
    printf("  bright [auto|<%%>]  - Яскравість екрана: без аргументів стан, 'auto', або 10..100%%\n");
    printf("  scan / i2c         - Сканування шини I2C\n");
    printf("  latch [on|off]     - Керування утриманням живлення IGN_LATCH (GPIO 1)\n");
    printf("  flash_lower        - Режим утримання 5В живлення для прошивки Lower\n");
    printf("  resume             - Вихід з режиму прошивки Lower\n");
    printf("  reboot             - Перезавантаження дисплея\n");
    printf("\nКоманди симулятора (Dev Mock):\n");
    printf("  mock on / off      - Увімкнути / вимкнути емуляцію даних\n");
    printf("  mock status        - Показати поточний стан моку\n");
    printf("  mock sim [0|1]     - Запустити динамічну симуляцію поїздки\n");
    printf("  mock spd <км/год>  - Задати швидкість (напр. mock spd 28.5)\n");
    printf("  mock bat <%%> [В]   - Задати батарею (напр. mock bat 85 54.2)\n");
    printf("  mock pwr <Вт> [А]  - Задати потужність і струм (напр. mock pwr 450 9.2)\n");
    printf("  mock mode <0..6|N|R> - Режим їзди\n");
    printf("  mock light <off|low|high> - Фара\n");
    printf("  mock brake <0|1>   - Гальмо\n");
    printf("  mock pas <0|1>     - Датчик PAS\n");
    printf("  mock fweak <0|1>   - Ослаблення поля (Field Weakening)\n");
    printf("  mock turn <off|l|r|both> - Поворотники\n");
    printf("  mock fault <код>   - Код помилки (0 = OK)\n");
    printf("  mock temp <fet> <mot> [amb] - Температури\n");
    printf("  mock trip <км>     - Пробіг за поїздку\n");
    printf("  mock odo <км>      - Загальний одометр\n");
    printf("  mock cruise <off|stby|on> [швидкість] - Круїз-контроль\n");
    printf("  mock scr <0..7>    - Перемкнути екран (0=dash,1=stats,2=set,3=ver,4=dev,5=calib,6=selftest,7=pas_calib)\n");
    printf("  mock btn <+|-|m|lm>- Симулювати натискання кнопки\n");
    printf("=====================================\n");
    fflush(stdout);
}

bool dev_mock_handle_cmd(const char *cmd)
{
    while (*cmd && (unsigned char)*cmd <= 0x20) cmd++;
    if (!*cmd) return false;

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        print_help();
        return true;
    }

    if (strncmp(cmd, "mock", 4) != 0) return false;

    const char *p = cmd + 4;
    while (*p && (unsigned char)*p <= 0x20) p++;

    if (*p == '\0' || strcmp(p, "status") == 0) {
        print_mock_status();
        return true;
    }

    if (strcmp(p, "on") == 0 || strcmp(p, "1") == 0) {
        s_active = true;
        printf("[MOCK] Увімкнено (active=1)\n");
        fflush(stdout);
        return true;
    }
    if (strcmp(p, "off") == 0 || strcmp(p, "0") == 0) {
        s_active = false;
        s_sim = false;
        s_statbar_all = false;
        printf("[MOCK] Вимкнено (active=0)\n");
        fflush(stdout);
        return true;
    }

    // Будь-яка команда налаштування параметра автоматично активує mock
    s_active = true;

    if (strncmp(p, "sim", 3) == 0) {
        p += 3;
        while (*p && (unsigned char)*p <= 0x20) p++;
        if (*p == '0' || strcmp(p, "off") == 0) s_sim = false;
        else s_sim = true;
        printf("[MOCK] Динамічна симуляція поїздки: %s\n", s_sim ? "ON" : "OFF");
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "spd", 3) == 0) {
        p += 3;
        s_mock_rx.speed_kmh = strtof(p, NULL);
        s_mock_rx.erpm = (int32_t)(s_mock_rx.speed_kmh * 100.0f);
        printf("[MOCK] Швидкість встановлено: %.1f км/год\n", s_mock_rx.speed_kmh);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "bat", 3) == 0) {
        p += 3;
        char *endp = NULL;
        long soc = strtol(p, &endp, 10);
        if (soc < 0) {
            soc = 0;
        } else if (soc > 100) {
            soc = 100;
        }
        s_mock_rx.soc_pct = (uint8_t)soc;
        if (endp && *endp) {
            float v = strtof(endp, NULL);
            if (v > 0) s_mock_rx.voltage_v = v;
        }
        printf("[MOCK] Батарея: %u%% (%.1f В)\n", s_mock_rx.soc_pct, s_mock_rx.voltage_v);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "pwr", 3) == 0) {
        p += 3;
        char *endp = NULL;
        s_mock_rx.power_w = (int)strtol(p, &endp, 10);
        if (endp && *endp) {
            s_mock_rx.motor_current_a = strtof(endp, NULL);
        }
        printf("[MOCK] Потужність: %d Вт (%.1f А)\n", s_mock_rx.power_w, s_mock_rx.motor_current_a);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "mode", 4) == 0) {
        p += 4;
        while (*p && (unsigned char)*p <= 0x20) p++;
        if (*p == 'n' || *p == 'N') s_mock_rx.ride_mode = EBT_MODE_N;
        else if (*p == 'r' || *p == 'R') s_mock_rx.ride_mode = EBT_MODE_R;
        else {
            int m = atoi(p);
            if (m >= 0 && m <= 6) s_mock_rx.ride_mode = (uint8_t)m;
        }
        printf("[MOCK] Режим їзди: %u\n", s_mock_rx.ride_mode);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "light", 5) == 0) {
        p += 5;
        while (*p && (unsigned char)*p <= 0x20) p++;
        if (strcmp(p, "off") == 0 || strcmp(p, "0") == 0) {
            s_mock_rx.ind_flags &= ~(EBT_IND_HEAD | EBT_IND_HIGH);
        } else if (strcmp(p, "high") == 0 || strcmp(p, "2") == 0) {
            s_mock_rx.ind_flags |= (EBT_IND_HEAD | EBT_IND_HIGH);
        } else {
            s_mock_rx.ind_flags |= EBT_IND_HEAD;
            s_mock_rx.ind_flags &= ~EBT_IND_HIGH;
        }
        printf("[MOCK] Фара: %s\n", (s_mock_rx.ind_flags & EBT_IND_HIGH) ? "HIGH" : (s_mock_rx.ind_flags & EBT_IND_HEAD) ? "LOW" : "OFF");
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "brake", 5) == 0) {
        p += 5;
        while (*p && (unsigned char)*p <= 0x20) p++;
        bool b = (*p == '1' || strcmp(p, "on") == 0);
        if (b) {
            s_mock_rx.ind_flags |= EBT_IND_BRAKE;
            s_mock_rx.lower_brk_pm = 800;
        } else {
            s_mock_rx.ind_flags &= ~EBT_IND_BRAKE;
            s_mock_rx.lower_brk_pm = 0;
        }
        printf("[MOCK] Гальмо: %s\n", b ? "ON" : "OFF");
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "pas", 3) == 0) {
        p += 3;
        while (*p && (unsigned char)*p <= 0x20) p++;
        bool b = (*p == '1' || strcmp(p, "on") == 0);
        if (b) s_mock_rx.ind_flags |= EBT_IND_PAS;
        else   s_mock_rx.ind_flags &= ~EBT_IND_PAS;
        printf("[MOCK] PAS: %s\n", b ? "ACTIVE" : "OFF");
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "fweak", 5) == 0) {
        p += 5;
        while (*p && (unsigned char)*p <= 0x20) p++;
        bool b = (*p == '1' || strcmp(p, "on") == 0);
        if (b) s_mock_rx.ind_flags |= EBT_IND_FWEAK;
        else   s_mock_rx.ind_flags &= ~EBT_IND_FWEAK;
        printf("[MOCK] Field Weakening: %s\n", b ? "ON" : "OFF");
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "turn", 4) == 0) {
        p += 4;
        while (*p && (unsigned char)*p <= 0x20) p++;
        s_mock_rx.ind_flags &= ~(EBT_IND_TURN_L | EBT_IND_TURN_R);
        if (strcmp(p, "l") == 0 || strcmp(p, "1") == 0) s_mock_rx.ind_flags |= EBT_IND_TURN_L;
        else if (strcmp(p, "r") == 0 || strcmp(p, "2") == 0) s_mock_rx.ind_flags |= EBT_IND_TURN_R;
        else if (strcmp(p, "both") == 0 || strcmp(p, "3") == 0) s_mock_rx.ind_flags |= (EBT_IND_TURN_L | EBT_IND_TURN_R);
        printf("[MOCK] Поворотники: 0x%02X\n", s_mock_rx.ind_flags & (EBT_IND_TURN_L | EBT_IND_TURN_R));
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "fault", 5) == 0) {
        p += 5;
        s_mock_rx.fault_code = (uint8_t)atoi(p);
        printf("[MOCK] Fault code: %u\n", s_mock_rx.fault_code);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "temp", 4) == 0) {
        p += 4;
        char *endp = NULL;
        s_mock_rx.t_fet = strtof(p, &endp);
        if (endp && *endp) s_mock_rx.t_mot = strtof(endp, &endp);
        if (endp && *endp) s_mock_rx.t_amb = strtof(endp, NULL);
        printf("[MOCK] Температури: FET=%.1f C, MOT=%.1f C, AMB=%.1f C\n",
               s_mock_rx.t_fet, s_mock_rx.t_mot, s_mock_rx.t_amb);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "odo", 3) == 0) {
        p += 3;
        s_mock_rx.odo_m = (uint32_t)(strtof(p, NULL) * 1000.0f);
        printf("[MOCK] ODO: %.1f км\n", s_mock_rx.odo_m / 1000.0f);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "trip", 4) == 0) {
        p += 4;
        s_mock_rx.trip_dm = (uint16_t)(strtof(p, NULL) * 100.0f);
        printf("[MOCK] Trip: %.1f км\n", s_mock_rx.trip_dm / 100.0f);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "cruise", 6) == 0) {
        p += 6;
        while (*p && (unsigned char)*p <= 0x20) p++;
        bool active = false, holding = false;
        int target = 25;
        if (strncmp(p, "off", 3) == 0 || *p == '0') {
            active = false;
        } else if (strncmp(p, "stby", 4) == 0 || *p == '1') {
            active = true; holding = false;
            char *sp = strchr(p, ' ');
            if (sp) target = atoi(sp);
        } else if (strncmp(p, "on", 2) == 0 || *p == '2') {
            active = true; holding = true;
            char *sp = strchr(p, ' ');
            if (sp) target = atoi(sp);
        }
        ui_set_cruise_state(active, holding, target);
        printf("[MOCK] Cruise: active=%d holding=%d target=%d km/h\n", active, holding, target);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "statbar", 7) == 0) {
        p += 7;
        while (*p && (unsigned char)*p <= 0x20) p++;
        bool on = (*p == '1' || strcmp(p, "on") == 0 || strcmp(p, "all") == 0 || *p == '\0');
        s_statbar_all = on;
        if (on) {
            s_mock_rx.vesc_online = false;
            s_mock_rx.portal_on   = true;
            s_mock_rx.fault_code  = 5;
            s_mock_rx.bt_status   = 2;
            s_mock_rx.bt_activity = 1;
            s_mock_rx.bt_client_count = 1;
            printf("[MOCK] Status bar overflow test: ON (all 6 icons active)\n");
        } else {
            s_mock_rx.vesc_online = true;
            s_mock_rx.portal_on   = false;
            s_mock_rx.fault_code  = 0;
            s_mock_rx.bt_status   = 0;
            s_mock_rx.bt_activity = 0;
            s_mock_rx.bt_client_count = 0;
            printf("[MOCK] Status bar overflow test: OFF\n");
        }
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "btpin", 5) == 0) {
        p += 5;
        while (*p && (unsigned char)*p <= 0x20) p++;
        uint32_t pin = (uint32_t)strtoul(p, NULL, 10);
        if (pin > 0) {
            s_mock_rx.bt_pair_pin = pin;
            s_mock_rx.bt_pair_timeout_s = 60;
            s_mock_rx.bt_status = 1;
            s_mock_rx.bt_pair_req_new = true;
            strlcpy(s_mock_rx.bt_dev_name, "Pixel 8", sizeof(s_mock_rx.bt_dev_name));
            printf("[MOCK] BT pairing PIN modal: %06lu\n", (unsigned long)pin);
        } else {
            s_mock_rx.bt_pair_pin = 0;
            s_mock_rx.bt_status = 2;
            printf("[MOCK] BT pairing modal cleared\n");
        }
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "scr", 3) == 0) {
        p += 3;
        int s = atoi(p);
        ui_set_screen(s);
        printf("[MOCK] Екран перемкнено на: %d\n", s);
        fflush(stdout);
        return true;
    }

    if (strncmp(p, "btn", 3) == 0) {
        p += 3;
        while (*p && (unsigned char)*p <= 0x20) p++;
        if (strcmp(p, "+") == 0 || strcmp(p, "plus") == 0) {
            ui_sim_button(EBT_BTN_PLUS, EBT_BTN_SHORT);
        } else if (strcmp(p, "-") == 0 || strcmp(p, "minus") == 0) {
            ui_sim_button(EBT_BTN_MINUS, EBT_BTN_SHORT);
        } else if (strcmp(p, "m") == 0 || strcmp(p, "mode") == 0) {
            ui_sim_button(EBT_BTN_MODE, EBT_BTN_SHORT);
        } else if (strcmp(p, "lm") == 0 || strcmp(p, "long_m") == 0) {
            ui_sim_button(EBT_BTN_MODE, EBT_BTN_LONG);
        }
        printf("[MOCK] Симуляція кнопки: %s\n", p);
        fflush(stdout);
        return true;
    }

    printf("[MOCK] Невідома команда '%s'. Введіть 'help' для списку команд.\n", p);
    fflush(stdout);
    return true;
}
