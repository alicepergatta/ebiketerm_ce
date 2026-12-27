#include "ui.h"
#include "dev_mock.h"
#include "screenshot.h"
#include "can_link.h"
#include "can_ota.h"
#include "controls.h"
#include "screensaver.h"
#include "veml7700.h"
#include "esp_lvgl_port.h"
#include "ebt_enums.h"
#include "ebt_i18n.h"
#include "ebt_edition.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "config.h"
#include "build_info.h"
#include "stdio.h"
#include <stdlib.h>    // calloc/free — тимчасовий буфер під NVS-blob
#include <string.h>
#include "lvgl.h"

LV_FONT_DECLARE(font_speed_76);   // власний великий шрифт для швидкості (цифри+мінус)
LV_FONT_DECLARE(font_montserrat_cyr_10);
LV_FONT_DECLARE(font_montserrat_cyr_12);
LV_FONT_DECLARE(font_montserrat_cyr_14);
LV_FONT_DECLARE(font_montserrat_cyr_16);
LV_FONT_DECLARE(font_montserrat_cyr_20);


// ───────────────────────────────────────────────────────────────────────────
//  Біти ind_flags — ⚠ ЗВІР з proto/ebiketerm_proto на боці LOWER!
// ───────────────────────────────────────────────────────────────────────────
// Біти беремо З ПРОТО (EBT_IND_* в ebt_enums.h), щоб дисплей і низ не розходились.
#define IND_HEADLIGHT  EBT_IND_HEAD
#define IND_HIGHBEAM   EBT_IND_HIGH
#define IND_PAS        EBT_IND_PAS
#define IND_BRAKE      EBT_IND_BRAKE
#define IND_TURN_L     EBT_IND_TURN_L
#define IND_TURN_R     EBT_IND_TURN_R
#define IND_FWEAK      EBT_IND_FWEAK

// Палітра
#define COL_BG      lv_color_hex(0x000000)
#define COL_WHITE   lv_color_white()
#define COL_GRAY    lv_color_hex(0xAAAAAA)
#define COL_GREEN   lv_color_hex(0x33CC55)
#define COL_YELLOW  lv_color_hex(0xE0B020)
#define COL_RED     lv_color_hex(0xFF5555)
#define COL_CYAN    lv_color_hex(0x40C4D0)
#define COL_ORANGE  lv_color_hex(0xFF8C1A)   // поворотники (жовтий уже за фарою)
#define COL_BLUE    lv_color_hex(0x0088FF)   // Field Weakening (закис азоту)
#define COL_DARK    lv_color_hex(0x222222)

// Об'єкти
static lv_obj_t *lbl_clock;
static lv_obj_t *lbl_speed, *lbl_speed_unit;
static lv_obj_t *bar_bat, *bat_nub, *lbl_bat_pct;
static lv_obj_t *lbl_mode;
static lv_obj_t *lbl_power;
static lv_obj_t *lbl_trip, *lbl_volt;
static lv_obj_t *lbl_odo,  *lbl_erpm;
static lv_obj_t *s_statbar = NULL;
static lv_obj_t *ic_link, *ic_vesc, *ic_portal, *ic_vesc_bt, *ic_fault, *ic_bb_rec = NULL;
static lv_obj_t *box_bt = NULL, *ic_bt = NULL, *ic_bt_arrows = NULL;
static lv_obj_t *badge_light, *lbl_light_icon;
static lv_obj_t *badge_brake, *lbl_brake_icon;
static lv_obj_t *badge_pas,   *lbl_pas_icon;
static lv_obj_t *badge_fweak, *lbl_fweak_icon;
static lv_obj_t *badge_turn_l, *lbl_turn_l;
static lv_obj_t *badge_turn_r, *lbl_turn_r;

// === Круїз-контроль (Dev-фіча) ===
static lv_obj_t *lbl_cruise = NULL;
static lv_obj_t *lbl_cruise_target = NULL;
static bool s_cruise_active = false;
static bool s_cruise_holding = false;
static int s_cruise_target = 25;

// === екрани ===
static lv_obj_t *scr_dash, *scr_stats, *scr_settings, *scr_version = NULL, *scr_calib = NULL, *scr_selftest = NULL, *scr_pas_calib = NULL;
static lv_obj_t *lbl_settings_hdr = NULL;
static lv_obj_t *lbl_ver_disp = NULL, *lbl_ver_disp_date = NULL;
static lv_obj_t *lbl_ver_lower = NULL, *lbl_ver_lower_date = NULL;
static lv_obj_t *lbl_ver_link = NULL;
static lv_obj_t *lbl_ver_diag = NULL;
static lv_obj_t *lbl_stats_hint = NULL;
static lv_obj_t *scr_ota = NULL, *bar_ota = NULL, *lbl_ota_pct = NULL, *lbl_ota_status = NULL;
static int s_screen = 0;   // 0 = дашборд, 1 = статистика, 2 = налаштування, 3 = версії, 4 = dev, 5 = calib, 6 = selftest, 7 = pas_calib
static void ui_show_screen(int idx);   // forward
static void settings_refresh(void);    // forward (ui_tick_cb синкає портал)
static void version_refresh(void);     // forward
static void dev_refresh(void);         // forward
static void blackbox_refresh(void);    // forward
static bool s_bb_rec_active = false;
static int  s_bb_dur_min    = 5;       // 1..10 хв (макс 10 хв)
static int64_t s_bb_end_ms  = 0;
static int64_t s_bb_local_ms = 0; // анти-гонка 600 мс після локального кліку START/STOP
static void calib_refresh(void);       // forward
static void calib_nav(uint8_t id, uint8_t event); // forward
static void selftest_refresh(void);    // forward
static void selftest_nav(uint8_t id, uint8_t event); // forward
static void pas_calib_refresh(void);   // forward
static void pas_calib_nav(uint8_t id, uint8_t event); // forward
static bool ui_bt_modal_tick(const DisplayRxData &rx);    // forward
static void ui_bt_modal_hide(void);    // forward

// === елементи екрана статистики (2 сторінки, гортаються + / -) ===
static lv_obj_t *lbl_stats_hdr = NULL;
static lv_obj_t *st_page[2] = { NULL, NULL };
static int       s_stats_page = 0;
static lv_obj_t *st_trip, *st_odo, *st_max, *st_time;
static lv_obj_t *st_tfet_mot, *st_env, *st_env_cap = NULL, *st_press, *st_volt, *st_duty, *st_fault, *st_fault_cap;
static lv_obj_t *st_light = NULL, *st_light_cap = NULL;
static lv_obj_t *st_rtc_time = NULL, *st_rtc_date = NULL, *st_gps = NULL, *st_wifi = NULL, *st_pas = NULL;
static lv_obj_t *s_trip_modal = NULL;
static float s_max_speed = 0.0f;

static void stats_apply_page(void)
{
    if (st_page[0]) {
        if (s_stats_page == 0) lv_obj_clear_flag(st_page[0], LV_OBJ_FLAG_HIDDEN);
        else                   lv_obj_add_flag(st_page[0], LV_OBJ_FLAG_HIDDEN);
    }
    if (st_page[1]) {
        if (s_stats_page == 1) lv_obj_clear_flag(st_page[1], LV_OBJ_FLAG_HIDDEN);
        else                   lv_obj_add_flag(st_page[1], LV_OBJ_FLAG_HIDDEN);
    }
    if (lbl_stats_hdr) {
        lv_label_set_text(lbl_stats_hdr, (s_stats_page == 0) ? "STATS 1/2" : "STATS 2/2");
    }
}

// === НАЛАШТУВАННЯ ===
// Поки що локальний стан на дисплеї. Синхронізація з низом / NVS — наступний крок.
enum SetType { ST_TOGGLE, ST_VALUE, ST_ACTION, ST_CHOICE };

enum SetId {
    SET_LANG = 0,
    SET_BRIGHT,
    SET_SCREENSAVER,
    SET_THR_SRC,
    SET_SPEED_SRC,
    SET_ENV_SRC,
    SET_PAS_CALIB,
    SET_CALIB_ADC,
    SET_PORTAL,
    SET_AUTOLIGHT,
    SET_VESC_BT,
    SET_LOWER_BT,
    SET_BRAKE_SIG,
    SET_TURN,
    SET_POWEROFF,
    SET_SELFTEST,
    SET_VERSION,
    SET_EXIT
};

// джерело газу/гальма: 0 = дисплей шле по CAN, 1 = читає низ зі свого ADC, 2 = вимкнено (дебаг)
enum ThrSrc { SRC_DISPLAY = 0, SRC_MAIN = 1, SRC_OFF = 2 };
static const char *const src_opts[] = { "Disp", "Lower", "Off" };
// яскравість підсвітки екрана: 0 = Auto, 1 = 10%, 2 = 20%, ..., 10 = 100%
static const char *const bright_opts[] = {
    "Auto", "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%"
};
// поворотники: тимчасовий орган керування, поки нема кнопок на кермі
static const char *const turn_opts[] = { "OFF", "L", "R", "BOTH" };
// мова інтерфейсу
static const char *const lang_opts[] = { "ENG", "УКР" };
// джерело швидкості: 0 = VESC (ERPM), 1 = Датчик (GPIO14), 2 = Гібрид
static const char *const speed_opts[] = { "VESC", "Sensor", "Hybrid" };
// джерело ENV-сенсора (BME280): 0 = Auto (Disp->Lower), 1 = Disp, 2 = Lower, 3 = Mean
static const char *const env_opts[]   = { "Auto", "Disp", "Lower", "Mean" };
// таймаут скрінсейвера: 0 = OFF, 1 = 30s, 2 = 1m, 3 = 2m, 4 = 5m, 5 = 10m
static const char *const ss_opts[]    = { "OFF", "30s", "1m", "2m", "5m", "10m" };
static const uint16_t    ss_sec_tbl[] = { 0, 30, 60, 120, 300, 600 };

struct DispSettings {
    int thr_src     = SRC_DISPLAY;  // джерело газу/гальма (див. ThrSrc)
    int portal      = 0;     // captive portal
    int autolight   = 0;     // авто-світло (час / освітленість)
    int vesc_bt     = 0;     // BT-модуль VESC (GPIO на низу)
    int poweroff_ms = 1500;  // утримання MODE для вимкнення / тривалість анімації
    // Нове поле — ТІЛЬКИ В КІНЕЦЬ: disp_settings_load читає толерантно до розміру,
    // старий коротший blob лягає на початок, нове поле лишається дефолтним.
    // Прибереш поле або переставиш місцями — старі байти ляжуть у ЧУЖІ поля.
    int brake_sig   = 0;     // примусово ввімкнути стоп-сигнал на низу (тест GPIO47)
    int turn        = 0;     // поворотники: 0=off, 1=L, 2=R, 3=аварійка (блимає низ)
    // Калібрування газу та гальма для локального АЦП дисплея (GPIO3 / GPIO2):
    int disp_thr_min      = 1700;
    int disp_thr_max      = 2000;
    int disp_thr_deadband = 40;
    int disp_brk_min      = 800;
    int disp_brk_max      = 2600;
    int disp_brk_deadband = 40;
    int lang              = 0;     // 0 = ENG, 1 = UKR (ТІЛЬКИ В КІНЕЦЬ!)
    int brightness        = 0;     // 0 = Auto, 1 = 10%, 2 = 20%, ..., 10 = 100% (ТІЛЬКИ В КІНЕЦЬ!)
    int speed_src         = 0;     // 0 = VESC, 1 = Sensor, 2 = Hybrid (ТІЛЬКИ В КІНЕЦЬ!)
    int lower_bt          = 1;     // 0 = off, 1 = on (BLE низу, ТІЛЬКИ В КІНЕЦЬ!)
    int env_src           = 0;     // 0 = Auto, 1 = Display, 2 = Lower, 3 = Mean (ТІЛЬКИ В КІНЕЦЬ!)
    int ss_timeout        = 2;     // 0=OFF, 1=30s, 2=1m, 3=2m, 4=5m, 5=10m (ТІЛЬКИ В КІНЕЦЬ!)
};
static DispSettings g_set;

struct SetItem {
    SetId       id;
    const char *name_en;
    const char *name_uk;
    SetType     type;
    int        *val;
    int         vmin, vmax, vstep;
    const char *unit;
    const char *const *opts;   // для ST_CHOICE
    int         nopts;
};
static SetItem s_items[] = {
    { SET_LANG,        "Language",      "Мова",          ST_CHOICE, &g_set.lang,        0, 1,    1,   "",   lang_opts,   2 },
    { SET_BRIGHT,      "Brightness",    "Яскравість",    ST_CHOICE, &g_set.brightness,  0, 10,   1,   "",   bright_opts, 11 },
    { SET_SCREENSAVER, "Screensaver",   "Скрінсейвер",   ST_CHOICE, &g_set.ss_timeout,  0, 5,    1,   "",   ss_opts,     6 },
    { SET_THR_SRC,     "Throttle src",  "Джерело газу",  ST_CHOICE, &g_set.thr_src,     0, 2,    1,   "",   src_opts,    3 },
    { SET_SPEED_SRC, "Speed src",     "Спідометр",     ST_CHOICE, &g_set.speed_src,   0, 2,    1,   "",   speed_opts,  3 },
    { SET_ENV_SRC,   "ENV sensor",    "Датчик ENV",    ST_CHOICE, &g_set.env_src,     0, 3,    1,   "",   env_opts,    4 },
    { SET_PAS_CALIB, "PAS calib",     "Калібр. PAS",   ST_ACTION, nullptr,            0, 0,    0,   "",   nullptr,     0 },
    { SET_CALIB_ADC, "Calib ADC",     "Калібр. ручок", ST_ACTION, nullptr,            0, 0,    0,   "",   nullptr,     0 },
    { SET_PORTAL,    "WiFi Portal",   "Веб-портал",    ST_TOGGLE, &g_set.portal,      0, 1,    1,   "",   nullptr,     0 },
    { SET_AUTOLIGHT, "Auto lights",   "Авто-світло",   ST_TOGGLE, &g_set.autolight,   0, 1,    1,   "",   nullptr,     0 },
    { SET_VESC_BT,   "VESC BT",       "VESC BT",       ST_TOGGLE, &g_set.vesc_bt,     0, 1,    1,   "",   nullptr,     0 },
    { SET_LOWER_BT,  "Lower BT",      "Bluetooth низу", ST_TOGGLE, &g_set.lower_bt,   0, 1,    1,   "",   nullptr,     0 },
    { SET_BRAKE_SIG, "Brake sig",     "Стоп-сигнал",   ST_TOGGLE, &g_set.brake_sig,   0, 1,    1,   "",   nullptr,     0 },
    { SET_TURN,      "Turn sig",      "Поворотники",   ST_CHOICE, &g_set.turn,        0, 3,    1,   "",   turn_opts,   4 },
    { SET_POWEROFF,  "Poweroff hold", "Утрим. вимк.",  ST_VALUE,  &g_set.poweroff_ms, 500, 5000, 250, "ms", nullptr,   0 },
    { SET_SELFTEST,  "Display test",  "Тест екрана",   ST_ACTION, nullptr,            0, 0,    0,   "",   nullptr,     0 },
    { SET_VERSION,   "Version info",  "Версії",        ST_ACTION, nullptr,            0, 0,    0,   "",   nullptr,     0 },
    { SET_EXIT,      "Exit",          "Вихід",         ST_ACTION, nullptr,            0, 0,    0,   "",   nullptr,     0 },
};
#define N_SET ((int)(sizeof(s_items) / sizeof(s_items[0])))
static lv_obj_t *s_rows[N_SET];
static lv_obj_t *s_vals[N_SET];
static int  s_cursor  = 0;
static bool s_editing = false;
static int64_t s_vesc_bt_local_ms = 0; // анти-гонка 600 мс після ручного перемикання VESC BT у меню

// джерело газу/гальма для controls_tx_task (0=display, 1=main, 2=off)
// ── NVS для DispSettings (весь блок одним blob) ──────────────────────────────
// Клампи після читання. Толерантний memcpy може принести значення поза діапазоном
// (напр. якщо структуру колись переставлять), а settings_refresh() індексує opts[]
// БЕЗ перевірки — thr_src поза 0..2 дав би вихід за межі масиву й падіння на вході
// в меню. Межі беремо з ТАБЛИЦІ МЕНЮ, щоб діапазони не жили у двох місцях.
static void disp_settings_sanitize(void) {
    for (int i = 0; i < N_SET; i++) {
        SetItem &it = s_items[i];
        if (!it.val) continue;                       // ACTION-пункти без значення
        if (*it.val < it.vmin) *it.val = it.vmin;
        if (*it.val > it.vmax) *it.val = it.vmax;
        // окремо для CHOICE: індексуємо opts[], тож вихід за nopts недопустимий
        // навіть якщо vmax колись розійдеться з довжиною списку
        if (it.type == ST_CHOICE && it.nopts > 0 && *it.val >= it.nopts) *it.val = 0;
    }
    // Клампимо 6 полів калібрування АЦП дисплея
    auto clamp_i = [](int &v, int lo, int hi) { if (v < lo) v = lo; if (v > hi) v = hi; };
    clamp_i(g_set.disp_thr_min, 0, 4095);
    clamp_i(g_set.disp_thr_max, 0, 4095);
    clamp_i(g_set.disp_thr_deadband, 0, 1000);
    clamp_i(g_set.disp_brk_min, 0, 4095);
    clamp_i(g_set.disp_brk_max, 0, 4095);
    clamp_i(g_set.disp_brk_deadband, 0, 1000);
}

// Читаємо ТОЛЕРАНТНО до розміру: старий коротший blob лягає на початок структури,
// нові поля лишаються дефолтними — тож додавання пункту меню більше НЕ скидає
// решту налаштувань (раніше `nvs_get_blob` просто відмовляв на іншому розмірі).
// ⚠ Ціна: сувора версія при розбіжності падала в дефолти, тобто fail-safe. Ця —
// натягує старі байти на нову структуру, і це коректно ЛИШЕ доки поля тільки
// дописуються в кінець. Та сама дисципліна, що у `loadStats` на низу.
static void disp_apply_brightness(void) {
    if (g_set.brightness <= 0) {
        backlight_set_auto(true);
    } else {
        backlight_set_auto(false);
        backlight_set((uint8_t)(g_set.brightness * 10));
    }
}

static void disp_apply_screensaver(void) {
    int idx = g_set.ss_timeout;
    if (idx < 0 || idx >= (int)(sizeof(ss_sec_tbl) / sizeof(ss_sec_tbl[0]))) idx = 2;
    screensaver_set_timeout(ss_sec_tbl[idx]);
}

static void disp_settings_load(void) {
    nvs_handle_t h;
    if (nvs_open("disp", NVS_READONLY, &h) != ESP_OK) return;   // ще не збережено -> дефолти

    // Перший виклик із NULL — дізнатись розмір. Читаємо у ТИМЧАСОВИЙ буфер, а не
    // одразу в g_set: якщо збережений blob ДОВШИЙ за структуру, nvs_get_blob у
    // малий буфер поверне INVALID_LENGTH і не прочитає нічого.
    size_t stored = 0;
    if (nvs_get_blob(h, "set", NULL, &stored) == ESP_OK && stored > 0) {
        uint8_t *buf = (uint8_t *)calloc(1, stored);
        if (buf) {
            size_t rd = stored;
            if (nvs_get_blob(h, "set", buf, &rd) == ESP_OK) {
                size_t nsz = (rd < sizeof(g_set)) ? rd : sizeof(g_set);
                nsz -= nsz % sizeof(int);      // не тягнути «пів-поля», якщо колись зміняться типи
                memcpy(&g_set, buf, nsz);      // решта полів лишається дефолтною
            }
            free(buf);
        } else {
            ESP_LOGW("UI", "нема купи під %u Б налаштувань — лишаємось на дефолтах",
                     (unsigned)stored);
        }
    }
    nvs_close(h);

    disp_settings_sanitize();
    // Тимчасові перемикачі НЕ відновлюємо на старті (завжди з OFF — джерело істини Lower)
    g_set.portal    = 0;
    g_set.vesc_bt   = 0;
    g_set.turn      = 0;
    g_set.brake_sig = 0;
    disp_apply_brightness();
    disp_apply_screensaver();

    CtrlCalib cc = {
        .thr_min = g_set.disp_thr_min,
        .thr_max = g_set.disp_thr_max,
        .thr_deadband = g_set.disp_thr_deadband,
        .brk_min = g_set.disp_brk_min,
        .brk_max = g_set.disp_brk_max,
        .brk_deadband = g_set.disp_brk_deadband
    };
    controls_set_calib(cc);
    // На старті НЕ шлемо SETTINGS_WR у CAN, щоб не перезаписувати NVS на Lower
    // (та не викликати twai_transmit до can_link_start()).
}
static void disp_settings_save(void) {
    disp_apply_brightness();
    disp_apply_screensaver();
    // Негайно передаємо новий стан авто-світла, спідометра та ENV на нижню плату
    uint8_t buf[8];
    ebt_settings_wr_t sw = { (uint8_t)EBT_SET_AUTOLIGHT, (uint32_t)(g_set.autolight != 0) };
    ebt_settings_wr_pack(buf, &sw);
    can_send_std(EBT_ID_SETTINGS_WR, buf);

    ebt_settings_wr_t sw_spd = { (uint8_t)EBT_SET_SPEED_SRC, (uint32_t)(g_set.speed_src + 1) };
    ebt_settings_wr_pack(buf, &sw_spd);
    can_send_std(EBT_ID_SETTINGS_WR, buf);

    ebt_settings_wr_t sw_bt = { (uint8_t)EBT_SET_LOWER_BT, (uint32_t)(g_set.lower_bt != 0) };
    ebt_settings_wr_pack(buf, &sw_bt);
    can_send_std(EBT_ID_SETTINGS_WR, buf);

    ebt_settings_wr_t sw_env = { (uint8_t)EBT_SET_ENV_SRC, (uint32_t)g_set.env_src };
    ebt_settings_wr_pack(buf, &sw_env);
    can_send_std(EBT_ID_SETTINGS_WR, buf);

    // Не зберігаємо тимчасові стани (portal/vesc_bt/turn/brake_sig) у флеш NVS
    DispSettings to_save = g_set;
    to_save.portal    = 0;
    to_save.vesc_bt   = 0;
    to_save.turn      = 0;
    to_save.brake_sig = 0;

    nvs_handle_t h;
    if (nvs_open("disp", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "set", &to_save, sizeof(to_save));
    nvs_commit(h);
    nvs_close(h);
}

int ui_get_thr_src(void) { return g_set.thr_src; }
int ui_get_portal(void)  { return g_set.portal; }
int ui_get_vesc_bt(void) { return g_set.vesc_bt; }
int ui_get_lower_bt(void) { return g_set.lower_bt; }
void ui_set_lower_bt(int val) {
    if (!lvgl_port_lock(100)) return;
    g_set.lower_bt = (val != 0);
    disp_settings_save();
    if (s_screen == 2) settings_refresh();
    lvgl_port_unlock();
}
int ui_get_brake_sig(void) { return g_set.brake_sig; }
int ui_get_turn(void)      { return g_set.turn; }
int ui_get_brightness(void) { return g_set.brightness; }
void ui_set_brightness(int choice) {
    if (!lvgl_port_lock(100)) return;
    if (choice < 0) choice = 0;
    if (choice > 10) choice = 10;
    g_set.brightness = choice;
    disp_apply_brightness();
    disp_apply_screensaver();
    disp_settings_save();
    if (s_screen == 2) settings_refresh();
    lvgl_port_unlock();
}
int ui_get_speed_src(void) { return g_set.speed_src; }
void ui_set_speed_src(int choice) {
    if (!lvgl_port_lock(100)) return;
    if (choice < 0) choice = 0;
    if (choice > 2) choice = 2;
    g_set.speed_src = choice;
    disp_settings_save();
    if (s_screen == 2) settings_refresh();
    lvgl_port_unlock();
}
int ui_get_env_src(void) { return g_set.env_src; }
void ui_set_env_src(int choice) {
    if (!lvgl_port_lock(100)) return;
    if (choice < 0) choice = 0;
    if (choice > 3) choice = 3;
    g_set.env_src = choice;
    disp_settings_save();
    if (s_screen == 2) settings_refresh();
    lvgl_port_unlock();
}
void ui_set_disp_calib(const CtrlCalib &c) {
    g_set.disp_thr_min      = c.thr_min;
    g_set.disp_thr_max      = c.thr_max;
    g_set.disp_thr_deadband = c.thr_deadband;
    g_set.disp_brk_min      = c.brk_min;
    g_set.disp_brk_max      = c.brk_max;
    g_set.disp_brk_deadband = c.brk_deadband;
    controls_set_calib(c);
    disp_settings_save();
}
bool ui_is_calib_active(void) { return (s_screen == 5); }

void ui_handle_remote_setting(uint8_t key, uint32_t val)
{
    if (!lvgl_port_lock(100)) return;
    bool changed = false;
    switch (key) {
    case EBT_SET_THR_SRC:
        if (g_set.thr_src != (int)val) { g_set.thr_src = (int)val; changed = true; }
        break;
    case EBT_SET_PORTAL:
        if (g_set.portal != (int)val) { g_set.portal = (int)val; changed = true; }
        break;
    case EBT_SET_VESC_BT:
        if (g_set.vesc_bt != (int)val) { g_set.vesc_bt = (int)val; changed = true; }
        break;
    case EBT_SET_LOWER_BT:
        if (g_set.lower_bt != (int)val) { g_set.lower_bt = (int)val; changed = true; }
        break;
    case EBT_SET_AUTOLIGHT:
        if (g_set.autolight != (int)val) { g_set.autolight = (int)val; changed = true; }
        break;
    case EBT_SET_SPEED_SRC: {
        int spd = (val > 0) ? (int)(val - 1) : 0;
        if (g_set.speed_src != spd) { g_set.speed_src = spd; changed = true; }
        break;
    }
    case EBT_SET_BRAKE_SIG:
        if (g_set.brake_sig != (int)val) { g_set.brake_sig = (int)val; changed = true; }
        break;
    case EBT_SET_TURN:
        if (g_set.turn != (int)val) { g_set.turn = (int)val; changed = true; }
        break;
    case EBT_SET_ENV_SRC: {
        int es = (val <= EBT_ENV_SRC_MEAN) ? (int)val : 0;
        if (g_set.env_src != es) { g_set.env_src = es; changed = true; }
        break;
    }
    default:
        break;
    }

    disp_settings_sanitize();
    controls_sync_cached_settings(key, val);

    if (changed) {
        // Зберігаємо в NVS без зворотного відлуння SETTINGS_WR на CAN і без тимчасових прапорців
        DispSettings to_save = g_set;
        to_save.portal    = 0;
        to_save.vesc_bt   = 0;
        to_save.turn      = 0;
        to_save.brake_sig = 0;
        nvs_handle_t h;
        if (nvs_open("disp", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_blob(h, "set", &to_save, sizeof(to_save));
            nvs_commit(h);
            nvs_close(h);
        }
        if (s_screen == 2) {
            settings_refresh();
        }
    }
    lvgl_port_unlock();
}


static lv_obj_t* mk_label(lv_obj_t* p, const lv_font_t* font, lv_color_t color,
                          lv_align_t align, int x, int y, const char* txt)
{
    lv_obj_t* l = lv_label_create(p);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, txt);
    lv_obj_align(l, align, x, y);
    return l;
}

static lv_obj_t* mk_badge(lv_obj_t *parent, int w, int h, lv_align_t align, int x, int y, lv_color_t border_col, lv_color_t bg_col)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_align(b, align, x, y);
    lv_obj_set_style_radius(b, 4, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, border_col, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, bg_col, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

static inline void show(lv_obj_t* o, bool v)
{
    if (v) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else   lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static const char* fault_str(uint8_t code) {
    switch (code) {
        case 0: return "OK";
        case 1: return "OVERVOLT";
        case 2: return "UNDERVOLT";
        case 3: return "DRV FAULT";
        case 4: return "OVERCURR";
        case 5: return "FET HOT";
        case 6: return "MOT HOT";
        case 7: return "GATE HI";
        case 8: return "GATE LO";
        case 9: return "MCU UVLO";
        case 10: return "WATCHDOG";
        case 100: return "NO VESC";
        case 101: return "SPD SENS";
        case 102: return "NO SD CARD";
        case 103: return "SD ERR";
        default: return "FAULT";
    }
}

// ── тік оновлення (30 Гц): перевіряємо щотіку, перемальовуємо лише ЗМІНЕНЕ ───────
static void ui_tick_cb(lv_timer_t *t)
{
    DisplayRxData rx = display_rx_copy();
    bool online = can_link_lower_online();

    // Dev mock override / live dynamic simulation
    dev_mock_tick();
    if (dev_mock_is_active()) {
        online = true;
        dev_mock_apply(rx);
    }

    char buf[24];

    // ставимо текст ЛИШЕ якщо змінився (інакше LVGL дарма інвалідовує й перемальовує).
    // Це і є вся оптимізація: дешеві snprintf/strcmp щотіку, дорогий редрав — лише на зміну.
    auto setl = [](lv_obj_t* l, char* cache, const char* txt){
        if (strcmp(cache, txt) != 0) { strcpy(cache, txt); lv_label_set_text(l, txt); }
    };

    // ── OTA UI watchdog (без окремих FreeRTOS задач і без дедлоків) ──
    if (can_ota_ui_tick()) {
        return;
    }

    // ── оновлення стану модального вікна BT ──
    // Поки активна модалка BT — будимо екран і не перемальовуємо дашборд під нею (усуває мерехтіння і гальма)
    if (ui_bt_modal_tick(rx)) {
        screensaver_wake();
        return;
    }

    // ── лінк (миттєво) ──
    static char c_link[8] = "";
    const char* lk = online ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE;
    if (strcmp(c_link, lk) != 0) { strcpy(c_link, lk);
        lv_label_set_text(ic_link, lk);
        lv_obj_set_style_text_color(ic_link, online ? COL_GREEN : COL_RED, 0); }

    // ── годинник ──
    static char c_clock[8] = "";
    if (online) snprintf(buf, sizeof(buf), "%02d:%02d", rx.hour, rx.min); else snprintf(buf, sizeof(buf), "--:--");
    setl(lbl_clock, c_clock, buf);

    // ── ШВИДКІСТЬ: інтерполяція щотіку, великий шрифт перемалюється лише на зміну цифри ──
    static float disp_speed = 0.0f;
    static char c_speed[16] = "";
    if (online) {
        disp_speed += (rx.speed_kmh - disp_speed) * 0.45f;   // вище = жвавіше доганяє (менше лагу)
        snprintf(buf, sizeof(buf), "%.0f", disp_speed);
    } else { disp_speed = 0.0f; snprintf(buf, sizeof(buf), "--"); }
    setl(lbl_speed, c_speed, buf);

    // ── батарея (bar чіпаємо лише на зміну %) ──
    static int last_soc = -1; static char c_bat[8] = "";
    int soc = online ? rx.soc_pct : 0;
    if (soc != last_soc) {
        last_soc = soc;
        lv_bar_set_value(bar_bat, soc, LV_ANIM_ON);
        lv_obj_set_style_bg_color(bar_bat, (soc > 50) ? COL_GREEN : (soc > 20) ? COL_YELLOW : COL_RED, LV_PART_INDICATOR);
    }
    if (online) snprintf(buf, sizeof(buf), "%d%%", soc); else snprintf(buf, sizeof(buf), "--%%");
    setl(lbl_bat_pct, c_bat, buf);

    // ── режим (миттєво — це важливо для відгуку кнопок; колір оновлюємо лише при зміні) ──
    static char c_mode[12] = "";
    static int  c_mode_col = -1;
    int mode_col = (rx.ride_mode == 6) ? 1 : 0;
    if (rx.ride_mode == 0)      snprintf(buf, sizeof(buf), "MODE  N");
    else if (rx.ride_mode == 6) snprintf(buf, sizeof(buf), "MODE  R");
    else                        snprintf(buf, sizeof(buf), "MODE  %d", rx.ride_mode);
    if (mode_col != c_mode_col) {
        c_mode_col = mode_col;
        lv_obj_set_style_text_color(lbl_mode, mode_col ? COL_ORANGE : COL_CYAN, 0);
    }
    setl(lbl_mode, c_mode, buf);

    // ── потужність / струм (рекуперація < -5 Вт підсвічується зеленим) ──
    static char c_power[24] = "";
    static int  c_power_regen = -1;
    int is_regen = (online && rx.power_w < -5) ? 1 : 0;
    if (is_regen != c_power_regen) {
        c_power_regen = is_regen;
        lv_obj_set_style_text_color(lbl_power, is_regen ? COL_GREEN : COL_GRAY, 0);
    }
    if (online) snprintf(buf, sizeof(buf), "%d W   %.1f A", rx.power_w, rx.motor_current_a);
    else        snprintf(buf, sizeof(buf), "-- W   -- A");
    setl(lbl_power, c_power, buf);

    // ── нижня сітка ──
    static char c_trip[24]="", c_volt[12]="", c_odo[24]="", c_erpm[16]="";
    if (online) snprintf(buf, sizeof(buf), "TRIP %.1f km", rx.trip_dm / 100.0f); else snprintf(buf, sizeof(buf), "TRIP -- km");
    setl(lbl_trip, c_trip, buf);
    if (online) snprintf(buf, sizeof(buf), "%.1f V", rx.voltage_v); else snprintf(buf, sizeof(buf), "-- V");
    setl(lbl_volt, c_volt, buf);
    if (online) snprintf(buf, sizeof(buf), "ODO %.0f km", rx.odo_m / 1000.0f); else snprintf(buf, sizeof(buf), "ODO -- km");
    setl(lbl_odo, c_odo, buf);
    if (online) snprintf(buf, sizeof(buf), "%ld rpm", (long)rx.erpm); else snprintf(buf, sizeof(buf), "-- rpm");
    setl(lbl_erpm, c_erpm, buf);

    // ── портал: підганяємо пункт меню під РЕАЛЬНИЙ стан низу ──
    // (низ міг сам погасити портал — напр. кнопка "Зберегти та вимкнути" у веб-формі,
    //  або відмовити в піднятті, якщо ми рухаємось)
    if (online) {
        static bool portal_seen = false;
        if (portal_seen != rx.portal_on) {
            portal_seen = rx.portal_on;
            if (g_set.portal != (int)rx.portal_on) {
                g_set.portal = rx.portal_on ? 1 : 0;
                controls_sync_cached_settings(EBT_SET_PORTAL, (uint32_t)g_set.portal);
                if (s_screen == 2) settings_refresh();
            }
        }
    }

    // ── екран статистики: оновлюємо завжди (dirty-check; коли схований — майже безкоштовно) ──
    if (online && rx.speed_kmh > s_max_speed) s_max_speed = rx.speed_kmh;
    static char cs_trip[20]="", cs_odo[20]="", cs_max[16]="", cs_time[16]="";
    static char cs_tfm[20]="", cs_env[24]="", cs_press[16]="", cs_volt[12]="", cs_duty[12]="", cs_fault[24]="";

    snprintf(buf, sizeof(buf), "%.1f km",  rx.trip_dm / 100.0f); setl(st_trip, cs_trip, buf);
    snprintf(buf, sizeof(buf), "%.0f km",  rx.odo_m / 1000.0f);  setl(st_odo,  cs_odo,  buf);
    snprintf(buf, sizeof(buf), "%.0f km/h", s_max_speed);        setl(st_max,  cs_max,  buf);

    // Час У РУСІ / з PAS за поїздку
    snprintf(buf, sizeof(buf), "%d:%02d", rx.trip_min / 60, rx.trip_min % 60);
    setl(st_time, cs_time, buf);

    if (online) snprintf(buf, sizeof(buf), "%.0f / %.0f C", rx.t_fet, rx.t_mot);
    else        snprintf(buf, sizeof(buf), "-- / -- C");
    setl(st_tfet_mot, cs_tfm, buf);

    bool env_ok = false;
    float env_t = 0.0f, env_p = 0.0f;
    unsigned env_h = 0;
    uint8_t env_badge = EBT_ENV_ACTIVE_NONE;

    if (online && rx.env_valid) {
        env_ok = true;
        env_t = rx.t_amb;
        env_p = rx.press_hpa;
        env_h = (unsigned)rx.humidity;
        env_badge = rx.env_src_active;
    } else if (g_set.env_src != EBT_ENV_SRC_LOWER) {
        float dt = 0.0f, dp = 0.0f, dh = 0.0f;
        if (disp_bme280_get_data(&dt, &dp, &dh)) {
            env_ok = true;
            env_t = dt;
            env_p = dp;
            env_h = (unsigned)lroundf(fminf(100.0f, fmaxf(0.0f, dh)));
            env_badge = EBT_ENV_ACTIVE_DISP;
        }
    }

    if (st_env_cap) {
        static char cs_env_cap[16] = "";
        const char *cap = "ENV";
        if (env_ok) {
            if      (env_badge == EBT_ENV_ACTIVE_DISP) cap = "ENV [D]";
            else if (env_badge == EBT_ENV_ACTIVE_LWR)  cap = "ENV [L]";
            else if (env_badge == EBT_ENV_ACTIVE_MEAN) cap = "ENV [M]";
        }
        setl(st_env_cap, cs_env_cap, cap);
    }

    if (env_ok) snprintf(buf, sizeof(buf), "%.1fC %u%%", env_t, env_h);
    else        snprintf(buf, sizeof(buf), "NA");
    setl(st_env, cs_env, buf);

    if (env_ok && env_p > 300.0f) snprintf(buf, sizeof(buf), "%.0f hPa", env_p);
    else                          snprintf(buf, sizeof(buf), "NA");
    setl(st_press, cs_press, buf);

    float lux = 0.0f;
    static char cs_light[16] = "";
    if (veml7700_get_lux(&lux)) {
        if (lux >= 1000.0f) snprintf(buf, sizeof(buf), "%.1f klx", lux / 1000.0f);
        else                snprintf(buf, sizeof(buf), "%.0f lx", lux);
    } else {
        snprintf(buf, sizeof(buf), "NA");
    }
    setl(st_light, cs_light, buf);
    if (st_light_cap) {
        static int s_last_light_lang = -1;
        if (s_last_light_lang != g_set.lang) {
            s_last_light_lang = g_set.lang;
            lv_label_set_text(st_light_cap, (g_set.lang == 1) ? "СВІТЛО" : "LIGHT");
        }
    }

    if (online) snprintf(buf, sizeof(buf), "%.1f V", rx.voltage_v);
    else        snprintf(buf, sizeof(buf), "-- V");
    setl(st_volt, cs_volt, buf);

    if (online) snprintf(buf, sizeof(buf), "%.0f%%", rx.duty * 100.0f);
    else        snprintf(buf, sizeof(buf), "--%%");
    setl(st_duty, cs_duty, buf);

    static uint8_t last_fc = 255;
    static int last_on = -1;
    if ((int)online != last_on || rx.fault_code != last_fc) {
        last_on = (int)online;
        last_fc = rx.fault_code;
        if (!online) {
            lv_obj_set_style_text_color(st_fault, COL_RED, 0);
            if (st_fault_cap) {
                lv_label_set_text(st_fault_cap, "LINK");
                lv_obj_set_style_text_color(st_fault_cap, COL_RED, 0);
            }
        } else if (rx.fault_code == 0) {
            lv_obj_set_style_text_color(st_fault, COL_GREEN, 0);
            if (st_fault_cap) {
                lv_label_set_text(st_fault_cap, "STATUS");
                lv_obj_set_style_text_color(st_fault_cap, COL_GRAY, 0);
            }
        } else {
            lv_obj_set_style_text_color(st_fault, COL_RED, 0);
            if (st_fault_cap) {
                lv_label_set_text(st_fault_cap, "FAULT");
                lv_obj_set_style_text_color(st_fault_cap, COL_RED, 0);
            }
        }
    }

    if (!online) {
        snprintf(buf, sizeof(buf), "NO LINK");
    } else if (rx.fault_code == 0) {
        snprintf(buf, sizeof(buf), "OK");
    } else {
        snprintf(buf, sizeof(buf), "%s (%u)", fault_str(rx.fault_code), (unsigned)rx.fault_code);
    }
    setl(st_fault, cs_fault, buf);

    if (lbl_stats_hint) {
        static int last_sd_warn = -1;
        int sd_warn = (online && rx.fault_code == 102) ? 1 : ((online && rx.fault_code == 103) ? 2 : 0);
        if (sd_warn != last_sd_warn) {
            last_sd_warn = sd_warn;
            if (sd_warn == 1) {
                lv_label_set_text(lbl_stats_hint, "NO SD CARD");
                lv_obj_set_style_text_color(lbl_stats_hint, COL_RED, 0);
            } else if (sd_warn == 2) {
                lv_label_set_text(lbl_stats_hint, "SD CARD ERR");
                lv_obj_set_style_text_color(lbl_stats_hint, COL_RED, 0);
            } else {
                lv_label_set_text(lbl_stats_hint, "+/- page | MODE next");
                lv_obj_set_style_text_color(lbl_stats_hint, COL_GRAY, 0);
            }
        }
    }

    // ── STATS сторінка 2: TIME, DATE (+ день тижня), GPS, WI-FI, PAS ──
    static char cs_rtc_time[16] = "", cs_rtc_date[24] = "", cs_gps[16] = "", cs_wifi[24] = "", cs_pas[16] = "";
    bool rtc_has_date = (online && rx.month >= 1 && rx.month <= 12 && rx.date >= 1 && rx.date <= 31);
    if (rtc_has_date) {
        snprintf(buf, sizeof(buf), "%02u:%02u:%02u", rx.hour, rx.min, rx.sec);
    } else {
        snprintf(buf, sizeof(buf), "--:--:--");
    }
    setl(st_rtc_time, cs_rtc_time, buf);

    if (rtc_has_date) {
        static const char *DOW_EN[] = { "?", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
        static const char *DOW_UA[] = { "?", "Пн",  "Вт",  "Ср",  "Чт",  "Пт",  "Сб",  "Нд"  };
        const char *dw = (rx.dow >= 1 && rx.dow <= 7) ? ((g_set.lang == 1) ? DOW_UA[rx.dow] : DOW_EN[rx.dow]) : "?";
        snprintf(buf, sizeof(buf), "%02u.%02u.%02u %s", rx.date, rx.month, rx.year, dw);
    } else {
        snprintf(buf, sizeof(buf), "--.--.--");
    }
    setl(st_rtc_date, cs_rtc_date, buf);

    if (st_gps) {
        static int last_gps_st = -1;
        int cur_gps_st = online ? (int)rx.gps_state : -2;
        if (cur_gps_st != last_gps_st) {
            last_gps_st = cur_gps_st;
            if (cur_gps_st == EBT_GPS_STATE_OK)          lv_obj_set_style_text_color(st_gps, COL_GREEN, 0);
            else if (cur_gps_st == EBT_GPS_STATE_NO_FIX) lv_obj_set_style_text_color(st_gps, COL_YELLOW, 0);
            else                                         lv_obj_set_style_text_color(st_gps, COL_GRAY, 0);
        }
        if (!online || rx.gps_state == EBT_GPS_STATE_NA) {
            snprintf(buf, sizeof(buf), "NA");
        } else if (rx.gps_state == EBT_GPS_STATE_NO_FIX) {
            snprintf(buf, sizeof(buf), "NO FIX");
        } else {
            if (rx.gps_sats > 0) snprintf(buf, sizeof(buf), "OK (%u)", (unsigned)rx.gps_sats);
            else                 snprintf(buf, sizeof(buf), "OK");
        }
        setl(st_gps, cs_gps, buf);
    }

    if (st_wifi) {
        static int last_wifi_st = -1;
        int cur_wifi_st = 0;
        if (!online) {
            snprintf(buf, sizeof(buf), "--");
            cur_wifi_st = 0;
        } else if (rx.portal_on) {
            snprintf(buf, sizeof(buf), "AP");
            cur_wifi_st = 1;
        } else if (rx.wifi_sta_on) {
            if (rx.wifi_sta_ip_ok) {
                snprintf(buf, sizeof(buf), ".%u.%u", rx.wifi_ip[2], rx.wifi_ip[3]);
                cur_wifi_st = 2;
            } else {
                snprintf(buf, sizeof(buf), "STA...");
                cur_wifi_st = 3;
            }
        } else {
            snprintf(buf, sizeof(buf), "OFF");
            cur_wifi_st = 0;
        }
        if (cur_wifi_st != last_wifi_st) {
            last_wifi_st = cur_wifi_st;
            lv_color_t c = (cur_wifi_st == 1) ? COL_CYAN :
                           (cur_wifi_st == 2) ? COL_WHITE :
                           (cur_wifi_st == 3) ? COL_YELLOW : COL_GRAY;
            lv_obj_set_style_text_color(st_wifi, c, 0);
        }
        setl(st_wifi, cs_wifi, buf);
    }

    if (st_pas) {
        if (online && (rx.ind_flags & IND_PAS)) {
            snprintf(buf, sizeof(buf), "%.0f rpm", rx.pas_cadence_rpm);
        } else if (online) {
            snprintf(buf, sizeof(buf), "OFF");
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        setl(st_pas, cs_pas, buf);
    }

    // ── статус-іконки у статус-рядку ──
    uint8_t f = rx.ind_flags;
    show(ic_vesc,   online && !rx.vesc_online);   // нижня є, а VESC мовчить
    {
        static int s_wifi_tick = 0;
        static int s_wifi_vis  = -1; // 0=off, 1=portal_cyan, 2=sta_white, 3=sta_gray
        s_wifi_tick++;
        int vis = 0;
        if (online && rx.portal_on) {
            vis = 1;
        } else if (online && rx.wifi_sta_on) {
            vis = (rx.wifi_sta_ip_ok || (s_wifi_tick % 20 < 10)) ? 2 : 3;
        }
        if (vis != s_wifi_vis) {
            s_wifi_vis = vis;
            if (vis == 0) {
                show(ic_portal, false);
            } else {
                show(ic_portal, true);
                lv_obj_set_style_text_color(ic_portal,
                    (vis == 1) ? COL_CYAN : (vis == 2 ? COL_WHITE : COL_GRAY), 0);
            }
        }
    }
    // Синхронізація пункту меню "VESC BT" з реальним станом PIN_VESC_BT_EN на нижній платі
    // (джерело істини — Lower @ 10 Гц; 600 мс пауза після локального кліку, щоб не скинути свіжу команду)
    if (online && rx.indic_seen) {
        int64_t now_vbt_ms = esp_timer_get_time() / 1000;
        if (now_vbt_ms - s_vesc_bt_local_ms > 600) {
            int real_vbt = rx.vesc_bt_on ? 1 : 0;
            if (g_set.vesc_bt != real_vbt) {
                g_set.vesc_bt = real_vbt;
                controls_sync_cached_settings(EBT_SET_VESC_BT, (uint32_t)real_vbt);
                if (s_screen == 2) settings_refresh();
            }
        }
    }
    // ── Blackbox таймер + блимаюче червоне коло REC у статус-барі ──
    // Синхронізуємо з авторитетним станом Lower @ 10 Гц (600 мс анти-гонка після кліку MODE)
    {
        int64_t now_bb_ms = esp_timer_get_time() / 1000;
        if (online && rx.indic_seen && (now_bb_ms - s_bb_local_ms > 600)) {
            if (rx.bb_active != s_bb_rec_active) {
                s_bb_rec_active = rx.bb_active;
                if (s_bb_rec_active) {
                    s_bb_end_ms = now_bb_ms + (int64_t)rx.bb_rem_s * 1000LL;
                }
                if (s_screen == 4) dev_refresh();
                if (s_screen == 8) blackbox_refresh();
            } else if (s_bb_rec_active && rx.bb_rem_s > 0) {
                s_bb_end_ms = now_bb_ms + (int64_t)rx.bb_rem_s * 1000LL;
            }
        }
        if (s_bb_rec_active) {
            if (now_bb_ms >= s_bb_end_ms) {
                s_bb_rec_active = false;
                if (ic_bb_rec) show(ic_bb_rec, false);
                if (s_screen == 4) dev_refresh();
                if (s_screen == 8) blackbox_refresh();
            } else if (ic_bb_rec) {
                show(ic_bb_rec, true);
                bool blink_on = ((now_bb_ms / 500) % 2) == 0;
                lv_obj_set_style_bg_opa(ic_bb_rec, blink_on ? LV_OPA_COVER : LV_OPA_20, 0);
            }
        } else if (ic_bb_rec) {
            show(ic_bb_rec, false);
        }
    }

    show(ic_vesc_bt, online && (rx.vesc_bt_on || dev_mock_statbar_all()));    // VESC BT фактично увімкнено (літера V)
    show(ic_fault,  online && (rx.fault_code != 0));

    // ── Bluetooth іконка у статус-рядку ──
    static int s_bt_tick = 0;
    static int s_bt_last_state = -1;
    static int s_bt_last_arrow_phase = -1;
    s_bt_tick++;

    // Синхронізація пункту меню "Lower BT" з реальним станом BLE на нижній платі
    // (щоб при вмиканні магнітом/Холлом або з застосунку меню завжди показувало правду)
    if (online && rx.bt_status_seen) {
        int real_bt = (rx.bt_status != 4) ? 1 : 0;
        if (g_set.lower_bt != real_bt) {
            g_set.lower_bt = real_bt;
            if (s_screen == 2) settings_refresh();
        }
    }

    // Стан BT: 0=off, 1=ready/adv, 2=pairing A, 3=pairing B, 4=connected
    int bt_state = 0;
    bool bt_activity = false;

    if (online && rx.bt_status != 4) {
        if (rx.bt_status == 1) {
            // Сполучення: спокійне повільне миготіння Жовтий / Блакитний (~1 Гц)
            bt_state = (s_bt_tick % 30 < 15) ? 2 : 3;
        } else if (rx.bt_status == 2 || rx.bt_client_count > 0) {
            // Підключено: спокійний постійний синій (основний символ НЕ блимає)
            bt_state = 4;
            bt_activity = (rx.bt_activity == 1);
        } else {
            // BT увімкнено (Advertising / очікує підключення): спокійний сірий
            bt_state = 1;
        }
    }

    if (bt_state != s_bt_last_state) {
        s_bt_last_state = bt_state;
        if (bt_state == 0) {
            show(box_bt, false);
        } else {
            show(box_bt, true);
            switch (bt_state) {
                case 1: lv_obj_set_style_text_color(ic_bt, lv_color_hex(0x777777), 0); break;
                case 2: lv_obj_set_style_text_color(ic_bt, COL_YELLOW, 0); break;
                case 3: lv_obj_set_style_text_color(ic_bt, COL_CYAN, 0); break;
                case 4: lv_obj_set_style_text_color(ic_bt, COL_BLUE, 0); break;
            }
        }
    }

    // Індикатор активності передачі даних: маленькі стрілочки в кутку іконки
    // Змінюються рідко і плавно (раз на ~600 мс), без мерехтіння
    if (bt_state == 4 && bt_activity) {
        int arrow_phase = (s_bt_tick % 36 < 18) ? 0 : 1;
        if (arrow_phase != s_bt_last_arrow_phase) {
            s_bt_last_arrow_phase = arrow_phase;
            show(ic_bt_arrows, true);
            if (arrow_phase == 0) {
                lv_label_set_text(ic_bt_arrows, LV_SYMBOL_UP);
                lv_obj_set_style_text_color(ic_bt_arrows, COL_CYAN, 0);
            } else {
                lv_label_set_text(ic_bt_arrows, LV_SYMBOL_DOWN);
                lv_obj_set_style_text_color(ic_bt_arrows, COL_GREEN, 0);
            }
        }
    } else {
        if (s_bt_last_arrow_phase != -1) {
            s_bt_last_arrow_phase = -1;
            show(ic_bt_arrows, false);
        }
    }

    // ── Динамічне перенесення статус-бару на 2-й рядок при переповненні іконками ──
    // У нормі (1..4 іконки, <=110 px) все на класичних координатах.
    // При 5+ іконках (>110 px) flex переносить зайві на 2-й рядок (y=26..47),
    // а батарея (+8 px -> y=56), поворотники/круїз (y=73), фари/гальмо (+5 px -> y=97)
    // та блок швидкості/режиму плавно зсуваються вниз із чистими зазорами.
    if (s_statbar && bar_bat && bat_nub && lbl_bat_pct) {
        int sb_w = 20; // ic_link (завжди видно)
        if (online && !rx.vesc_online)                           sb_w += 5 + 16; // ic_vesc
        if (online && (rx.portal_on || rx.wifi_sta_on))          sb_w += 5 + 22; // ic_portal
        if (online && (rx.vesc_bt_on || dev_mock_statbar_all())) sb_w += 5 + 12; // ic_vesc_bt
        if (online && (rx.fault_code != 0))                      sb_w += 5 + 20; // ic_fault
        if (s_bb_rec_active)                                     sb_w += 5 + 12; // ic_bb_rec
        if (bt_state != 0)                                       sb_w += 5 + 22; // box_bt
        bool sb_wrap = (sb_w > 110);
        static int s_prev_sb_wrap = -1;
        if ((int)sb_wrap != s_prev_sb_wrap) {
            s_prev_sb_wrap = (int)sb_wrap;
            if (sb_wrap) {
                lv_obj_align(s_statbar, LV_ALIGN_TOP_LEFT, 4, 3);
                lv_obj_set_size(bar_bat, 92, 12);
                lv_obj_align(bar_bat, LV_ALIGN_TOP_MID, -16, 56);
                lv_obj_align_to(bat_nub, bar_bat, LV_ALIGN_OUT_RIGHT_MID, 1, 0);
                lv_obj_align(lbl_bat_pct, LV_ALIGN_TOP_MID, 56, 54);
                lv_obj_align(badge_turn_l, LV_ALIGN_TOP_LEFT, 4, 73);
                lv_obj_align(badge_turn_r, LV_ALIGN_TOP_RIGHT, -4, 73);
                lv_obj_align(lbl_cruise, LV_ALIGN_TOP_MID, 0, 73);
                lv_obj_align(badge_light, LV_ALIGN_TOP_LEFT, 4, 97);
                lv_obj_align(badge_brake, LV_ALIGN_TOP_RIGHT, -4, 97);
                lv_obj_align(lbl_speed, LV_ALIGN_TOP_MID, 0, 88);
                lv_obj_align(lbl_cruise_target, LV_ALIGN_TOP_MID, 62, 110);
                lv_obj_align(badge_pas, LV_ALIGN_TOP_LEFT, 4, 150);
                lv_obj_align(badge_fweak, LV_ALIGN_TOP_RIGHT, -4, 150);
                lv_obj_align(lbl_speed_unit, LV_ALIGN_TOP_MID, 0, 153);
                lv_obj_align(lbl_mode, LV_ALIGN_TOP_MID, 0, 180);
                lv_obj_align(lbl_power, LV_ALIGN_TOP_MID, 0, 218);
            } else {
                lv_obj_align(s_statbar, LV_ALIGN_TOP_LEFT, 4, 6);
                lv_obj_set_size(bar_bat, 92, 14);
                lv_obj_align(bar_bat, LV_ALIGN_TOP_MID, -16, 36);
                lv_obj_align_to(bat_nub, bar_bat, LV_ALIGN_OUT_RIGHT_MID, 1, 0);
                lv_obj_align(lbl_bat_pct, LV_ALIGN_TOP_MID, 56, 35);
                lv_obj_align(badge_turn_l, LV_ALIGN_TOP_LEFT, 4, 64);
                lv_obj_align(badge_turn_r, LV_ALIGN_TOP_RIGHT, -4, 64);
                lv_obj_align(lbl_cruise, LV_ALIGN_TOP_MID, 0, 64);
                lv_obj_align(badge_light, LV_ALIGN_TOP_LEFT, 4, 92);
                lv_obj_align(badge_brake, LV_ALIGN_TOP_RIGHT, -4, 92);
                lv_obj_align(lbl_speed, LV_ALIGN_TOP_MID, 0, 80);
                lv_obj_align(lbl_cruise_target, LV_ALIGN_TOP_MID, 62, 102);
                lv_obj_align(badge_pas, LV_ALIGN_TOP_LEFT, 4, 142);
                lv_obj_align(badge_fweak, LV_ALIGN_TOP_RIGHT, -4, 142);
                lv_obj_align(lbl_speed_unit, LV_ALIGN_TOP_MID, 0, 145);
                lv_obj_align(lbl_mode, LV_ALIGN_TOP_MID, 0, 174);
                lv_obj_align(lbl_power, LV_ALIGN_TOP_MID, 0, 212);
            }
        }
    }

    // ── піктограми навколо спідометра ──
    // Фара: Low beam (зелена D\) або High beam (синя D=)
    bool light_on = online && (f & (IND_HEADLIGHT | IND_HIGHBEAM));
    show(badge_light, light_on);
    if (light_on) {
        bool is_high = (f & IND_HIGHBEAM);
        static int last_light_mode = -1;
        int cur_mode = is_high ? 2 : 1;
        if (cur_mode != last_light_mode) {
            last_light_mode = cur_mode;
            if (is_high) {
                lv_obj_set_style_border_color(badge_light, COL_BLUE, 0);
                lv_obj_set_style_bg_color(badge_light, lv_color_hex(0x0a1633), 0);
                lv_label_set_text(lbl_light_icon, "D=");
                lv_obj_set_style_text_color(lbl_light_icon, COL_BLUE, 0);
            } else {
                lv_obj_set_style_border_color(badge_light, COL_GREEN, 0);
                lv_obj_set_style_bg_color(badge_light, lv_color_hex(0x0a2211), 0);
                lv_label_set_text(lbl_light_icon, "D\\");
                lv_obj_set_style_text_color(lbl_light_icon, COL_GREEN, 0);
            }
        }
    }

    // Гальма: (!)
    show(badge_brake, online && (f & IND_BRAKE));

    // PAS: бейдж асистента педалей
    show(badge_pas, online && (f & IND_PAS));

    // ── Поворотники: анімовані 3 стрілки (<, <<, <<< та >, >>, >>>) ──
    static char c_turn_l[8] = "", c_turn_r[8] = "";
    bool turn_l_active = online && (f & IND_TURN_L);
    bool turn_r_active = online && (f & IND_TURN_R);

    if (turn_l_active || turn_r_active) {
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
        int phase = (now_ms / 160) % 4; // 0: <, 1: <<, 2: <<<, 3: пауза (off)

        if (turn_l_active) {
            if (phase == 0) {
                setl(lbl_turn_l, c_turn_l, "<");
                show(badge_turn_l, true);
            } else if (phase == 1) {
                setl(lbl_turn_l, c_turn_l, "<<");
                show(badge_turn_l, true);
            } else if (phase == 2) {
                setl(lbl_turn_l, c_turn_l, "<<<");
                show(badge_turn_l, true);
            } else {
                show(badge_turn_l, false);
            }
        } else {
            show(badge_turn_l, false);
        }

        if (turn_r_active) {
            if (phase == 0) {
                setl(lbl_turn_r, c_turn_r, ">");
                show(badge_turn_r, true);
            } else if (phase == 1) {
                setl(lbl_turn_r, c_turn_r, ">>");
                show(badge_turn_r, true);
            } else if (phase == 2) {
                setl(lbl_turn_r, c_turn_r, ">>>");
                show(badge_turn_r, true);
            } else {
                show(badge_turn_r, false);
            }
        } else {
            show(badge_turn_r, false);
        }
    } else {
        show(badge_turn_l, false);
        show(badge_turn_r, false);
    }

    // Field Weakening: ⚡FW
    show(badge_fweak, online && (f & IND_FWEAK));

    // ── круїз-контроль (індикація на дашборді) ──
    static char c_cruise[16] = "", c_cruise_target[12] = "";
    static int  c_cruise_col = -1;
    if (s_cruise_active) {
        show(lbl_cruise, true);
        show(lbl_cruise_target, true);
        bool brake_down = online && ((f & IND_BRAKE) || rx.lower_brk_pm > 0 || brake_permille_last() > 0);
        bool thr_down = online && (throttle_permille_last() > 50 || rx.lower_thr_pm > 50);
        if (brake_down || thr_down) {
            s_cruise_holding = false;
        } else if (online && rx.speed_kmh >= (float)s_cruise_target - 1.5f && rx.speed_kmh <= (float)s_cruise_target + 3.0f) {
            s_cruise_holding = true;
        }

        int col = s_cruise_holding ? 1 : 0;
        setl(lbl_cruise, c_cruise, s_cruise_holding ? "CRUISE ON" : "CRUISE STBY");
        if (col != c_cruise_col) {
            c_cruise_col = col;
            lv_obj_set_style_text_color(lbl_cruise, s_cruise_holding ? COL_GREEN : COL_YELLOW, 0);
        }
        snprintf(buf, sizeof(buf), "%d", s_cruise_target);
        setl(lbl_cruise_target, c_cruise_target, buf);
    } else {
        show(lbl_cruise, false);
        show(lbl_cruise_target, false);
    }

    // ── скрінсейвер (працює на всіх екранах, окрім тесту дисплея s_screen==6) ──
    // Гістерезис/антидребезг на швидкість і газ, щоб 1-LSB шум АЦП або одиничний глітч не будив екран.
    static uint8_t s_move_cnt = 0;
    static uint8_t s_thr_cnt  = 0;
    bool moving_raw   = online && rx.speed_kmh > 1.5f;
    bool throttle_raw = (throttle_permille_last() > 25) || (online && rx.lower_thr_pm > 25);
    s_move_cnt = moving_raw   ? (uint8_t)(s_move_cnt < 10 ? s_move_cnt + 1 : 10) : 0;
    s_thr_cnt  = throttle_raw ? (uint8_t)(s_thr_cnt  < 10 ? s_thr_cnt  + 1 : 10) : 0;
    bool moving   = (s_move_cnt >= 3);      // ~100 мс стабільного руху
    bool throttle = (s_thr_cnt  >= 2);      // ~66 мс натиснутого газу (>2.5%)
    bool buttons  = any_button_down();      // 30 мс апаратний антидребезг із buttons_task
    bool selftest = (s_screen == 6);        // під час Display Test екран не гасимо
    screensaver_tick(moving || throttle || buttons || selftest);

    static uint32_t s_sub_tick = 0;
    s_sub_tick++;
    if (s_screen == 2) {
        static int s_last_sta_on = -1;
        int sta_now = (online && rx.wifi_sta_on) ? 1 : 0;
        if (sta_now != s_last_sta_on) {
            s_last_sta_on = sta_now;
            settings_refresh();
        }
    } else if (s_screen == 3) {
        if (s_sub_tick % 8 == 0) version_refresh();
    } else if (s_screen == 4) {
        if (s_sub_tick % 6 == 0) dev_refresh();
    } else if (s_screen == 8) {
        if (s_sub_tick % 6 == 0) blackbox_refresh();
    } else if (s_screen == 5) {
        if (s_sub_tick % 3 == 0) calib_refresh();
    } else if (s_screen == 6) {
        if (s_sub_tick % 6 == 0) selftest_refresh();
    } else if (s_screen == 7) {
        if (s_sub_tick % 3 == 0) pas_calib_refresh();
    }
}

static void build_dashboard(lv_obj_t *scr)
{
    // Глибокий чорний фон без бандингу (максимальний контраст для сонця та екрану 16-bit RGB565)
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    // === статус-рядок (зліва; при >4 іконках переносить зайві на 2-й рядок і зсуває батарею) ===
    lv_obj_t *statbar = lv_obj_create(scr);
    s_statbar = statbar;
    lv_obj_remove_style_all(statbar);
    lv_obj_set_size(statbar, 110, LV_SIZE_CONTENT);
    lv_obj_align(statbar, LV_ALIGN_TOP_LEFT, 4, 6);
    lv_obj_set_flex_flow(statbar, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(statbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(statbar, 5, 0);
    lv_obj_set_style_pad_row(statbar, 2, 0);
    lv_obj_clear_flag(statbar, LV_OBJ_FLAG_SCROLLABLE);

    ic_link = lv_label_create(statbar);
    lv_obj_set_style_text_font(ic_link, &lv_font_montserrat_20, 0);
    lv_label_set_text(ic_link, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_color(ic_link, COL_RED, 0);

    // VESC-лінк: світиться ЛИШЕ коли нижня плата є, а VESC пропав
    ic_vesc = lv_label_create(statbar);
    lv_obj_set_style_text_font(ic_vesc, &lv_font_montserrat_20, 0);
    lv_label_set_text(ic_vesc, LV_SYMBOL_CHARGE);
    lv_obj_set_style_text_color(ic_vesc, COL_RED, 0);

    ic_portal = lv_label_create(statbar);
    lv_obj_set_style_text_font(ic_portal, &lv_font_montserrat_20, 0);
    lv_label_set_text(ic_portal, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_color(ic_portal, COL_CYAN, 0);

    ic_vesc_bt = lv_label_create(statbar);
    lv_obj_set_style_text_font(ic_vesc_bt, &font_montserrat_cyr_16, 0);
    lv_label_set_text(ic_vesc_bt, "V");
    lv_obj_set_style_text_color(ic_vesc_bt, lv_color_hex(0xA855F7), 0);

    ic_fault = lv_label_create(statbar);
    lv_obj_set_style_text_font(ic_fault, &lv_font_montserrat_20, 0);
    lv_label_set_text(ic_fault, LV_SYMBOL_WARNING);
    lv_obj_set_style_text_color(ic_fault, COL_RED, 0);

    // Червоне блимаюче коло індикатора запису Blackbox (без залежності від гліфів шрифту)
    ic_bb_rec = lv_obj_create(statbar);
    lv_obj_remove_style_all(ic_bb_rec);
    lv_obj_set_size(ic_bb_rec, 12, 12);
    lv_obj_set_style_radius(ic_bb_rec, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ic_bb_rec, COL_RED, 0);
    lv_obj_set_style_bg_opa(ic_bb_rec, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ic_bb_rec, LV_OBJ_FLAG_SCROLLABLE);
    show(ic_bb_rec, false);

    box_bt = lv_obj_create(statbar);
    lv_obj_remove_style_all(box_bt);
    lv_obj_set_size(box_bt, 22, 22);
    lv_obj_clear_flag(box_bt, LV_OBJ_FLAG_SCROLLABLE);

    ic_bt = lv_label_create(box_bt);
    lv_obj_set_style_text_font(ic_bt, &lv_font_montserrat_20, 0);
    lv_label_set_text(ic_bt, LV_SYMBOL_BLUETOOTH);
    lv_obj_align(ic_bt, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_text_color(ic_bt, COL_GRAY, 0);

    ic_bt_arrows = lv_label_create(box_bt);
    lv_obj_set_style_text_font(ic_bt_arrows, &lv_font_montserrat_10, 0);
    lv_label_set_text(ic_bt_arrows, LV_SYMBOL_UP);
    lv_obj_align(ic_bt_arrows, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_text_color(ic_bt_arrows, COL_CYAN, 0);

    show(ic_vesc, false); show(ic_portal, false); show(ic_vesc_bt, false); show(ic_fault, false); show(box_bt, false); show(ic_bt_arrows, false);

    // === Поворотники (по боках вгорі над швидкістю: помаранчеві бейджі з анімацією < << <<<) ===
    badge_turn_l = mk_badge(scr, 34, 18, LV_ALIGN_TOP_LEFT, 4, 64, COL_ORANGE, lv_color_hex(0x281800));
    lbl_turn_l   = mk_label(badge_turn_l, &font_montserrat_cyr_12, COL_ORANGE, LV_ALIGN_CENTER, 0, 0, "<<<");
    show(badge_turn_l, false);

    badge_turn_r = mk_badge(scr, 34, 18, LV_ALIGN_TOP_RIGHT, -4, 64, COL_ORANGE, lv_color_hex(0x281800));
    lbl_turn_r   = mk_label(badge_turn_r, &font_montserrat_cyr_12, COL_ORANGE, LV_ALIGN_CENTER, 0, 0, ">>>");
    show(badge_turn_r, false);

    // === Фара (зліва від цифр швидкості: зелена D\ або синя D=) ===
    badge_light = mk_badge(scr, 30, 18, LV_ALIGN_TOP_LEFT, 4, 92, COL_GREEN, lv_color_hex(0x0a2211));
    lbl_light_icon = mk_label(badge_light, &font_montserrat_cyr_12, COL_GREEN, LV_ALIGN_CENTER, 0, 0, "D\\");
    show(badge_light, false);

    // === Гальма (справа від цифр швидкості: червоний знак (!)) ===
    badge_brake = mk_badge(scr, 30, 18, LV_ALIGN_TOP_RIGHT, -4, 92, COL_RED, lv_color_hex(0x280505));
    lbl_brake_icon = mk_label(badge_brake, &font_montserrat_cyr_12, COL_RED, LV_ALIGN_CENTER, 0, 0, "(!)");
    show(badge_brake, false);

    // === PAS асистент (зліва від напису km/h) ===
    badge_pas = mk_badge(scr, 36, 18, LV_ALIGN_TOP_LEFT, 4, 142, COL_CYAN, lv_color_hex(0x051c22));
    lbl_pas_icon = mk_label(badge_pas, &font_montserrat_cyr_10, COL_CYAN, LV_ALIGN_CENTER, 0, 0, "PAS");
    show(badge_pas, false);

    // === Field Weakening (справа від напису km/h) ===
    badge_fweak = mk_badge(scr, 36, 18, LV_ALIGN_TOP_RIGHT, -4, 142, COL_BLUE, lv_color_hex(0x051428));
    lbl_fweak_icon = mk_label(badge_fweak, &font_montserrat_cyr_12, COL_BLUE, LV_ALIGN_CENTER, 0, 0, "FW");
    show(badge_fweak, false);

    // === годинник (справа) ===
    lbl_clock = mk_label(scr, &font_montserrat_cyr_20, COL_GRAY, LV_ALIGN_TOP_RIGHT, -6, 5, "--:--");

    // === батарея: компактна, угорі (менш домінантна) ===
    bar_bat = lv_bar_create(scr);
    lv_obj_set_size(bar_bat, 92, 14);
    lv_obj_align(bar_bat, LV_ALIGN_TOP_MID, -16, 36);
    lv_bar_set_range(bar_bat, 0, 100);
    lv_bar_set_value(bar_bat, 0, LV_ANIM_OFF);
    lv_obj_set_style_radius(bar_bat, 3, 0);
    lv_obj_set_style_border_color(bar_bat, COL_WHITE, 0);
    lv_obj_set_style_border_width(bar_bat, 1, 0);
    lv_obj_set_style_bg_color(bar_bat, lv_color_hex(0x202020), 0);
    lv_obj_set_style_radius(bar_bat, 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar_bat, COL_GREEN, LV_PART_INDICATOR);

    bat_nub = lv_obj_create(scr);
    lv_obj_remove_style_all(bat_nub);
    lv_obj_set_size(bat_nub, 4, 8);
    lv_obj_set_style_bg_opa(bat_nub, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(bat_nub, COL_WHITE, 0);
    lv_obj_align_to(bat_nub, bar_bat, LV_ALIGN_OUT_RIGHT_MID, 1, 0);

    lbl_bat_pct = mk_label(scr, &font_montserrat_cyr_16, COL_WHITE, LV_ALIGN_TOP_MID, 56, 35, "--%");

    // === ШВИДКІСТЬ — головний елемент ===
    lbl_cruise     = mk_label(scr, &font_montserrat_cyr_12, COL_CYAN, LV_ALIGN_TOP_MID, 0, 64, "CRUISE ON");
    show(lbl_cruise, false);

    lbl_speed      = mk_label(scr, &font_speed_76,        COL_WHITE, LV_ALIGN_TOP_MID, 0, 80,  "--");
    lbl_speed_unit = mk_label(scr, &font_montserrat_cyr_16, COL_GRAY,  LV_ALIGN_TOP_MID, 0, 145, "km/h");

    lbl_cruise_target = mk_label(scr, &font_montserrat_cyr_16, COL_YELLOW, LV_ALIGN_TOP_MID, 62, 102, "25");
    show(lbl_cruise_target, false);

    // === режим ===
    lbl_mode = mk_label(scr, &lv_font_montserrat_28, COL_CYAN, LV_ALIGN_TOP_MID, 0, 174, "MODE  N");

    // === потужність / струм ===
    lbl_power = mk_label(scr, &font_montserrat_cyr_16, COL_GRAY, LV_ALIGN_TOP_MID, 0, 212, "-- W   -- A");

    // === нижня сітка ===
    lbl_trip = mk_label(scr, &font_montserrat_cyr_16, COL_GRAY,  LV_ALIGN_TOP_LEFT,  8, 250, "TRIP -- km");
    lbl_volt = mk_label(scr, &font_montserrat_cyr_16, COL_WHITE, LV_ALIGN_TOP_RIGHT, -8, 250, "-- V");
    lbl_odo  = mk_label(scr, &font_montserrat_cyr_16, COL_GRAY,  LV_ALIGN_TOP_LEFT,  8, 270, "ODO -- km");
    lbl_erpm = mk_label(scr, &font_montserrat_cyr_16, COL_GRAY,  LV_ALIGN_TOP_LEFT, 8, 290, "-- rpm");
}

// ── екран статистики ──────────────────────────────────────────────────────────
static void mk_stat_row(lv_obj_t *p, int y, const char *caption, lv_obj_t **val_out, lv_obj_t **cap_out = nullptr)
{
    lv_obj_t *c = mk_label(p, &font_montserrat_cyr_16, COL_GRAY, LV_ALIGN_TOP_LEFT, 8, y, caption);
    if (cap_out) *cap_out = c;
    *val_out = mk_label(p, &font_montserrat_cyr_16, COL_WHITE, LV_ALIGN_TOP_RIGHT, -8, y, "--");
}

static void build_stats(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lbl_stats_hdr = mk_label(scr, &font_montserrat_cyr_20, COL_CYAN, LV_ALIGN_TOP_MID, 0, 6, "STATS 1/2");

    for (int p = 0; p < 2; p++) {
        st_page[p] = lv_obj_create(scr);
        lv_obj_set_size(st_page[p], 172, 260);
        lv_obj_set_pos(st_page[p], 0, 32);
        lv_obj_set_style_bg_opa(st_page[p], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(st_page[p], 0, 0);
        lv_obj_set_style_pad_all(st_page[p], 0, 0);
        lv_obj_clear_flag(st_page[p], LV_OBJ_FLAG_SCROLLABLE);
    }

    // ── Сторінка 1: Поїздка, батарея, температура, статус ──
    int y = 4, dy = 30;
    mk_stat_row(st_page[0], y, "TRIP",      &st_trip);     y += dy;
    mk_stat_row(st_page[0], y, "ODO",       &st_odo);      y += dy;
    mk_stat_row(st_page[0], y, "MAX SPD",   &st_max);      y += dy;
    mk_stat_row(st_page[0], y, "RIDE TIME", &st_time);     y += dy;
    mk_stat_row(st_page[0], y, "FET/MOT",   &st_tfet_mot); y += dy;
    mk_stat_row(st_page[0], y, "BATT",      &st_volt);     y += dy;
    mk_stat_row(st_page[0], y, "DUTY",      &st_duty);     y += dy;
    mk_stat_row(st_page[0], y, "STATUS",    &st_fault,     &st_fault_cap);

    // ── Сторінка 2: Час, дата, GPS, датчики довкілля, Wi-Fi, PAS + кнопка Reset Trip ──
    y = 2; dy = 27;
    mk_stat_row(st_page[1], y, "TIME",      &st_rtc_time); y += dy;
    mk_stat_row(st_page[1], y, "DATE",      &st_rtc_date); y += dy;
    mk_stat_row(st_page[1], y, "GPS",       &st_gps);      y += dy;
    mk_stat_row(st_page[1], y, "ENV",       &st_env,       &st_env_cap); y += dy;
    mk_stat_row(st_page[1], y, "BARO",      &st_press);    y += dy;
    mk_stat_row(st_page[1], y, "LIGHT",     &st_light,     &st_light_cap); y += dy;
    mk_stat_row(st_page[1], y, "WI-FI",     &st_wifi);     y += dy;
    mk_stat_row(st_page[1], y, "PAS",       &st_pas);      y += dy;

    lv_obj_t *trip_box = lv_obj_create(st_page[1]);
    lv_obj_set_size(trip_box, 156, 28);
    lv_obj_align(trip_box, LV_ALIGN_TOP_MID, 0, y + 4);
    lv_obj_set_style_bg_color(trip_box, lv_color_hex(0x2A1810), 0);
    lv_obj_set_style_bg_opa(trip_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(trip_box, COL_YELLOW, 0);
    lv_obj_set_style_border_width(trip_box, 1, 0);
    lv_obj_set_style_radius(trip_box, 6, 0);
    lv_obj_set_style_pad_all(trip_box, 0, 0);
    lv_obj_clear_flag(trip_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *trip_lbl = lv_label_create(trip_box);
    lv_label_set_text(trip_lbl, "Hold [-]: RESET TRIP");
    lv_obj_set_style_text_font(trip_lbl, &font_montserrat_cyr_14, 0);
    lv_obj_set_style_text_color(trip_lbl, COL_YELLOW, 0);
    lv_obj_center(trip_lbl);

    stats_apply_page();
    lbl_stats_hint = mk_label(scr, &font_montserrat_cyr_14, COL_GRAY, LV_ALIGN_BOTTOM_MID, 0, -6, "+/- page | MODE next");
}

// ── Developer Menu (Screen 4) ────────────────────────────────────────────────
static lv_obj_t *scr_dev = NULL;
static const int N_DEV_ITEMS = 7;
static lv_obj_t *s_dev_rows[N_DEV_ITEMS] = {};
static lv_obj_t *s_dev_lbl_vals[N_DEV_ITEMS] = {};
static int s_dev_cursor = 0;
static int s_dev_taps = 0;
static bool s_dev_unlocked = false;
static lv_obj_t *lbl_dev_toast = NULL;
static lv_obj_t *lbl_dev_bt_btn = NULL;
static lv_obj_t *lbl_dev_ip = NULL;

// ── Blackbox Recording Timer (Screen 8) ──────────────────────────────────────
static lv_obj_t *scr_blackbox = NULL;
static lv_obj_t *lbl_bb_status = NULL;
static lv_obj_t *dot_bb_screen = NULL;
static lv_obj_t *lbl_bb_timer = NULL;
static lv_obj_t *lbl_bb_btn = NULL;

struct DevItem {
    const char *name;
    bool enabled;
    bool placeholder; // true = майбутня фіча (grayed out, не перемикається)
};
static DevItem s_dev_items[N_DEV_ITEMS] = {
    { "Cruise Ctrl",   false, true  },
    { "OTA via Wi-Fi", false, true  },
    { "SSH Server",    false, true  },
    { "Blackbox rec",  false, false },
    { "Wi-Fi STA",     false, false },
    { "Keep STA boot", false, false },
    { "< Back",        false, false }
};

static void dev_refresh(void)
{
    if (!scr_dev) return;
    DisplayRxData rx = display_rx_copy();
    bool online = can_link_lower_online();
    s_dev_items[3].enabled = s_bb_rec_active;
    if (online) {
        s_dev_items[4].enabled = rx.wifi_sta_on;
        s_dev_items[5].enabled = rx.wifi_sta_keep;
    }

    for (int i = 0; i < N_DEV_ITEMS; i++) {
        if (!s_dev_rows[i]) continue;
        const bool active = (s_dev_cursor == i);
        const bool ph = s_dev_items[i].placeholder;
        lv_obj_set_style_bg_color(s_dev_rows[i],
            ph ? (active ? lv_color_hex(0x1f2228) : lv_color_hex(0x121418))
               : (active ? lv_color_hex(0x2d3139) : lv_color_hex(0x181a1f)), 0);
        lv_obj_set_style_border_color(s_dev_rows[i],
            ph ? (active ? lv_color_hex(0x555E6B) : lv_color_hex(0x282C34))
               : (active ? COL_CYAN : lv_color_hex(0x3e4451)), 0);
        lv_obj_set_style_border_width(s_dev_rows[i], active ? 2 : 1, 0);

        if (i < (N_DEV_ITEMS - 1) && s_dev_lbl_vals[i]) {
            if (ph) {
                lv_label_set_text(s_dev_lbl_vals[i], ebt_tr(EBT_LANG_EN, STR_SOON));
                lv_obj_set_style_text_color(s_dev_lbl_vals[i], lv_color_hex(0x5A6370), 0);
            } else if (i == 3) {
                bool on = s_bb_rec_active;
                lv_label_set_text(s_dev_lbl_vals[i], on ? ebt_tr(EBT_LANG_EN, STR_BB_RECORDING) : ebt_tr(EBT_LANG_EN, STR_OFF));
                lv_obj_set_style_text_color(s_dev_lbl_vals[i], on ? COL_RED : COL_GRAY, 0);
            } else {
                bool on = s_dev_items[i].enabled;
                lv_label_set_text(s_dev_lbl_vals[i], on ? ebt_tr(EBT_LANG_EN, STR_ON) : ebt_tr(EBT_LANG_EN, STR_OFF));
                lv_obj_set_style_text_color(s_dev_lbl_vals[i], on ? COL_GREEN : COL_GRAY, 0);
            }
        }
    }

    if (lbl_dev_bt_btn) {
        static int last_bt_btn = -2;
        int cur = online ? (rx.bt_btn_pressed ? 1 : 0) : -1;
        if (cur != last_bt_btn) {
            last_bt_btn = cur;
            if (cur == 1) {
                lv_label_set_text(lbl_dev_bt_btn, "BT_BTN: PRESSED (0)");
                lv_obj_set_style_text_color(lbl_dev_bt_btn, COL_GREEN, 0);
            } else if (cur == 0) {
                lv_label_set_text(lbl_dev_bt_btn, "BT_BTN: IDLE (1)");
                lv_obj_set_style_text_color(lbl_dev_bt_btn, COL_GRAY, 0);
            } else {
                lv_label_set_text(lbl_dev_bt_btn, "BT_BTN: --");
                lv_obj_set_style_text_color(lbl_dev_bt_btn, COL_GRAY, 0);
            }
        }
    }

    if (lbl_dev_ip) {
        char ipb[40];
        if (online && rx.wifi_sta_on && rx.wifi_sta_ip_ok) {
            snprintf(ipb, sizeof(ipb), "%u.%u.%u.%u :23",
                     rx.wifi_ip[0], rx.wifi_ip[1], rx.wifi_ip[2], rx.wifi_ip[3]);
            lv_label_set_text(lbl_dev_ip, ipb);
            lv_obj_set_style_text_color(lbl_dev_ip, COL_WHITE, 0);
        } else if (online && rx.wifi_sta_on) {
            lv_label_set_text(lbl_dev_ip, "STA connecting...");
            lv_obj_set_style_text_color(lbl_dev_ip, COL_YELLOW, 0);
        } else {
            lv_label_set_text(lbl_dev_ip, "");
        }
    }
}

static void build_dev_menu(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    mk_label(scr, &font_montserrat_cyr_16, COL_YELLOW, LV_ALIGN_TOP_MID, 0, 8, "DEV (OWN RISK)");

    const int y0 = 34;
    const int dy = 33;
    for (int i = 0; i < N_DEV_ITEMS; i++) {
        lv_obj_t *row = lv_obj_create(scr);
        s_dev_rows[i] = row;
        lv_obj_set_size(row, 156, 29);
        lv_obj_align(row, LV_ALIGN_TOP_MID, 0, y0 + i * dy);
        lv_obj_set_style_radius(row, 6, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *lbl_name = lv_label_create(row);
        lv_label_set_text(lbl_name, s_dev_items[i].name);
        lv_obj_set_style_text_font(lbl_name, &font_montserrat_cyr_12, 0);
        lv_obj_set_style_text_color(lbl_name, s_dev_items[i].placeholder ? lv_color_hex(0x5A6370) : COL_WHITE, 0);
        lv_obj_align(lbl_name, LV_ALIGN_LEFT_MID, 4, 0);

        if (i < (N_DEV_ITEMS - 1)) {
            lv_obj_t *lbl_val = lv_label_create(row);
            s_dev_lbl_vals[i] = lbl_val;
            lv_label_set_text(lbl_val, "OFF");
            lv_obj_set_style_text_font(lbl_val, &font_montserrat_cyr_12, 0);
            lv_obj_align(lbl_val, LV_ALIGN_RIGHT_MID, -4, 0);
        }
    }
    lbl_dev_bt_btn = mk_label(scr, &font_montserrat_cyr_14, COL_GRAY, LV_ALIGN_BOTTOM_MID, 0, -28, "BT_BTN: --");
    lbl_dev_ip = mk_label(scr, &font_montserrat_cyr_14, COL_WHITE, LV_ALIGN_BOTTOM_MID, 0, -6, "");
    dev_refresh();
}

static void blackbox_refresh(void)
{
    if (!scr_blackbox || !lbl_bb_timer || !lbl_bb_status || !lbl_bb_btn) return;
    int64_t now_ms = esp_timer_get_time() / 1000;
    char tbuf[16];
    if (s_bb_rec_active) {
        int rem_s = (int)((s_bb_end_ms - now_ms + 999) / 1000);
        if (rem_s < 0) rem_s = 0;
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", rem_s / 60, rem_s % 60);
        lv_label_set_text(lbl_bb_timer, tbuf);
        lv_obj_set_style_text_color(lbl_bb_timer, COL_RED, 0);
        lv_label_set_text(lbl_bb_status, ebt_tr(EBT_LANG_EN, STR_BB_RECORDING));
        lv_obj_set_style_text_color(lbl_bb_status, COL_RED, 0);
        lv_label_set_text(lbl_bb_btn, "MODE: STOP");
        lv_obj_set_style_text_color(lbl_bb_btn, COL_YELLOW, 0);
        if (dot_bb_screen) {
            bool on = ((now_ms / 500) % 2) == 0;
            show(dot_bb_screen, true);
            lv_obj_set_style_bg_opa(dot_bb_screen, on ? LV_OPA_COVER : LV_OPA_20, 0);
        }
    } else {
        snprintf(tbuf, sizeof(tbuf), "%02d:00", s_bb_dur_min);
        lv_label_set_text(lbl_bb_timer, tbuf);
        lv_obj_set_style_text_color(lbl_bb_timer, COL_WHITE, 0);
        DisplayRxData rx_bb = display_rx_copy();
        if (can_link_lower_online() && (rx_bb.fault_code == 102 || rx_bb.fault_code == 103)) {
            lv_label_set_text(lbl_bb_status, fault_str(rx_bb.fault_code));
            lv_obj_set_style_text_color(lbl_bb_status, COL_RED, 0);
        } else {
            lv_label_set_text(lbl_bb_status, ebt_tr(EBT_LANG_EN, STR_BB_IDLE));
            lv_obj_set_style_text_color(lbl_bb_status, COL_GRAY, 0);
        }
        lv_label_set_text(lbl_bb_btn, "MODE: START");
        lv_obj_set_style_text_color(lbl_bb_btn, COL_GREEN, 0);
        if (dot_bb_screen) show(dot_bb_screen, false);
    }
}

static void build_blackbox(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    mk_label(scr, &font_montserrat_cyr_16, COL_CYAN, LV_ALIGN_TOP_MID, 0, 14, "BLACKBOX REC");

    dot_bb_screen = lv_obj_create(scr);
    lv_obj_remove_style_all(dot_bb_screen);
    lv_obj_set_size(dot_bb_screen, 14, 14);
    lv_obj_set_style_radius(dot_bb_screen, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot_bb_screen, COL_RED, 0);
    lv_obj_set_style_bg_opa(dot_bb_screen, LV_OPA_COVER, 0);
    lv_obj_align(dot_bb_screen, LV_ALIGN_TOP_MID, -28, 52);
    show(dot_bb_screen, false);

    lbl_bb_status = mk_label(scr, &font_montserrat_cyr_16, COL_GRAY, LV_ALIGN_TOP_MID, 6, 48, ebt_tr(EBT_LANG_EN, STR_BB_IDLE));
    mk_label(scr, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_TOP_MID, 0, 82, "Duration (max 10 min)");
    lbl_bb_timer = mk_label(scr, &lv_font_montserrat_48, COL_WHITE, LV_ALIGN_CENTER, 0, -18, "05:00");
    lbl_bb_btn   = mk_label(scr, &font_montserrat_cyr_16, COL_GREEN, LV_ALIGN_CENTER, 0, 42, "MODE: START");

    mk_label(scr, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_BOTTOM_MID, 0, -48, "+/- : 1..10 min");
    mk_label(scr, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_BOTTOM_MID, 0, -28, "Hold MODE: Back");
    mk_label(scr, &font_montserrat_cyr_12, COL_CYAN, LV_ALIGN_BOTTOM_MID, 0, -10, "REC runs in bg");
    blackbox_refresh();
}

static void blackbox_nav(uint8_t id, uint8_t event)
{
    if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
        ui_show_screen(4); // повернення у Dev Menu (REC продовжується!)
        return;
    }
    if (event != EBT_BTN_SHORT) return;
    if (id == EBT_BTN_PLUS && !s_bb_rec_active) {
        if (s_bb_dur_min < 10) s_bb_dur_min++;
    } else if (id == EBT_BTN_MINUS && !s_bb_rec_active) {
        if (s_bb_dur_min > 1) s_bb_dur_min--;
    } else if (id == EBT_BTN_MODE) {
        uint8_t buf[8];
        ebt_settings_wr_t sw = {};
        sw.key = (uint8_t)EBT_SET_BLACKBOX_REC;
        s_bb_local_ms = esp_timer_get_time() / 1000;
        if (s_bb_rec_active) {
            s_bb_rec_active = false;
            sw.val = 0;
        } else {
            s_bb_rec_active = true;
            sw.val = (uint32_t)(s_bb_dur_min * 60);
            s_bb_end_ms = s_bb_local_ms + (int64_t)sw.val * 1000LL;
        }
        ebt_settings_wr_pack(buf, &sw);
        can_send_std(EBT_ID_SETTINGS_WR, buf);
    }
    blackbox_refresh();
}

static void dev_nav(uint8_t id, uint8_t event)
{
    if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
        ui_show_screen(2);
        return;
    }
    if (event != EBT_BTN_SHORT) return;
    if (id == EBT_BTN_PLUS) {
        s_dev_cursor = (s_dev_cursor - 1 + N_DEV_ITEMS) % N_DEV_ITEMS;
        dev_refresh();
    } else if (id == EBT_BTN_MINUS) {
        s_dev_cursor = (s_dev_cursor + 1) % N_DEV_ITEMS;
        dev_refresh();
    } else if (id == EBT_BTN_MODE) {
        if (s_dev_cursor == (N_DEV_ITEMS - 1)) {
            // Back to Settings
            ui_show_screen(2);
        } else if (s_dev_cursor == 3) {
            // Open Blackbox Recording Timer screen
            ui_show_screen(8);
            return;
        } else if (s_dev_items[s_dev_cursor].placeholder) {
            // Майбутня фіча (grayed out) — ігноруємо натискання
            return;
        } else {
            s_dev_items[s_dev_cursor].enabled = !s_dev_items[s_dev_cursor].enabled;
            if (s_dev_cursor == 4) {
                // Wi-Fi STA (домашній Wi-Fi на Lower для бездротового дебагу)
                bool want = s_dev_items[4].enabled;
                if (want) g_set.portal = 0; // AP-портал вимикаємо
                uint8_t buf[8];
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_WIFI_STA, (uint32_t)(want ? 1 : 0) };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_dev_cursor == 5) {
                // Keep STA after reboot (зберігається в NVS на Lower)
                bool want = s_dev_items[5].enabled;
                uint8_t buf[8];
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_WIFI_STA_KEEP, (uint32_t)(want ? 1 : 0) };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            }
            dev_refresh();
        }
    }
}

// ── екран версій прошивок ────────────────────────────────────────────────────
static void build_version(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    mk_label(scr, &font_montserrat_cyr_20, COL_CYAN, LV_ALIGN_TOP_MID, 0, 14, "VERSION INFO");

    mk_label(scr, &font_montserrat_cyr_16, COL_GRAY, LV_ALIGN_TOP_LEFT, 12, 48, "Display build:");
    lbl_ver_disp = mk_label(scr, &font_montserrat_cyr_16, COL_WHITE, LV_ALIGN_TOP_LEFT, 12, 68, "--");
    lbl_ver_disp_date = mk_label(scr, &font_montserrat_cyr_16, COL_YELLOW, LV_ALIGN_TOP_LEFT, 12, 88, "--");

    mk_label(scr, &font_montserrat_cyr_16, COL_GRAY, LV_ALIGN_TOP_LEFT, 12, 120, "Lower build:");
    lbl_ver_lower = mk_label(scr, &font_montserrat_cyr_16, COL_WHITE, LV_ALIGN_TOP_LEFT, 12, 140, "--");
    lbl_ver_lower_date = mk_label(scr, &font_montserrat_cyr_16, COL_YELLOW, LV_ALIGN_TOP_LEFT, 12, 160, "--");

    mk_label(scr, &font_montserrat_cyr_16, COL_GRAY, LV_ALIGN_TOP_LEFT, 12, 194, "CAN Link:");
    lbl_ver_link = mk_label(scr, &font_montserrat_cyr_16, COL_WHITE, LV_ALIGN_TOP_LEFT, 12, 214, "--");
    lbl_ver_diag = mk_label(scr, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_TOP_LEFT, 12, 236, "--");

    lbl_dev_toast = mk_label(scr, &font_montserrat_cyr_14, COL_CYAN, LV_ALIGN_BOTTOM_MID, 0, -60, "");

    // Пункт Back, котрий вже вибраний за замовчуванням (активна підсвітка cyan)
    lv_obj_t *btn_back = lv_obj_create(scr);
    lv_obj_set_size(btn_back, 140, 36);
    lv_obj_align(btn_back, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_set_style_bg_color(btn_back, COL_CYAN, 0);
    lv_obj_set_style_border_width(btn_back, 0, 0);
    lv_obj_clear_flag(btn_back, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl_back = lv_label_create(btn_back);
    lv_label_set_text(lbl_back, (g_set.lang == 1) ? "< Назад" : "< Back");
    lv_obj_set_style_text_color(lbl_back, COL_BG, 0);
    lv_obj_set_style_text_font(lbl_back, &font_montserrat_cyr_16, 0);
    lv_obj_center(lbl_back);
}

static void version_refresh(void)
{
    if (!scr_version || !lbl_ver_disp) return;

    // Display build
    char buf_disp[64];
    snprintf(buf_disp, sizeof(buf_disp), "b%d %s (HW: %s)", EBT_BUILD_NUMBER, ebt_edition_tag(), EBT_HW_VERSION);
    lv_label_set_text(lbl_ver_disp, buf_disp);
    lv_label_set_text(lbl_ver_disp_date, EBT_BUILD_DATE " " EBT_BUILD_TIME);

    // Lower build
    const DisplayRxData &rx = display_rx();
    if (rx.lower_ver_valid) {
        char buf_low[64];
        snprintf(buf_low, sizeof(buf_low), "b%u (HW: %s)", rx.lower_build_num, "V0.5b");
        lv_label_set_text(lbl_ver_lower, buf_low);
        lv_label_set_text(lbl_ver_lower_date, rx.lower_build_str);
    } else {
        if (can_link_lower_online()) {
            lv_label_set_text(lbl_ver_lower, "waiting...");
            lv_label_set_text(lbl_ver_lower_date, "syncing via CAN");
        } else {
            lv_label_set_text(lbl_ver_lower, "offline");
            lv_label_set_text(lbl_ver_lower_date, "no CAN link");
        }
    }

    // CAN Link
    if (can_link_lower_online()) {
        lv_label_set_text(lbl_ver_link, "CONNECTED");
        lv_obj_set_style_text_color(lbl_ver_link, COL_GREEN, 0);
    } else {
        lv_label_set_text(lbl_ver_link, "DISCONNECTED");
        lv_obj_set_style_text_color(lbl_ver_link, COL_RED, 0);
    }

    // Uptime + Reset reason дисплея (uint32_t — переповнення лише через 136 років)
    if (lbl_ver_diag) {
        char dbuf[48];
        uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000ULL);
        const char *rst_s = ebt_reset_reason_str((uint8_t)esp_reset_reason());
        if (up >= 3600) {
            snprintf(dbuf, sizeof(dbuf), "Up:%luh%02lum | Rst:%s",
                     (unsigned long)(up / 3600), (unsigned long)((up % 3600) / 60), rst_s);
        } else if (up >= 60) {
            snprintf(dbuf, sizeof(dbuf), "Up:%lum%02lus | Rst:%s",
                     (unsigned long)(up / 60), (unsigned long)(up % 60), rst_s);
        } else {
            snprintf(dbuf, sizeof(dbuf), "Up:%lus | Rst:%s", (unsigned long)up, rst_s);
        }
        lv_label_set_text(lbl_ver_diag, dbuf);
    }
}

// ── екран калібрування газу та гальма ──────────────────────────────────────
static lv_obj_t *lbl_calib_title = NULL;
static lv_obj_t *lbl_calib_src = NULL;
static lv_obj_t *lbl_calib_thr_title = NULL;
static lv_obj_t *lbl_thr_raw = NULL;
static lv_obj_t *lbl_thr_out = NULL;
static lv_obj_t *bar_thr = NULL;
static lv_obj_t *lbl_thr_min_mark = NULL;
static lv_obj_t *lbl_thr_db_mark = NULL;
static lv_obj_t *lbl_thr_max_mark = NULL;

static lv_obj_t *lbl_calib_brk_title = NULL;
static lv_obj_t *lbl_brk_raw = NULL;
static lv_obj_t *lbl_brk_out = NULL;
static lv_obj_t *bar_brk = NULL;
static lv_obj_t *lbl_brk_min_mark = NULL;
static lv_obj_t *lbl_brk_db_mark = NULL;
static lv_obj_t *lbl_brk_max_mark = NULL;

static lv_obj_t *box_calib_step = NULL;
static lv_obj_t *lbl_calib_step = NULL;
static lv_obj_t *lbl_calib_val = NULL;
static lv_obj_t *lbl_calib_hint = NULL;
static lv_obj_t *lbl_calib_next_hint = NULL;
static lv_obj_t *lbl_calib_exit_hint = NULL;

static CtrlCalib s_cur_calib = {
    .thr_min = 1700, .thr_max = 2000, .thr_deadband = 40,
    .brk_min = 800,  .brk_max = 2600, .brk_deadband = 40
};
static int s_calib_step = 0;   // 0..6

static void build_calib(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lbl_calib_title = mk_label(scr, &font_montserrat_cyr_14, COL_CYAN, LV_ALIGN_TOP_MID, 0, 4, "CALIBRATION");
    lbl_calib_src = mk_label(scr, &font_montserrat_cyr_12, COL_GREEN, LV_ALIGN_TOP_MID, 0, 20, "SRC: DISPLAY");

    // --- Ліва колонка: ГАЗ (x: 4, w: 80) ---
    lbl_calib_thr_title = mk_label(scr, &font_montserrat_cyr_12, COL_CYAN, LV_ALIGN_TOP_LEFT, 12, 36, "THROTTLE");
    lbl_thr_raw = mk_label(scr, &font_montserrat_cyr_12, COL_WHITE, LV_ALIGN_TOP_LEFT, 4, 52, "RAW: ----");
    lbl_thr_out = mk_label(scr, &font_montserrat_cyr_14, COL_GREEN, LV_ALIGN_TOP_LEFT, 4, 68, "OUT:  0%");

    bar_thr = lv_bar_create(scr);
    lv_obj_set_size(bar_thr, 18, 96);
    lv_obj_set_pos(bar_thr, 6, 88);
    lv_bar_set_range(bar_thr, 0, 100);
    lv_bar_set_value(bar_thr, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar_thr, COL_DARK, 0);
    lv_obj_set_style_border_color(bar_thr, COL_GRAY, 0);
    lv_obj_set_style_border_width(bar_thr, 1, 0);
    lv_obj_set_style_bg_color(bar_thr, COL_GREEN, LV_PART_INDICATOR);

    lbl_thr_max_mark = mk_label(scr, &font_montserrat_cyr_10, COL_GRAY, LV_ALIGN_TOP_LEFT, 28, 88, "-M ----");
    lbl_thr_db_mark  = mk_label(scr, &font_montserrat_cyr_10, COL_ORANGE, LV_ALIGN_TOP_LEFT, 28, 130, "-DB ----");
    lbl_thr_min_mark = mk_label(scr, &font_montserrat_cyr_10, COL_GRAY, LV_ALIGN_TOP_LEFT, 28, 172, "-0 ----");

    // --- Права колонка: ГАЛЬМА (x: 90, w: 80) ---
    lbl_calib_brk_title = mk_label(scr, &font_montserrat_cyr_12, COL_RED, LV_ALIGN_TOP_LEFT, 106, 36, "BRAKE");
    lbl_brk_raw = mk_label(scr, &font_montserrat_cyr_12, COL_WHITE, LV_ALIGN_TOP_LEFT, 92, 52, "RAW: ----");
    lbl_brk_out = mk_label(scr, &font_montserrat_cyr_14, COL_RED, LV_ALIGN_TOP_LEFT, 92, 68, "OUT:  0%");

    bar_brk = lv_bar_create(scr);
    lv_obj_set_size(bar_brk, 18, 96);
    lv_obj_set_pos(bar_brk, 94, 88);
    lv_bar_set_range(bar_brk, 0, 100);
    lv_bar_set_value(bar_brk, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar_brk, COL_DARK, 0);
    lv_obj_set_style_border_color(bar_brk, COL_GRAY, 0);
    lv_obj_set_style_border_width(bar_brk, 1, 0);
    lv_obj_set_style_bg_color(bar_brk, COL_RED, LV_PART_INDICATOR);

    lbl_brk_max_mark = mk_label(scr, &font_montserrat_cyr_10, COL_GRAY, LV_ALIGN_TOP_LEFT, 116, 88, "-M ----");
    lbl_brk_db_mark  = mk_label(scr, &font_montserrat_cyr_10, COL_ORANGE, LV_ALIGN_TOP_LEFT, 116, 130, "-DB ----");
    lbl_brk_min_mark = mk_label(scr, &font_montserrat_cyr_10, COL_GRAY, LV_ALIGN_TOP_LEFT, 116, 172, "-0 ----");

    // --- Панель вибору кроку та підказок (y: 190..316) ---
    box_calib_step = lv_obj_create(scr);
    lv_obj_set_size(box_calib_step, 166, 124);
    lv_obj_align(box_calib_step, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_color(box_calib_step, lv_color_hex(0x111111), 0);
    lv_obj_set_style_border_color(box_calib_step, COL_CYAN, 0);
    lv_obj_set_style_border_width(box_calib_step, 1, 0);
    lv_obj_set_style_radius(box_calib_step, 5, 0);
    lv_obj_clear_flag(box_calib_step, LV_OBJ_FLAG_SCROLLABLE);

    lbl_calib_step = mk_label(box_calib_step, &font_montserrat_cyr_12, COL_YELLOW, LV_ALIGN_TOP_MID, 0, 2, "STEP");
    lbl_calib_val  = mk_label(box_calib_step, &font_montserrat_cyr_12, COL_WHITE, LV_ALIGN_TOP_MID, 0, 22, "VAL");
    lbl_calib_hint = mk_label(box_calib_step, &font_montserrat_cyr_10, COL_CYAN, LV_ALIGN_TOP_MID, 0, 46, "[+] Capture  [-] Tune");
    lbl_calib_next_hint = mk_label(box_calib_step, &font_montserrat_cyr_10, COL_GRAY, LV_ALIGN_TOP_MID, 0, 70, "[MODE]: Next step");
    lbl_calib_exit_hint = mk_label(box_calib_step, &font_montserrat_cyr_10, COL_GRAY, LV_ALIGN_TOP_MID, 0, 88, "[MODE Hold]: Exit");
}

static void calib_refresh(void)
{
    if (!scr_calib || !lbl_calib_src) return;

    const bool is_disp = (g_set.thr_src == SRC_DISPLAY);
    const bool ukr = (g_set.lang == 1);

    if (lbl_calib_title) lv_label_set_text(lbl_calib_title, ukr ? "КАЛІБРУВАННЯ" : "CALIBRATION");
    if (lbl_calib_thr_title) lv_label_set_text(lbl_calib_thr_title, ukr ? "ГАЗ" : "THROTTLE");
    if (lbl_calib_brk_title) lv_label_set_text(lbl_calib_brk_title, ukr ? "ГАЛЬМА" : "BRAKE");
    if (lbl_calib_next_hint) lv_label_set_text(lbl_calib_next_hint, ukr ? "[MODE]: Наступний крок" : "[MODE]: Next step");
    if (lbl_calib_exit_hint) lv_label_set_text(lbl_calib_exit_hint, ukr ? "[Утрим. MODE]: Вихід" : "[MODE Hold]: Exit");

    if (ukr) {
        lv_label_set_text(lbl_calib_src, is_disp ? "ДЖЕРЕЛО: ДИСПЛЕЙ" : "ДЖЕРЕЛО: НИЗ (CAN)");
    } else {
        lv_label_set_text(lbl_calib_src, is_disp ? "SRC: DISPLAY" : "SRC: MAIN / LOWER (CAN)");
    }
    lv_obj_set_style_text_color(lbl_calib_src, is_disp ? COL_GREEN : COL_CYAN, 0);

    const DisplayRxData &rx = display_rx();
    int raw_thr = is_disp ? throttle_read_raw() : rx.lower_thr_raw;
    int raw_brk = is_disp ? brake_read_raw() : rx.lower_brk_raw;

    int min_t = s_cur_calib.thr_min + s_cur_calib.thr_deadband;
    int max_t = (s_cur_calib.thr_max > min_t) ? s_cur_calib.thr_max : (min_t + 1);
    int pct_t = (raw_thr <= min_t) ? 0 : (raw_thr >= max_t) ? 100 : (int)((long)(raw_thr - min_t) * 100 / (max_t - min_t));

    int min_b = s_cur_calib.brk_min + s_cur_calib.brk_deadband;
    int max_b = (s_cur_calib.brk_max > min_b) ? s_cur_calib.brk_max : (min_b + 1);
    int pct_b = (raw_brk <= min_b) ? 0 : (raw_brk >= max_b) ? 100 : (int)((long)(raw_brk - min_b) * 100 / (max_b - min_b));

    char b[48];
    snprintf(b, sizeof(b), ukr ? "СИРЕ: %d" : "RAW: %d", raw_thr);
    lv_label_set_text(lbl_thr_raw, b);

    snprintf(b, sizeof(b), ukr ? "ВИХІД: %2d%%" : "OUT: %2d%%", pct_t);
    lv_label_set_text(lbl_thr_out, b);
    lv_bar_set_value(bar_thr, pct_t, LV_ANIM_OFF);

    snprintf(b, sizeof(b), "-M %d", s_cur_calib.thr_max);
    lv_label_set_text(lbl_thr_max_mark, b);
    snprintf(b, sizeof(b), "-DB %d", min_t);
    lv_label_set_text(lbl_thr_db_mark, b);
    snprintf(b, sizeof(b), "-0 %d", s_cur_calib.thr_min);
    lv_label_set_text(lbl_thr_min_mark, b);

    snprintf(b, sizeof(b), ukr ? "СИРЕ: %d" : "RAW: %d", raw_brk);
    lv_label_set_text(lbl_brk_raw, b);

    snprintf(b, sizeof(b), ukr ? "ВИХІД: %2d%%" : "OUT: %2d%%", pct_b);
    lv_label_set_text(lbl_brk_out, b);
    lv_bar_set_value(bar_brk, pct_b, LV_ANIM_OFF);

    snprintf(b, sizeof(b), "-M %d", s_cur_calib.brk_max);
    lv_label_set_text(lbl_brk_max_mark, b);
    snprintf(b, sizeof(b), "-DB %d", min_b);
    lv_label_set_text(lbl_brk_db_mark, b);
    snprintf(b, sizeof(b), "-0 %d", s_cur_calib.brk_min);
    lv_label_set_text(lbl_brk_min_mark, b);

    switch (s_calib_step) {
        case 0:
            lv_label_set_text(lbl_calib_step, ukr ? "> 1. ГАЗ: МІНІМУМ <" : "> 1. THROTTLE MIN <");
            snprintf(b, sizeof(b), ukr ? "Мін: %d (Сире: %d)" : "Min: %d (Raw: %d)", s_cur_calib.thr_min, raw_thr);
            lv_label_set_text(lbl_calib_val, b);
            lv_label_set_text(lbl_calib_hint, ukr ? "[+] Зафіксувати   [-] -10" : "[+] Capture   [-] -10");
            lv_obj_set_style_border_color(box_calib_step, COL_CYAN, 0);
            break;
        case 1:
            lv_label_set_text(lbl_calib_step, ukr ? "> 2. ГАЗ: МЕРТВА ЗОНА <" : "> 2. THR DEADBAND <");
            snprintf(b, sizeof(b), ukr ? "Мертва зона: +%d" : "Deadband: +%d", s_cur_calib.thr_deadband);
            lv_label_set_text(lbl_calib_val, b);
            lv_label_set_text(lbl_calib_hint, "[+] +5            [-] -5");
            lv_obj_set_style_border_color(box_calib_step, COL_ORANGE, 0);
            break;
        case 2:
            lv_label_set_text(lbl_calib_step, ukr ? "> 3. ГАЗ: МАКСИМУМ <" : "> 3. THROTTLE MAX <");
            snprintf(b, sizeof(b), ukr ? "Макс: %d (Сире: %d)" : "Max: %d (Raw: %d)", s_cur_calib.thr_max, raw_thr);
            lv_label_set_text(lbl_calib_val, b);
            lv_label_set_text(lbl_calib_hint, ukr ? "[+] Зафіксувати   [-] -10" : "[+] Capture   [-] -10");
            lv_obj_set_style_border_color(box_calib_step, COL_GREEN, 0);
            break;
        case 3:
            lv_label_set_text(lbl_calib_step, ukr ? "> 4. ГАЛЬМА: МІНІМУМ <" : "> 4. BRAKE MIN <");
            snprintf(b, sizeof(b), ukr ? "Мін: %d (Сире: %d)" : "Min: %d (Raw: %d)", s_cur_calib.brk_min, raw_brk);
            lv_label_set_text(lbl_calib_val, b);
            lv_label_set_text(lbl_calib_hint, ukr ? "[+] Зафіксувати   [-] -10" : "[+] Capture   [-] -10");
            lv_obj_set_style_border_color(box_calib_step, COL_CYAN, 0);
            break;
        case 4:
            lv_label_set_text(lbl_calib_step, ukr ? "> 5. ГАЛЬМА: МЕРТВА ЗОНА <" : "> 5. BRK DEADBAND <");
            snprintf(b, sizeof(b), ukr ? "Мертва зона: +%d" : "Deadband: +%d", s_cur_calib.brk_deadband);
            lv_label_set_text(lbl_calib_val, b);
            lv_label_set_text(lbl_calib_hint, "[+] +5            [-] -5");
            lv_obj_set_style_border_color(box_calib_step, COL_ORANGE, 0);
            break;
        case 5:
            lv_label_set_text(lbl_calib_step, ukr ? "> 6. ГАЛЬМА: МАКСИМУМ <" : "> 6. BRAKE MAX <");
            snprintf(b, sizeof(b), ukr ? "Макс: %d (Сире: %d)" : "Max: %d (Raw: %d)", s_cur_calib.brk_max, raw_brk);
            lv_label_set_text(lbl_calib_val, b);
            lv_label_set_text(lbl_calib_hint, ukr ? "[+] Зафіксувати   [-] -10" : "[+] Capture   [-] -10");
            lv_obj_set_style_border_color(box_calib_step, COL_RED, 0);
            break;
        case 6:
            lv_label_set_text(lbl_calib_step, ukr ? "> 7. ЗБЕРЕГТИ Й ВИЙТИ <" : "> 7. SAVE & EXIT <");
            lv_label_set_text(lbl_calib_val, ukr ? "Запис у Flash (NVS)" : "Write to Flash (NVS)");
            lv_label_set_text(lbl_calib_hint, ukr ? "[+] або [MODE]: Запис" : "[+] or [MODE]: Save");
            lv_obj_set_style_border_color(box_calib_step, COL_YELLOW, 0);
            break;
    }
}

static void calib_nav(uint8_t id, uint8_t event)
{
    if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
        ui_show_screen(2);
        return;
    }
    if (event != EBT_BTN_SHORT) return;

    const bool is_disp = (g_set.thr_src == SRC_DISPLAY);
    const DisplayRxData &rx = display_rx();
    int live_thr = is_disp ? throttle_read_raw() : rx.lower_thr_raw;
    int live_brk = is_disp ? brake_read_raw() : rx.lower_brk_raw;

    if (id == EBT_BTN_MODE) {
        if (s_calib_step == 6) {
            goto do_save;
        } else {
            s_calib_step = (s_calib_step + 1) % 7;
        }
    } else if (id == EBT_BTN_PLUS) {
        switch (s_calib_step) {
            case 0: s_cur_calib.thr_min = live_thr; break;
            case 1: s_cur_calib.thr_deadband += 5; break;
            case 2: s_cur_calib.thr_max = live_thr; break;
            case 3: s_cur_calib.brk_min = live_brk; break;
            case 4: s_cur_calib.brk_deadband += 5; break;
            case 5: s_cur_calib.brk_max = live_brk; break;
            case 6: goto do_save;
        }
    } else if (id == EBT_BTN_MINUS) {
        switch (s_calib_step) {
            case 0: if (s_cur_calib.thr_min >= 10) s_cur_calib.thr_min -= 10; break;
            case 1: if (s_cur_calib.thr_deadband >= 5) s_cur_calib.thr_deadband -= 5; break;
            case 2: if (s_cur_calib.thr_max > s_cur_calib.thr_min + 10) s_cur_calib.thr_max -= 10; break;
            case 3: if (s_cur_calib.brk_min >= 10) s_cur_calib.brk_min -= 10; break;
            case 4: if (s_cur_calib.brk_deadband >= 5) s_cur_calib.brk_deadband -= 5; break;
            case 5: if (s_cur_calib.brk_max > s_cur_calib.brk_min + 10) s_cur_calib.brk_max -= 10; break;
            case 6: s_calib_step = 5; break;
        }
    }
    calib_refresh();
    return;

do_save:
    if (is_disp) {
        bool valid = (s_cur_calib.thr_max > s_cur_calib.thr_min + s_cur_calib.thr_deadband) &&
                     (s_cur_calib.brk_max > s_cur_calib.brk_min + s_cur_calib.brk_deadband);
        if (valid) {
            ESP_LOGI("CALIB", "CALIBRATION DONE, OK (DISPLAY: thr=%u..%u db=%u, brk=%u..%u db=%u)",
                     s_cur_calib.thr_min, s_cur_calib.thr_max, s_cur_calib.thr_deadband,
                     s_cur_calib.brk_min, s_cur_calib.brk_max, s_cur_calib.brk_deadband);
        } else {
            ESP_LOGE("CALIB", "CALIBRATION ERROR: invalid parameters (thr_max <= thr_min or brk_max <= brk_min)!");
        }
        g_set.disp_thr_min      = s_cur_calib.thr_min;
        g_set.disp_thr_max      = s_cur_calib.thr_max;
        g_set.disp_thr_deadband = s_cur_calib.thr_deadband;
        g_set.disp_brk_min      = s_cur_calib.brk_min;
        g_set.disp_brk_max      = s_cur_calib.brk_max;
        g_set.disp_brk_deadband = s_cur_calib.brk_deadband;
        disp_settings_save();
        controls_set_calib(s_cur_calib);
    } else {
        bool valid = (s_cur_calib.thr_max > s_cur_calib.thr_min + s_cur_calib.thr_deadband) &&
                     (s_cur_calib.brk_max > s_cur_calib.brk_min + s_cur_calib.brk_deadband);
        if (valid) {
            ESP_LOGI("CALIB", "CALIBRATION DONE, OK (sent to LOWER)");
        } else {
            ESP_LOGE("CALIB", "CALIBRATION ERROR: invalid parameters for LOWER!");
        }
        uint8_t buf[8];
        ebt_settings_wr_t sw;
        sw.key = EBT_SET_LOWER_THR_MIN; sw.val = s_cur_calib.thr_min; ebt_settings_wr_pack(buf, &sw); can_send_std(EBT_ID_SETTINGS_WR, buf);
        sw.key = EBT_SET_LOWER_THR_MAX; sw.val = s_cur_calib.thr_max; ebt_settings_wr_pack(buf, &sw); can_send_std(EBT_ID_SETTINGS_WR, buf);
        sw.key = EBT_SET_LOWER_THR_DB;  sw.val = s_cur_calib.thr_deadband; ebt_settings_wr_pack(buf, &sw); can_send_std(EBT_ID_SETTINGS_WR, buf);
        sw.key = EBT_SET_LOWER_BRK_MIN; sw.val = s_cur_calib.brk_min; ebt_settings_wr_pack(buf, &sw); can_send_std(EBT_ID_SETTINGS_WR, buf);
        sw.key = EBT_SET_LOWER_BRK_MAX; sw.val = s_cur_calib.brk_max; ebt_settings_wr_pack(buf, &sw); can_send_std(EBT_ID_SETTINGS_WR, buf);
        sw.key = EBT_SET_LOWER_BRK_DB;  sw.val = s_cur_calib.brk_deadband; ebt_settings_wr_pack(buf, &sw); can_send_std(EBT_ID_SETTINGS_WR, buf);
        sw.key = EBT_SET_LOWER_CALIB_SAVE; sw.val = 1; ebt_settings_wr_pack(buf, &sw); can_send_std(EBT_ID_SETTINGS_WR, buf);
    }
    ui_show_screen(2);
}

// ── екран тестування дисплея (Selftest & PWM 10%) ──────────────────────────────
static lv_obj_t *selftest_main_cont = NULL;
static lv_obj_t *lbl_selftest_title = NULL;
static lv_obj_t *lbl_selftest_bright = NULL;
static lv_obj_t *lbl_selftest_duty = NULL;
static lv_obj_t *lbl_selftest_lux = NULL;
static lv_obj_t *lbl_selftest_hint = NULL;
static lv_obj_t *lbl_selftest_fullscreen_hint = NULL;
static lv_obj_t *selftest_color_bars[5] = {};
static lv_obj_t *selftest_grad_green[8] = {};
static lv_obj_t *selftest_grad_gray[8] = {};

static int s_selftest_pattern = 0; // 0=Bars+Grad, 1=Red, 2=Green, 3=Blue, 4=White, 5=Black
static uint8_t s_test_brightness = 70;

static void selftest_refresh(void)
{
    if (!scr_selftest) return;

    if (s_selftest_pattern == 0) {
        // Загальний оглядовий екран зі смугами та градієнтами
        lv_obj_clear_flag(selftest_main_cont, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_selftest_fullscreen_hint, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(scr_selftest, COL_BG, 0);

        char b[48];
        snprintf(b, sizeof(b), "BRIGHTNESS: %u%%", s_test_brightness);
        lv_label_set_text(lbl_selftest_bright, b);

        uint32_t duty = backlight_get_duty();
        snprintf(b, sizeof(b), "Duty: %u / 255 (20 kHz PWM)", (unsigned int)duty);
        lv_label_set_text(lbl_selftest_duty, b);

        float lux = 0;
        if (veml7700_get_lux(&lux)) {
            snprintf(b, sizeof(b), "VEML7700 Lux: %.1f lx", lux);
        } else {
            snprintf(b, sizeof(b), "VEML7700: no sensor");
        }
        lv_label_set_text(lbl_selftest_lux, b);
    } else {
        // Повноекранна заливка одним кольором
        lv_obj_add_flag(selftest_main_cont, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_selftest_fullscreen_hint, LV_OBJ_FLAG_HIDDEN);

        lv_color_t bg_col = COL_BG;
        lv_color_t txt_col = COL_WHITE;
        const char *name = "";

        switch (s_selftest_pattern) {
            case 1: bg_col = lv_color_hex(0xFF0000); txt_col = COL_WHITE; name = "FULL RED\n(0xFF0000)"; break;
            case 2: bg_col = lv_color_hex(0x00FF00); txt_col = COL_BG;    name = "FULL GREEN\n(0x00FF00)"; break;
            case 3: bg_col = lv_color_hex(0x0000FF); txt_col = COL_WHITE; name = "FULL BLUE\n(0x0000FF)"; break;
            case 4: bg_col = lv_color_hex(0xFFFFFF); txt_col = COL_BG;    name = "FULL WHITE\n(0xFFFFFF)"; break;
            case 5: bg_col = lv_color_hex(0x000000); txt_col = lv_color_hex(0x555555); name = "FULL BLACK\n(0x000000)"; break;
        }
        lv_obj_set_style_bg_color(scr_selftest, bg_col, 0);

        char b[128];
        snprintf(b, sizeof(b), "%s\n\nBright: %u%%\nDuty: %u/255\n\n[+/-]: Bright 10%%\n[MODE]: Next Color\n[Hold MODE]: Exit",
                 name, s_test_brightness, (unsigned int)backlight_get_duty());
        lv_label_set_text(lbl_selftest_fullscreen_hint, b);
        lv_obj_set_style_text_color(lbl_selftest_fullscreen_hint, txt_col, 0);
    }
}

static void selftest_nav(uint8_t id, uint8_t event)
{
    if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
        ui_show_screen(2);
        return;
    }
    if (event != EBT_BTN_SHORT) return;

    if (id == EBT_BTN_PLUS) {
        s_test_brightness = (s_test_brightness <= 90) ? (s_test_brightness + 10) : 100;
        backlight_set(s_test_brightness);
        selftest_refresh();
    } else if (id == EBT_BTN_MINUS) {
        s_test_brightness = (s_test_brightness >= 10) ? (s_test_brightness - 10) : 0;
        backlight_set(s_test_brightness);
        selftest_refresh();
    } else if (id == EBT_BTN_MODE) {
        s_selftest_pattern = (s_selftest_pattern + 1) % 6;
        selftest_refresh();
    }
}

static void build_selftest(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lbl_selftest_fullscreen_hint = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_selftest_fullscreen_hint, &font_montserrat_cyr_14, 0);
    lv_obj_set_style_text_align(lbl_selftest_fullscreen_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl_selftest_fullscreen_hint, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(lbl_selftest_fullscreen_hint, LV_OBJ_FLAG_HIDDEN);

    selftest_main_cont = lv_obj_create(scr);
    lv_obj_remove_style_all(selftest_main_cont);
    lv_obj_set_size(selftest_main_cont, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(selftest_main_cont, LV_OBJ_FLAG_SCROLLABLE);

    lbl_selftest_title = mk_label(selftest_main_cont, &font_montserrat_cyr_16, COL_YELLOW, LV_ALIGN_TOP_MID, 0, 6, "DISPLAY SELFTEST");

    // Блок яскравості
    lbl_selftest_bright = mk_label(selftest_main_cont, &font_montserrat_cyr_16, COL_WHITE, LV_ALIGN_TOP_MID, 0, 26, "BRIGHTNESS: 70%");
    lbl_selftest_duty   = mk_label(selftest_main_cont, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_TOP_MID, 0, 46, "Duty: 178 / 255 (20 kHz)");
    lbl_selftest_lux    = mk_label(selftest_main_cont, &font_montserrat_cyr_12, COL_CYAN, LV_ALIGN_TOP_MID, 0, 62, "VEML7700 Lux: -- lx");

    // Кольорові смуги (Primary bars: R, G, B, W, Gray)
    const lv_color_t bar_colors[5] = {
        lv_color_hex(0xFF0000), // Red
        lv_color_hex(0x00FF00), // Green
        lv_color_hex(0x0000FF), // Blue
        lv_color_hex(0xFFFFFF), // White
        lv_color_hex(0x777777), // Gray
    };
    int bar_y = 80;
    for (int i = 0; i < 5; i++) {
        lv_obj_t *bar = lv_obj_create(selftest_main_cont);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 156, 11);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, bar_y + i * 13);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bar, bar_colors[i], 0);
        lv_obj_set_style_radius(bar, 2, 0);
        selftest_color_bars[i] = bar;
    }

    // Зелений градієнт (G має 6 біт = 64 рівні в RGB565)
    mk_label(selftest_main_cont, &font_montserrat_cyr_10, COL_GREEN, LV_ALIGN_TOP_LEFT, 8, 150, "GREEN (6-bit G: 64 lvls)");
    int seg_w = 156 / 8; // 19 px
    for (int i = 0; i < 8; i++) {
        lv_obj_t *seg = lv_obj_create(selftest_main_cont);
        lv_obj_remove_style_all(seg);
        lv_obj_set_size(seg, seg_w - 1, 14);
        lv_obj_set_pos(seg, 8 + i * seg_w, 164);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        uint8_t g_val = (i + 1) * 32 - 1; // 31..255
        lv_obj_set_style_bg_color(seg, lv_color_make(0, g_val, 0), 0);
        selftest_grad_green[i] = seg;
    }

    // Сірий градієнт
    mk_label(selftest_main_cont, &font_montserrat_cyr_10, COL_GRAY, LV_ALIGN_TOP_LEFT, 8, 184, "GRAYSCALE (5-bit R/B: 32 lvls)");
    for (int i = 0; i < 8; i++) {
        lv_obj_t *seg = lv_obj_create(selftest_main_cont);
        lv_obj_remove_style_all(seg);
        lv_obj_set_size(seg, seg_w - 1, 14);
        lv_obj_set_pos(seg, 8 + i * seg_w, 198);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        uint8_t c_val = (i + 1) * 32 - 1;
        lv_obj_set_style_bg_color(seg, lv_color_make(c_val, c_val, c_val), 0);
        selftest_grad_gray[i] = seg;
    }

    // Підказки
    lbl_selftest_hint = mk_label(selftest_main_cont, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_BOTTOM_MID, 0, -6,
                                 "[+/-]: ШІМ 10%  [MODE]: Колір\n[Утрим. MODE]: Вихід");
    lv_obj_set_style_text_align(lbl_selftest_hint, LV_TEXT_ALIGN_CENTER, 0);
}

// ── екран калібрування датчика PAS та моніторингу імпульсів (Screen 7) ─────────
static lv_obj_t *lbl_pas_c_title = NULL;
static lv_obj_t *lbl_pas_c_pulses = NULL;
static lv_obj_t *lbl_pas_c_wheel = NULL;
static lv_obj_t *lbl_pas_c_state = NULL;
static lv_obj_t *box_pas_calib_calc = NULL;
static lv_obj_t *lbl_pas_c_prompt = NULL;
static lv_obj_t *lbl_pas_c_delta = NULL;
static lv_obj_t *lbl_pas_c_calc = NULL;
static lv_obj_t *lbl_pas_c_status = NULL;
static lv_obj_t *lbl_pas_c_hint_exit = NULL;

static uint16_t s_pas_base_pulses = 0;
static uint16_t s_wheel_base_pulses = 0;
static bool s_pas_base_init = false;
static int64_t s_pas_saved_toast_until = 0;
static int s_pas_saved_magnets = 12;

static void build_pas_calib(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lbl_pas_c_title = mk_label(scr, &font_montserrat_cyr_16, COL_CYAN, LV_ALIGN_TOP_MID, 0, 8, "PAS CALIBRATION");

    // Блок 1: Телеметрія імпульсів і швидкості
    lv_obj_t *box_mon = lv_obj_create(scr);
    lv_obj_set_size(box_mon, 164, 88);
    lv_obj_align(box_mon, LV_ALIGN_TOP_MID, 0, 32);
    lv_obj_set_style_bg_color(box_mon, lv_color_hex(0x11161d), 0);
    lv_obj_set_style_border_color(box_mon, lv_color_hex(0x2a3340), 0);
    lv_obj_set_style_border_width(box_mon, 1, 0);
    lv_obj_set_style_radius(box_mon, 6, 0);
    lv_obj_clear_flag(box_mon, LV_OBJ_FLAG_SCROLLABLE);

    lbl_pas_c_pulses = mk_label(box_mon, &font_montserrat_cyr_12, COL_CYAN, LV_ALIGN_TOP_LEFT, 4, 2, "PAS: 0 pls | 0.0 RPM");
    lbl_pas_c_wheel  = mk_label(box_mon, &font_montserrat_cyr_12, COL_WHITE, LV_ALIGN_TOP_LEFT, 4, 26, "WHEEL: 0 pls | 0.0 km/h");
    lbl_pas_c_state  = mk_label(box_mon, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_TOP_LEFT, 4, 50, "STATE: STOPPED");

    // Блок 2: Помічник калібрування 5 обертів
    box_pas_calib_calc = lv_obj_create(scr);
    lv_obj_set_size(box_pas_calib_calc, 164, 134);
    lv_obj_align(box_pas_calib_calc, LV_ALIGN_TOP_MID, 0, 126);
    lv_obj_set_style_bg_color(box_pas_calib_calc, lv_color_hex(0x141820), 0);
    lv_obj_set_style_border_color(box_pas_calib_calc, COL_YELLOW, 0);
    lv_obj_set_style_border_width(box_pas_calib_calc, 1, 0);
    lv_obj_set_style_radius(box_pas_calib_calc, 6, 0);
    lv_obj_clear_flag(box_pas_calib_calc, LV_OBJ_FLAG_SCROLLABLE);

    lbl_pas_c_prompt = mk_label(box_pas_calib_calc, &font_montserrat_cyr_12, COL_WHITE, LV_ALIGN_TOP_MID, 0, 4, "Крутніть 5 повних обертів:");
    lv_obj_set_style_text_align(lbl_pas_c_prompt, LV_TEXT_ALIGN_CENTER, 0);

    lbl_pas_c_delta  = mk_label(box_pas_calib_calc, &font_montserrat_cyr_16, COL_YELLOW, LV_ALIGN_TOP_MID, 0, 30, "Відлік: +0 імп.");
    lbl_pas_c_calc   = mk_label(box_pas_calib_calc, &font_montserrat_cyr_14, COL_GREEN, LV_ALIGN_TOP_MID, 0, 58, "Магнітів: 12 (12.0/об)");
    lbl_pas_c_status = mk_label(box_pas_calib_calc, &font_montserrat_cyr_12, COL_CYAN, LV_ALIGN_BOTTOM_MID, 0, -4, "[+] Обнулити  [MODE] Запис");
    lv_obj_set_style_text_align(lbl_pas_c_status, LV_TEXT_ALIGN_CENTER, 0);

    // Блок 3: Підказка виходу
    lbl_pas_c_hint_exit = mk_label(scr, &font_montserrat_cyr_12, COL_GRAY, LV_ALIGN_BOTTOM_MID, 0, -12, "[Утрим. MODE]: Назад");
}

static void pas_calib_refresh(void)
{
    if (!scr_pas_calib || !lbl_pas_c_pulses) return;
    const DisplayRxData &rx = display_rx();
    const bool ukr = (g_set.lang == 1);

    if (lbl_pas_c_title) {
        lv_label_set_text(lbl_pas_c_title, ukr ? "КАЛІБРУВАННЯ PAS" : "PAS CALIBRATION");
    }
    if (lbl_pas_c_prompt) {
        lv_label_set_text(lbl_pas_c_prompt, ukr ? "Крутніть 5 обертів педалей:" : "Turn 5 full pedal rotations:");
    }
    if (lbl_pas_c_hint_exit) {
        lv_label_set_text(lbl_pas_c_hint_exit, ukr ? "[Утрим. MODE]: Назад" : "[MODE Hold]: Back");
    }

    if (!s_pas_base_init) {
        s_pas_base_pulses = rx.pas_pulses;
        s_wheel_base_pulses = rx.wheel_pulses;
        s_pas_base_init = true;
    }

    int delta_pas = (int)rx.pas_pulses - (int)s_pas_base_pulses;
    if (delta_pas < 0) delta_pas += 65536;

    char buf[64];
    // Live PAS
    snprintf(buf, sizeof(buf), ukr ? "PAS: %u імп. | %.1f RPM" : "PAS: %u pls | %.1f RPM",
             (unsigned)rx.pas_pulses, rx.pas_cadence_rpm);
    lv_label_set_text(lbl_pas_c_pulses, buf);

    // Live Wheel
    snprintf(buf, sizeof(buf), ukr ? "КОЛЕСО: %u імп. | %.1f км/г" : "WHEEL: %u pls | %.1f km/h",
             (unsigned)rx.wheel_pulses, rx.speed_kmh);
    lv_label_set_text(lbl_pas_c_wheel, buf);

    // Live State
    bool active = (rx.ind_flags & IND_PAS) || (rx.pas_cadence_rpm > 1.0f);
    snprintf(buf, sizeof(buf), ukr ? "СТАН: %s (NVS: %u магн)" : "STATE: %s (NVS: %u mag)",
             active ? (ukr ? "КРУТИТЬСЯ" : "ACTIVE") : (ukr ? "СТОЯТЬ" : "STOPPED"),
             (unsigned)rx.pas_magnets);
    lv_label_set_text(lbl_pas_c_state, buf);
    lv_obj_set_style_text_color(lbl_pas_c_state, active ? COL_GREEN : COL_GRAY, 0);

    // Calibration delta
    snprintf(buf, sizeof(buf), ukr ? "Відлік: +%d імп." : "Count: +%d pulses", delta_pas);
    lv_label_set_text(lbl_pas_c_delta, buf);

    // Calculated magnets
    if (delta_pas > 0) {
        float per_rev = delta_pas / 5.0f;
        int mag = (int)roundf(per_rev);
        if (mag < 4) mag = 4;
        if (mag > 36) mag = 36;
        snprintf(buf, sizeof(buf), ukr ? "Магнітів: %d (%.1f / об)" : "Magnets: %d (%.1f / rev)",
                 mag, per_rev);
    } else {
        snprintf(buf, sizeof(buf), ukr ? "Магнітів: %u (поточні)" : "Magnets: %u (current)",
                 (unsigned)rx.pas_magnets);
    }
    lv_label_set_text(lbl_pas_c_calc, buf);

    // Toast or prompt
    int64_t now_us = esp_timer_get_time();
    if (now_us < s_pas_saved_toast_until) {
        snprintf(buf, sizeof(buf), ukr ? "ЗБЕРЕЖЕНО: %d МАГНІТІВ!" : "SAVED: %d MAGNETS!", s_pas_saved_magnets);
        lv_label_set_text(lbl_pas_c_status, buf);
        lv_obj_set_style_text_color(lbl_pas_c_status, COL_GREEN, 0);
        lv_obj_set_style_border_color(box_pas_calib_calc, COL_GREEN, 0);
    } else {
        lv_label_set_text(lbl_pas_c_status, ukr ? "[+] Скинути   [MODE] Запис" : "[+] Reset    [MODE] Save");
        lv_obj_set_style_text_color(lbl_pas_c_status, COL_CYAN, 0);
        lv_obj_set_style_border_color(box_pas_calib_calc, (delta_pas > 0) ? COL_YELLOW : COL_CYAN, 0);
    }
}

static void pas_calib_nav(uint8_t id, uint8_t event)
{
    if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
        ui_show_screen(2);
        return;
    }
    if (event != EBT_BTN_SHORT) return;

    if (id == EBT_BTN_PLUS) {
        // Скидання точки відліку
        s_pas_base_pulses = display_rx().pas_pulses;
        s_wheel_base_pulses = display_rx().wheel_pulses;
        pas_calib_refresh();
    } else if (id == EBT_BTN_MINUS) {
        // Назад у налаштування
        ui_show_screen(2);
    } else if (id == EBT_BTN_MODE) {
        int delta = (int)display_rx().pas_pulses - (int)s_pas_base_pulses;
        if (delta < 0) delta += 65536;
        int mag = (delta > 0) ? (int)roundf(delta / 5.0f) : (int)display_rx().pas_magnets;
        if (mag < 4) mag = 4;
        if (mag > 36) mag = 36;

        uint8_t buf[8];
        ebt_settings_wr_t sw = { (uint8_t)EBT_SET_PAS_PULSES_PER_REV, (uint32_t)mag };
        ebt_settings_wr_pack(buf, &sw);
        can_send_std(EBT_ID_SETTINGS_WR, buf);

        s_pas_saved_magnets = mag;
        s_pas_saved_toast_until = esp_timer_get_time() + 2500000ULL;
        pas_calib_refresh();
    }
}

// ── перемикання екранів (викликати під lvgl_port_lock) ─────────────────────────
static void ui_show_screen(int idx)
{
    int prev_screen = s_screen;
    s_screen = idx;
    if (idx == 2) {                 // вхід у SETUP
        if (prev_screen != 3 && prev_screen != 4 && prev_screen != 5 && prev_screen != 6 && prev_screen != 7) {     // якщо не повертаємось із Version/Dev/Calib/Selftest/PAS
            s_cursor  = N_SET - 1;      // щоб випадковий MODE не перемкнув джерело газу
            s_editing = false;
        }
        settings_refresh();
    } else if (idx == 3) {
        s_dev_taps = 0;
        if (lbl_dev_toast) lv_label_set_text(lbl_dev_toast, "");
        version_refresh();
    } else if (idx == 4) {
        if (s_dev_items[s_dev_cursor].placeholder) s_dev_cursor = 3; // починаємо з першого активного Dev-пункту
        dev_refresh();
    } else if (idx == 5) {
        s_calib_step = 0;
        if (g_set.thr_src == SRC_DISPLAY) {
            s_cur_calib = controls_get_calib();
        } else {
            if (s_cur_calib.thr_max <= s_cur_calib.thr_min) {
                s_cur_calib = { .thr_min = 1000, .thr_max = 3000, .thr_deadband = 40,
                                .brk_min = 1000, .brk_max = 3000, .brk_deadband = 40 };
            }
        }
        // Негайно повідомляємо нижню плату про заборону тяги та скидання у MODE_N
        uint8_t buf[8];
        ebt_settings_wr_t sw = { (uint8_t)EBT_SET_CALIB_ACTIVE, 1 };
        ebt_settings_wr_pack(buf, &sw);
        can_send_std(EBT_ID_SETTINGS_WR, buf);

        calib_refresh();
    } else if (idx == 6) {
        s_selftest_pattern = 0;
        s_test_brightness = backlight_get();
        backlight_set_auto(false);
        selftest_refresh();
    } else if (idx == 7) {
        s_pas_base_init = false;
        pas_calib_refresh();
    }

    if (prev_screen == 5 && idx != 5) {
        // Вихід із режиму калібрування — зняти блокування тяги на низу
        uint8_t buf[8];
        ebt_settings_wr_t sw = { (uint8_t)EBT_SET_CALIB_ACTIVE, 0 };
        ebt_settings_wr_pack(buf, &sw);
        can_send_std(EBT_ID_SETTINGS_WR, buf);
    }
    if (prev_screen == 6 && idx != 6) {
        // Відновити яскравість екрана при виході з тесту екрана
        disp_apply_brightness();
    disp_apply_screensaver();
    }
    lv_obj_t *s = (idx == 8) ? scr_blackbox : (idx == 7) ? scr_pas_calib : (idx == 6) ? scr_selftest : (idx == 5) ? scr_calib : (idx == 4) ? scr_dev : (idx == 3) ? scr_version : (idx == 2) ? scr_settings : (idx == 1) ? scr_stats : scr_dash;
    lv_scr_load(s);
}

// ── екран налаштувань ──────────────────────────────────────────────────────────
static void settings_refresh(void)
{
    if (lbl_settings_hdr) {
        lv_label_set_text(lbl_settings_hdr, (g_set.lang == 1) ? "НАЛАШТУВАННЯ" : "SETUP");
    }
    const bool sta_active = can_link_lower_online() && display_rx().wifi_sta_on;
    char buf[24];
    for (int i = 0; i < N_SET; i++) {
        const SetItem &it = s_items[i];
        bool disabled = (it.id == SET_PORTAL && sta_active);
        if      (disabled)             snprintf(buf, sizeof(buf), "STA");
        else if (it.type == ST_TOGGLE) snprintf(buf, sizeof(buf), *it.val ? "ON" : "OFF");
        else if (it.type == ST_CHOICE) snprintf(buf, sizeof(buf), "%s", it.opts[*it.val]);
        else if (it.type == ST_VALUE)  snprintf(buf, sizeof(buf), "%d %s", *it.val, it.unit);
        else                           snprintf(buf, sizeof(buf), ">");
        lv_label_set_text(s_vals[i], buf);

        const char *name = (g_set.lang == 1 && it.name_uk) ? it.name_uk : it.name_en;
        lv_label_set_text(lv_obj_get_child(s_rows[i], 0), name);

        bool cur = (i == s_cursor);
        lv_obj_set_style_bg_color(s_rows[i],
            cur ? (s_editing ? COL_CYAN : lv_color_hex(0x2A3340))
                : (disabled ? lv_color_hex(0x101010) : lv_color_hex(0x161616)), 0);
        if (disabled) {
            lv_obj_set_style_text_color(s_vals[i], lv_color_hex(0x555555), 0);
            lv_obj_set_style_text_color(lv_obj_get_child(s_rows[i], 0), lv_color_hex(0x555555), 0);
        } else {
            lv_obj_set_style_text_color(s_vals[i], (cur && s_editing) ? COL_BG : COL_WHITE, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(s_rows[i], 0),
                (cur && s_editing) ? COL_BG : (cur ? COL_CYAN : COL_WHITE), 0);
        }
    }
}

static void build_settings(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 0, 0);

    // header
    lv_obj_t *hdr = lv_obj_create(scr);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), 32);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(0x161616), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    lbl_settings_hdr = lv_label_create(hdr);
    lv_obj_set_style_text_font(lbl_settings_hdr, &font_montserrat_cyr_20, 0);
    lv_obj_set_style_text_color(lbl_settings_hdr, COL_CYAN, 0);
    lv_label_set_text(lbl_settings_hdr, (g_set.lang == 1) ? "НАЛАШТУВАННЯ" : "SETUP");
    lv_obj_align(lbl_settings_hdr, LV_ALIGN_LEFT_MID, 8, 0);

    // content (скрол-список)
    lv_obj_t *content = lv_obj_create(scr);
    lv_obj_remove_style_all(content);
    lv_obj_set_width(content, LV_PCT(100));
    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(content, 4, 0);
    lv_obj_set_style_pad_row(content, 4, 0);
    lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);

    for (int i = 0; i < N_SET; i++) {
        lv_obj_t *row = lv_obj_create(content);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), 32);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x161616), 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *nm = lv_label_create(row);   // child 0 = назва
        lv_obj_set_style_text_font(nm, &font_montserrat_cyr_16, 0);
        lv_obj_set_style_text_color(nm, COL_WHITE, 0);
        const char *name = (g_set.lang == 1 && s_items[i].name_uk) ? s_items[i].name_uk : s_items[i].name_en;
        lv_label_set_text(nm, name);
        lv_obj_align(nm, LV_ALIGN_LEFT_MID, 6, 0);

        lv_obj_t *vl = lv_label_create(row);   // child 1 = значення
        lv_obj_set_style_text_font(vl, &font_montserrat_cyr_16, 0);
        lv_obj_set_style_text_color(vl, COL_WHITE, 0);
        lv_label_set_text(vl, "");
        lv_obj_align(vl, LV_ALIGN_RIGHT_MID, -8, 0);

        s_rows[i] = row;
        s_vals[i] = vl;
    }
    settings_refresh();
}

// ── навігація меню (PLUS/MINUS — курсор/значення, MODE — увійти/редагувати) ─────
static void settings_nav(uint8_t id, uint8_t event)
{
    // MODE-long виходить на дашборд або скасовує редагування
    if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
        if (s_editing) {
            s_editing = false;
            disp_settings_load();
            settings_refresh();
        } else {
            ui_show_screen(0);
        }
        return;
    }
    if (event != EBT_BTN_SHORT) return;   // решта реагує лише на коротке

    SetItem &it = s_items[s_cursor];

    if (s_editing) {                      // режим редагування значення
        if (id == EBT_BTN_PLUS  && it.val) {
            *it.val = LV_MIN(*it.val + it.vstep, it.vmax);
            if (it.id == SET_BRIGHT) disp_apply_brightness();
        }
        if (id == EBT_BTN_MINUS && it.val) {
            *it.val = LV_MAX(*it.val - it.vstep, it.vmin);
            if (it.id == SET_BRIGHT) disp_apply_brightness();
        }
        if (id == EBT_BTN_MODE)          { s_editing = false; disp_settings_save(); }   // зберегти й вийти
        settings_refresh();
        return;
    }

    if (id == EBT_BTN_PLUS)  { if (--s_cursor < 0)      s_cursor = N_SET - 1; }   // вгору
    if (id == EBT_BTN_MINUS) { if (++s_cursor >= N_SET) s_cursor = 0;          }  // вниз
    if (id == EBT_BTN_MODE) {
        if (it.id == SET_PORTAL && can_link_lower_online() && display_rx().wifi_sta_on) {
            // Заблоковано, поки активний домашній Wi-Fi STA (Dev-режим)
            return;
        }
        if      (it.type == ST_TOGGLE && it.val)      {
            *it.val = !*it.val;
            if (it.id == SET_VESC_BT) s_vesc_bt_local_ms = esp_timer_get_time() / 1000;
            disp_settings_save();
        }
        else if (it.id == SET_BRIGHT)                 s_editing = true;
        else if (it.type == ST_CHOICE && it.val)      { *it.val = (*it.val + 1) % it.nopts; disp_settings_save(); }
        else if (it.type == ST_VALUE)                 s_editing = true;
        else if (it.id == SET_PAS_CALIB)              { ui_show_screen(7); return; }
        else if (it.id == SET_SELFTEST)               { ui_show_screen(6); return; }
        else if (it.id == SET_VERSION)                { ui_show_screen(3); return; }
        else if (it.id == SET_CALIB_ADC)              { ui_show_screen(5); return; }
        else if (it.id == SET_EXIT)                   { ui_show_screen(0); return; }
    }
    lv_obj_scroll_to_view(s_rows[s_cursor], LV_ANIM_ON);
    settings_refresh();
}

// ── диспетчер кнопок: дисплей сам вирішує, що локально, а що — в низ ────────────
// Повертає true, якщо подію оброблено на дисплеї (тоді в низ слати НЕ треба).
// ── POWEROFF ──────────────────────────────────────────────────────────────────
// MODE-long -> екран "Powering off" + смужка за g_set.poweroff_ms -> команда вниз
// -> опустити DISP_PWR_HOLD (живлення дисплея зникає). Викликається з диспетчера.
static void send_cmd(uint8_t cmd_id, uint8_t arg);   // forward

static bool s_poweroff = false;

static void poweroff_release_latch(lv_timer_t *t)
{
    disp_ign_latch_set(false);            // <- знімаємо підхват живлення (GPIO1 -> 0, оптопара розімкнена)
    int pwr_pin = disp_pwr_hold_pin();
    if (pwr_pin >= 0) {
        gpio_set_level((gpio_num_t)pwr_pin, 0);   // <- тут живлення зникає
    }
    (void)t;
}

static void poweroff_finish(lv_timer_t *t)
{
    // Кінець анімації: команда вниз (низ теж гаситься), пауза 150 мс неблокуючим LVGL-таймером, зняти живлення.
    send_cmd(EBT_CMD_POWEROFF, 0);
    controls_can_quiet();                 // дисплей більше не шле CAN
    lv_timer_t *tm2 = lv_timer_create(poweroff_release_latch, 150, NULL);
    if (tm2) {
        lv_timer_set_repeat_count(tm2, 1);
    } else {
        poweroff_release_latch(NULL);
    }
    (void)t;
}

void ui_start_poweroff(void)
{
    if (s_poweroff) return;               // вже гасимось
    if (!lvgl_port_lock(100)) return;
    s_poweroff = true;

    int dur = g_set.poweroff_ms;
    if (dur < 300) dur = 300;

    static lv_obj_t *scr_po = NULL;
    static lv_obj_t *lbl_po = NULL;
    static lv_obj_t *bar_po = NULL;
    if (!scr_po) {
        scr_po = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(scr_po, lv_color_hex(0x000000), 0);
        lv_obj_clear_flag(scr_po, LV_OBJ_FLAG_SCROLLABLE);

        lbl_po = lv_label_create(scr_po);
        lv_obj_set_style_text_font(lbl_po, &font_montserrat_cyr_20, 0);
        lv_obj_set_style_text_color(lbl_po, lv_color_hex(0xE5A50A), 0);
        lv_obj_align(lbl_po, LV_ALIGN_CENTER, 0, -20);

        bar_po = lv_bar_create(scr_po);
        lv_obj_set_size(bar_po, 140, 8);
        lv_obj_align(bar_po, LV_ALIGN_CENTER, 0, 14);
        lv_obj_set_style_bg_color(bar_po, lv_color_hex(0x222222), LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar_po, lv_color_hex(0xE5A50A), LV_PART_INDICATOR);
        lv_bar_set_range(bar_po, 0, 100);
    }
    lv_label_set_text(lbl_po, (g_set.lang == 1) ? "Вимкнення..." : "Powering off");
    lv_bar_set_value(bar_po, 100, LV_ANIM_OFF);
    // смужка з'їжджає 100 -> 0 за dur
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, bar_po);
    lv_anim_set_values(&a, 100, 0);
    lv_anim_set_time(&a, dur);
    lv_anim_set_exec_cb(&a, [](void *o, int32_t v){ lv_bar_set_value((lv_obj_t*)o, v, LV_ANIM_OFF); });
    lv_anim_start(&a);

    lv_scr_load(scr_po);

    // після dur — фактичне вимкнення (one-shot таймер)
    lv_timer_t *tm = lv_timer_create(poweroff_finish, dur, NULL);
    lv_timer_set_repeat_count(tm, 1);

    lvgl_port_unlock();
}

// Семантична команда на низ (0x201). Дисплей ВИРІШУЄ, низ ВИКОНУЄ —
// сирі BTN_EVENT більше не шлемо.
static void send_cmd(uint8_t cmd_id, uint8_t arg)
{
    static uint8_t c = 0;
    ebt_user_cmd_msg_t m = {};
    m.cmd_id = cmd_id; m.arg = arg; m.counter = c++;
    uint8_t buf[8] = {};
    ebt_user_cmd_pack(buf, &m);
    can_send_std(EBT_ID_USER_CMD, buf);
    ESP_LOGI("CMD", "-> низ: cmd=%u arg=%u", cmd_id, arg);
}

// ── Модальне вікно підтвердження Reset Trip (STATS 2/2, Hold [-]) ───────────
static void trip_modal_hide(void)
{
    if (s_trip_modal) {
        lv_obj_del(s_trip_modal);
        s_trip_modal = NULL;
    }
}

static void trip_modal_show(void)
{
    trip_modal_hide();
    const bool ukr = (g_set.lang == 1);

    s_trip_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_trip_modal, 162, 164);
    lv_obj_align(s_trip_modal, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_trip_modal, lv_color_hex(0x141820), 0);
    lv_obj_set_style_bg_opa(s_trip_modal, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_trip_modal, COL_YELLOW, 0);
    lv_obj_set_style_border_width(s_trip_modal, 2, 0);
    lv_obj_set_style_radius(s_trip_modal, 10, 0);
    lv_obj_set_style_pad_all(s_trip_modal, 8, 0);
    lv_obj_clear_flag(s_trip_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(s_trip_modal);
    lv_label_set_text(t, ukr ? "СКИНУТИ\nTRIP?" : "RESET\nTRIP?");
    lv_obj_set_width(t, 144);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(t, &font_montserrat_cyr_20, 0);
    lv_obj_set_style_text_color(t, COL_YELLOW, 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 4);

    lv_obj_t *sub = lv_label_create(s_trip_modal);
    lv_label_set_text(sub, ukr ? "Пробіг, час, макс." : "Dist, time, max spd");
    lv_obj_set_width(sub, 144);
    lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(sub, &font_montserrat_cyr_14, 0);
    lv_obj_set_style_text_color(sub, COL_GRAY, 0);
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, 10);

    lv_obj_t *btn_yes = lv_label_create(s_trip_modal);
    lv_label_set_text(btn_yes, ukr ? "[+] ТАК" : "[+] YES");
    lv_obj_set_style_text_font(btn_yes, &font_montserrat_cyr_16, 0);
    lv_obj_set_style_text_color(btn_yes, COL_GREEN, 0);
    lv_obj_align(btn_yes, LV_ALIGN_BOTTOM_LEFT, 4, -4);

    lv_obj_t *btn_no = lv_label_create(s_trip_modal);
    lv_label_set_text(btn_no, ukr ? "[-] НІ" : "[-] NO");
    lv_obj_set_style_text_font(btn_no, &font_montserrat_cyr_16, 0);
    lv_obj_set_style_text_color(btn_no, COL_RED, 0);
    lv_obj_align(btn_no, LV_ALIGN_BOTTOM_RIGHT, -4, -4);
}

static void trip_modal_nav(uint8_t id, uint8_t event)
{
    if (event != EBT_BTN_SHORT) return;
    if (id == EBT_BTN_PLUS) {
        send_cmd(EBT_CMD_TRIP_RESET, 0);
        s_max_speed = 0.0f;
        trip_modal_hide();
        s_stats_page = 0;
        stats_apply_page();
    } else if (id == EBT_BTN_MINUS || id == EBT_BTN_MODE) {
        trip_modal_hide();
    }
}

// ── Модальне вікно безпечного Bluetooth-сполучення ───────────────────────────
static lv_obj_t *s_bt_modal = NULL;
static lv_obj_t *s_bt_lbl_title = NULL;
static lv_obj_t *s_bt_lbl_device = NULL;
static lv_obj_t *s_bt_lbl_pin = NULL;
static lv_obj_t *s_bt_lbl_timer = NULL;
static lv_obj_t *s_bt_btn_ignore = NULL;
static lv_obj_t *s_bt_btn_disable = NULL;
static int s_bt_btn_selected = 0; // 0 = Ignore 5m, 1 = Disable BT
enum BtModalState {
    BT_MODAL_NONE = 0,
    BT_MODAL_ACTIVE,
    BT_MODAL_SUCCESS
};
static BtModalState s_bt_modal_state = BT_MODAL_NONE;
static uint32_t s_bt_pair_pin = 0;
static int s_bt_pair_timeout_s = 60;
static int64_t s_bt_pair_start_us = 0;
static int64_t s_bt_success_start_us = 0;
static char s_bt_dev_name[24] = "Смартфон";

static void ui_bt_modal_hide(void);

static void bt_modal_update_buttons(void)
{
    if (!s_bt_btn_ignore || !s_bt_btn_disable) return;
    if (s_bt_btn_selected == 0) {
        lv_obj_set_style_bg_color(s_bt_btn_ignore, COL_CYAN, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_bt_btn_ignore, 0), COL_BG, 0);
        lv_obj_set_style_bg_color(s_bt_btn_disable, lv_color_hex(0x2A3340), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_bt_btn_disable, 0), COL_WHITE, 0);
    } else {
        lv_obj_set_style_bg_color(s_bt_btn_ignore, lv_color_hex(0x2A3340), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_bt_btn_ignore, 0), COL_WHITE, 0);
        lv_obj_set_style_bg_color(s_bt_btn_disable, COL_RED, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_bt_btn_disable, 0), COL_WHITE, 0);
    }
}

static void bt_modal_nav(uint8_t id, uint8_t event)
{
    if (s_bt_modal_state != BT_MODAL_ACTIVE) return;

    if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
        can_send_bt_pair_resp(0); // dismiss
        s_bt_modal_state = BT_MODAL_NONE;
        ui_bt_modal_hide();
        return;
    }
    if (event != EBT_BTN_SHORT) return;

    if (id == EBT_BTN_PLUS || id == EBT_BTN_MINUS) {
        s_bt_btn_selected = 1 - s_bt_btn_selected;
        bt_modal_update_buttons();
    } else if (id == EBT_BTN_MODE) {
        if (s_bt_btn_selected == 0) {
            can_send_bt_pair_resp(1); // Ignore 5 min
        } else {
            can_send_bt_pair_resp(2); // Disable BT
        }
        s_bt_modal_state = BT_MODAL_NONE;
        ui_bt_modal_hide();
    }
}

static void ui_bt_modal_show(void)
{
    if (s_bt_modal) {
        lv_obj_del(s_bt_modal);
        s_bt_modal = NULL;
    }

    s_bt_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_bt_modal, 166, 270);
    lv_obj_align(s_bt_modal, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_bt_modal, lv_color_hex(0x141820), 0);
    lv_obj_set_style_border_color(s_bt_modal, COL_CYAN, 0);
    lv_obj_set_style_border_width(s_bt_modal, 2, 0);
    lv_obj_set_style_radius(s_bt_modal, 8, 0);
    lv_obj_clear_flag(s_bt_modal, LV_OBJ_FLAG_SCROLLABLE);

    s_bt_lbl_title = lv_label_create(s_bt_modal);
    lv_obj_set_style_text_font(s_bt_lbl_title, &font_montserrat_cyr_14, 0);
    lv_obj_set_style_text_color(s_bt_lbl_title, COL_CYAN, 0);
    lv_label_set_text(s_bt_lbl_title, "BT З'ЄДНАННЯ");
    lv_obj_align(s_bt_lbl_title, LV_ALIGN_TOP_MID, 0, 4);

    s_bt_lbl_device = lv_label_create(s_bt_modal);
    lv_obj_set_style_text_font(s_bt_lbl_device, &font_montserrat_cyr_12, 0);
    lv_obj_set_style_text_color(s_bt_lbl_device, COL_WHITE, 0);
    char dev_buf[64];
    snprintf(dev_buf, sizeof(dev_buf), "%s", s_bt_dev_name);
    lv_label_set_text(s_bt_lbl_device, dev_buf);
    lv_obj_align(s_bt_lbl_device, LV_ALIGN_TOP_MID, 0, 24);

    // Box for PIN
    lv_obj_t *pin_box = lv_obj_create(s_bt_modal);
    lv_obj_set_size(pin_box, 150, 44);
    lv_obj_align(pin_box, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_set_style_bg_color(pin_box, lv_color_hex(0x0A0D12), 0);
    lv_obj_set_style_border_color(pin_box, lv_color_hex(0x3A475A), 0);
    lv_obj_set_style_border_width(pin_box, 1, 0);
    lv_obj_set_style_radius(pin_box, 6, 0);
    lv_obj_clear_flag(pin_box, LV_OBJ_FLAG_SCROLLABLE);

    s_bt_lbl_pin = lv_label_create(pin_box);
    lv_obj_set_style_text_font(s_bt_lbl_pin, &font_montserrat_cyr_20, 0);
    lv_obj_set_style_text_color(s_bt_lbl_pin, lv_color_hex(0x00FF66), 0);
    char pin_buf[64];
    snprintf(pin_buf, sizeof(pin_buf), "%03u %03u", (unsigned)(s_bt_pair_pin / 1000), (unsigned)(s_bt_pair_pin % 1000));
    lv_label_set_text(s_bt_lbl_pin, pin_buf);
    lv_obj_align(s_bt_lbl_pin, LV_ALIGN_CENTER, 0, 0);

    s_bt_lbl_timer = lv_label_create(s_bt_modal);
    lv_obj_set_style_text_font(s_bt_lbl_timer, &font_montserrat_cyr_10, 0);
    lv_obj_set_style_text_color(s_bt_lbl_timer, COL_GRAY, 0);
    lv_label_set_text(s_bt_lbl_timer, "Код у додатку (60s)");
    lv_obj_align(s_bt_lbl_timer, LV_ALIGN_TOP_MID, 0, 96);

    // Button: Ignore 5 min
    s_bt_btn_ignore = lv_obj_create(s_bt_modal);
    lv_obj_set_size(s_bt_btn_ignore, 150, 36);
    lv_obj_align(s_bt_btn_ignore, LV_ALIGN_TOP_MID, 0, 122);
    lv_obj_set_style_radius(s_bt_btn_ignore, 6, 0);
    lv_obj_set_style_border_width(s_bt_btn_ignore, 0, 0);
    lv_obj_clear_flag(s_bt_btn_ignore, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lbl_ign = lv_label_create(s_bt_btn_ignore);
    lv_obj_set_style_text_font(lbl_ign, &font_montserrat_cyr_12, 0);
    lv_label_set_text(lbl_ign, "Ігнорувати 5хв");
    lv_obj_align(lbl_ign, LV_ALIGN_CENTER, 0, 0);

    // Button: Disable BT
    s_bt_btn_disable = lv_obj_create(s_bt_modal);
    lv_obj_set_size(s_bt_btn_disable, 150, 36);
    lv_obj_align(s_bt_btn_disable, LV_ALIGN_TOP_MID, 0, 166);
    lv_obj_set_style_radius(s_bt_btn_disable, 6, 0);
    lv_obj_set_style_border_width(s_bt_btn_disable, 0, 0);
    lv_obj_clear_flag(s_bt_btn_disable, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lbl_dis = lv_label_create(s_bt_btn_disable);
    lv_obj_set_style_text_font(lbl_dis, &font_montserrat_cyr_12, 0);
    lv_label_set_text(lbl_dis, "Вимкнути BT");
    lv_obj_align(lbl_dis, LV_ALIGN_CENTER, 0, 0);

    // Nav hint
    lv_obj_t *lbl_nav = lv_label_create(s_bt_modal);
    lv_obj_set_style_text_font(lbl_nav, &font_montserrat_cyr_10, 0);
    lv_obj_set_style_text_color(lbl_nav, COL_GRAY, 0);
    lv_label_set_text(lbl_nav, "+/-: вибір, MODE: ок");
    lv_obj_align(lbl_nav, LV_ALIGN_TOP_MID, 0, 210);

    bt_modal_update_buttons();
}

static void ui_bt_modal_hide(void)
{
    if (s_bt_modal) {
        lv_obj_del(s_bt_modal);
        s_bt_modal = NULL;
        s_bt_lbl_title = NULL;
        s_bt_lbl_device = NULL;
        s_bt_lbl_pin = NULL;
        s_bt_lbl_timer = NULL;
        s_bt_btn_ignore = NULL;
        s_bt_btn_disable = NULL;
    }
}

// Повністю потокобезпечний тік модального вікна (викликається з ui_tick_cb у контексті lvgl_task)
static bool ui_bt_modal_tick(const DisplayRxData &rx)
{
    int64_t now_us = esp_timer_get_time();

    // 1. Новий або активний запит на сполучення з низу (EBT_ID_BT_PAIR_REQ)
    if (rx.bt_status == 1 && rx.bt_pair_pin > 0) {
        if (s_bt_modal_state == BT_MODAL_NONE || s_bt_pair_pin != rx.bt_pair_pin) {
            s_bt_pair_pin = rx.bt_pair_pin;
            s_bt_pair_timeout_s = (rx.bt_pair_timeout_s > 0) ? rx.bt_pair_timeout_s : 60;
            s_bt_pair_start_us = now_us;
            s_bt_btn_selected = 0;
            if (rx.bt_dev_name[0]) {
                strlcpy(s_bt_dev_name, rx.bt_dev_name, sizeof(s_bt_dev_name));
            }
            s_bt_modal_state = BT_MODAL_ACTIVE;
            ui_bt_modal_show();
        } else if (s_bt_modal_state == BT_MODAL_ACTIVE && rx.bt_dev_name[0] && strcmp(s_bt_dev_name, rx.bt_dev_name) != 0) {
            strlcpy(s_bt_dev_name, rx.bt_dev_name, sizeof(s_bt_dev_name));
            if (s_bt_lbl_device) lv_label_set_text(s_bt_lbl_device, s_bt_dev_name);
        }
    }

    // 2. Статус успішного завершення сполучення (тільки коли Lower явно підтвердив state == 2)
    if (rx.bt_status == 2 && s_bt_modal_state == BT_MODAL_ACTIVE) {
        s_bt_modal_state = BT_MODAL_SUCCESS;
        s_bt_success_start_us = now_us;
        if (s_bt_lbl_pin) {
            lv_label_set_text(s_bt_lbl_pin, "УСПІШНО!");
            lv_obj_set_style_text_color(s_bt_lbl_pin, lv_color_hex(0x00FF66), 0);
        }
        if (s_bt_lbl_timer) {
            lv_label_set_text(s_bt_lbl_timer, "Пристрій підключено");
            lv_obj_set_style_text_color(s_bt_lbl_timer, COL_WHITE, 0);
        }
        if (s_bt_btn_ignore) lv_obj_add_flag(s_bt_btn_ignore, LV_OBJ_FLAG_HIDDEN);
        if (s_bt_btn_disable) lv_obj_add_flag(s_bt_btn_disable, LV_OBJ_FLAG_HIDDEN);
    }
    // 3. Статус відхилення або вимкнення BT (0, 3, 4)
    else if ((rx.bt_status == 0 || rx.bt_status == 3 || rx.bt_status == 4) && s_bt_modal_state == BT_MODAL_ACTIVE) {
        s_bt_modal_state = BT_MODAL_NONE;
        s_bt_pair_pin = 0;
        ui_bt_modal_hide();
        return false;
    }

    // 4. Зворотний відлік для активного вікна PIN (оновлюємо раз на секунду, а не 30 Гц!)
    static int s_last_rem_shown = -1;
    if (s_bt_modal_state == BT_MODAL_ACTIVE) {
        int elapsed_s = (int)((now_us - s_bt_pair_start_us) / 1000000LL);
        int rem = s_bt_pair_timeout_s - elapsed_s;
        if (rem > 0) {
            if (s_bt_lbl_timer && rem != s_last_rem_shown) {
                s_last_rem_shown = rem;
                char tbuf[64];
                snprintf(tbuf, sizeof(tbuf), "Код у додатку (%ds)", rem);
                lv_label_set_text(s_bt_lbl_timer, tbuf);
            }
        } else {
            s_last_rem_shown = -1;
            s_bt_modal_state = BT_MODAL_NONE;
            s_bt_pair_pin = 0;
            ui_bt_modal_hide();
        }
    } else {
        s_last_rem_shown = -1;
        // 5. Автозакриття після успішного підтвердження через 1.2 с
        if (s_bt_modal_state == BT_MODAL_SUCCESS) {
            if (now_us - s_bt_success_start_us >= 1200000LL) {
                s_bt_modal_state = BT_MODAL_NONE;
                s_bt_pair_pin = 0;
                ui_bt_modal_hide();
            }
        }
    }
    return (s_bt_modal_state != BT_MODAL_NONE);
}

bool ui_handle_button_local(uint8_t id, uint8_t event)
{
    if (can_ota_is_active()) {
        screensaver_wake();                 // кнопка під час OTA будить підсвітку, але не перемикає екран
        return true;
    }
    if (!scr_dash || !scr_stats || !scr_settings) return false;   // UI ще не готовий

    // якщо відкрите модальне вікно BT — кнопки керма керують ним
    if (s_bt_modal_state == BT_MODAL_ACTIVE && s_bt_modal != NULL) {
        if (lvgl_port_lock(100)) {
            bt_modal_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // якщо відкрите модальне вікно підтвердження Reset Trip (+ так, - / MODE ні)
    if (s_trip_modal != NULL) {
        if (lvgl_port_lock(100)) {
            trip_modal_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // у меню калібрування газу та гальма (s_screen == 5)
    if (s_screen == 5) {
        if (lvgl_port_lock(100)) {
            calib_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // у тесті дисплея (s_screen == 6)
    if (s_screen == 6) {
        if (lvgl_port_lock(100)) {
            selftest_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // у калібруванні PAS / моніторингу імпульсів (s_screen == 7)
    if (s_screen == 7) {
        if (lvgl_port_lock(100)) {
            pas_calib_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // у девелопер меню (s_screen == 4)
    if (s_screen == 4) {
        if (lvgl_port_lock(100)) {
            dev_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // у таймері Blackbox (s_screen == 8)
    if (s_screen == 8) {
        if (lvgl_port_lock(100)) {
            blackbox_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // у версії (s_screen == 3) — 8 натискань PLUS активує Developer Options, MODE/MINUS — вихід назад
    if (s_screen == 3) {
        if (event == EBT_BTN_LONG && id == EBT_BTN_MODE) {
            if (lvgl_port_lock(100)) {
                s_dev_taps = 0;
                if (lbl_dev_toast) lv_label_set_text(lbl_dev_toast, "");
                ui_show_screen(2);
                lvgl_port_unlock();
            }
            return true;
        }
        if (event == EBT_BTN_SHORT) {
            if (id == EBT_BTN_PLUS) {
                s_dev_taps++;
                if (lvgl_port_lock(100)) {
                    if (s_dev_taps >= 8) {
                        s_dev_unlocked = true;
                        s_dev_taps = 0;
                        if (lbl_dev_toast) lv_label_set_text(lbl_dev_toast, "Developer Mode Unlocked!");
                        ui_show_screen(4);
                    } else if (s_dev_taps >= 3) {
                        char toast[32];
                        snprintf(toast, sizeof(toast), "%d steps to Dev Options", 8 - s_dev_taps);
                        if (lbl_dev_toast) lv_label_set_text(lbl_dev_toast, toast);
                    }
                    lvgl_port_unlock();
                }
            } else if (id == EBT_BTN_MODE || id == EBT_BTN_MINUS) {
                s_dev_taps = 0;
                if (lvgl_port_lock(100)) {
                    if (lbl_dev_toast) lv_label_set_text(lbl_dev_toast, "");
                    ui_show_screen(2);
                    lvgl_port_unlock();
                }
            }
        }
        return true;
    }

    // у меню налаштувань (s_screen == 2)
    if (s_screen == 2) {
        if (lvgl_port_lock(100)) {
            settings_nav(id, event);
            lvgl_port_unlock();
        }
        return true;
    }

    // POWEROFF — найвищий пріоритет ТІЛЬКИ на головних екранах (Dashboard s_screen==0 або Stats s_screen==1)!
    if (id == EBT_BTN_MODE && event == EBT_BTN_LONG) {
        ui_start_poweroff();
        return true;
    }

    const bool lng = (event == EBT_BTN_LONG);

    switch (id) {
        case EBT_BTN_MODE:
            // MODE-long уже оброблено вище (poweroff). Тут лише коротке — цикл екранів.
            if (lvgl_port_lock(100)) {
                ui_show_screen((s_screen + 1) % 3);
                lvgl_port_unlock();
            }
            return true;

        case EBT_BTN_PLUS:
            if (s_screen == 1 && !lng) {
                if (lvgl_port_lock(100)) {
                    s_stats_page = (s_stats_page + 1) % 2;
                    stats_apply_page();
                    lvgl_port_unlock();
                }
                return true;
            }
            send_cmd(lng ? EBT_CMD_LIGHT_TOGGLE : EBT_CMD_MODE_NEXT, 0);
            return true;

        case EBT_BTN_MINUS:
            if (s_screen == 1 && !lng) {
                if (lvgl_port_lock(100)) {
                    s_stats_page = (s_stats_page + 1) % 2;
                    stats_apply_page();
                    lvgl_port_unlock();
                }
                return true;
            }
            if (s_screen == 1 && s_stats_page == 1 && lng) {
                if (lvgl_port_lock(100)) {
                    trip_modal_show();
                    lvgl_port_unlock();
                }
                return true;
            }
            send_cmd(lng ? EBT_CMD_FW_TOGGLE : EBT_CMD_MODE_PREV, 0);
            return true;

        case EBT_BTN_AUX:
            // TODO: портал/резерв. Поки просто глушимо, щоб не летіли сирі події.
            return true;

        default:
            return true;
    }
}

void ui_init(lv_disp_t *disp)
{
    disp_settings_load();   // NVS -> g_set (до побудови меню, щоб показати збережене)
    (void)disp;
    scr_dash  = lv_obj_create(NULL);
    build_dashboard(scr_dash);
    scr_stats = lv_obj_create(NULL);
    build_stats(scr_stats);
    scr_settings = lv_obj_create(NULL);
    build_settings(scr_settings);
    scr_version = lv_obj_create(NULL);
    build_version(scr_version);
    scr_dev = lv_obj_create(NULL);
    build_dev_menu(scr_dev);
    scr_calib = lv_obj_create(NULL);
    build_calib(scr_calib);
    scr_selftest = lv_obj_create(NULL);
    build_selftest(scr_selftest);
    scr_pas_calib = lv_obj_create(NULL);
    build_pas_calib(scr_pas_calib);
    scr_blackbox = lv_obj_create(NULL);
    build_blackbox(scr_blackbox);

    s_screen = 0;
    lv_scr_load(scr_dash);

    screenshot_init(disp);

    lv_timer_create(ui_tick_cb, 33, NULL);   // оновлення UI — 30 Гц
}

void ui_set_screen(int idx)
{
    if (lvgl_port_lock(100)) {
        ui_show_screen(idx);
        lvgl_port_unlock();
    }
}

void ui_sim_button(uint8_t id, uint8_t event)
{
    ui_handle_button_local(id, event);
}

void ui_set_cruise_state(bool active, bool holding, int target_kmh)
{
    s_cruise_active = active;
    s_cruise_holding = holding;
    s_cruise_target = target_kmh;
}

void ui_show_ota_screen(int pct, const char *status)
{
    if (!lvgl_port_lock(100)) return;
    trip_modal_hide();
    if (s_bt_modal) {
        s_bt_modal_state = BT_MODAL_NONE;
        s_bt_pair_pin = 0;
        ui_bt_modal_hide();
    }
    if (!scr_ota) {
        scr_ota = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(scr_ota, COL_BG, 0);

        lv_obj_t *t = lv_label_create(scr_ota);
        lv_label_set_text(t, "OTA UPDATING\n(DISPLAY)");
        lv_obj_set_width(t, 164);
        lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(t, COL_CYAN, 0);
        lv_obj_set_style_text_font(t, &font_montserrat_cyr_20, 0);
        lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 28);

        bar_ota = lv_bar_create(scr_ota);
        lv_obj_set_size(bar_ota, 140, 16);
        lv_obj_align(bar_ota, LV_ALIGN_CENTER, 0, 0);
        lv_bar_set_range(bar_ota, 0, 100);
        lv_obj_set_style_bg_color(bar_ota, lv_color_hex(0x222222), 0);
        lv_obj_set_style_bg_color(bar_ota, COL_CYAN, LV_PART_INDICATOR);

        lbl_ota_pct = lv_label_create(scr_ota);
        lv_label_set_text(lbl_ota_pct, "0%");
        lv_obj_set_style_text_color(lbl_ota_pct, COL_WHITE, 0);
        lv_obj_set_style_text_font(lbl_ota_pct, &font_montserrat_cyr_20, 0);
        lv_obj_align(lbl_ota_pct, LV_ALIGN_CENTER, 0, 26);

        lbl_ota_status = lv_label_create(scr_ota);
        lv_label_set_text(lbl_ota_status, "Waiting...");
        lv_obj_set_width(lbl_ota_status, 164);
        lv_label_set_long_mode(lbl_ota_status, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_ota_status, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(lbl_ota_status, COL_GRAY, 0);
        lv_obj_set_style_text_font(lbl_ota_status, &font_montserrat_cyr_16, 0);
        lv_obj_align(lbl_ota_status, LV_ALIGN_BOTTOM_MID, 0, -36);
    }

    if (lv_scr_act() != scr_ota) {
        lv_disp_load_scr(scr_ota);
    }

    if (bar_ota) lv_bar_set_value(bar_ota, pct, LV_ANIM_OFF);
    if (lbl_ota_pct) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", pct);
        lv_label_set_text(lbl_ota_pct, buf);
    }
    if (lbl_ota_status && status) {
        lv_label_set_text(lbl_ota_status, status);
    }
    lvgl_port_unlock();
}

void ui_hide_ota_screen(void)
{
    if (!lvgl_port_lock(500)) return;
    s_screen = 0;
    if (scr_dash) {
        lv_disp_load_scr(scr_dash);
        lv_obj_invalidate(scr_dash);
    }
    lvgl_port_unlock();
}

void ui_show_version_screen(void)
{
    if (!lvgl_port_lock(500)) return;
    ui_show_screen(3);
    lvgl_port_unlock();
}

void ui_show_lower_reboot_screen(void)
{
    if (!lvgl_port_lock(500)) return;
    if (s_bt_modal) {
        s_bt_modal_state = BT_MODAL_NONE;
        s_bt_pair_pin = 0;
        ui_bt_modal_hide();
    }
    static lv_obj_t *scr_lower_reboot = NULL;
    static lv_obj_t *lbl_title = NULL;
    static lv_obj_t *lbl_sub = NULL;
    if (!scr_lower_reboot) {
        scr_lower_reboot = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(scr_lower_reboot, COL_BG, 0);

        lbl_title = lv_label_create(scr_lower_reboot);
        lv_obj_set_width(lbl_title, 164);
        lv_label_set_long_mode(lbl_title, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(lbl_title, COL_GREEN, 0);
        lv_obj_set_style_text_font(lbl_title, &font_montserrat_cyr_20, 0);
        lv_obj_align(lbl_title, LV_ALIGN_CENTER, 0, -34);

        lbl_sub = lv_label_create(scr_lower_reboot);
        lv_obj_set_width(lbl_sub, 164);
        lv_label_set_long_mode(lbl_sub, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_sub, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(lbl_sub, COL_YELLOW, 0);
        lv_obj_set_style_text_font(lbl_sub, &font_montserrat_cyr_16, 0);
        lv_obj_align(lbl_sub, LV_ALIGN_CENTER, 0, 26);
    }
    if (lbl_title) {
        lv_label_set_text(lbl_title, (g_set.lang == 1) ? "LOWER\nОНОВЛЕНО!" : "LOWER\nUPDATED!");
    }
    if (lbl_sub) {
        lv_label_set_text(lbl_sub, (g_set.lang == 1) ? "Утримання\nживлення..." : "Holding power...");
    }
    lv_disp_load_scr(scr_lower_reboot);
    lvgl_port_unlock();
}

void ui_show_lower_flash_screen(void)
{
    if (!lvgl_port_lock(500)) return;
    trip_modal_hide();
    if (s_bt_modal) {
        s_bt_modal_state = BT_MODAL_NONE;
        s_bt_pair_pin = 0;
        ui_bt_modal_hide();
    }
    static lv_obj_t *scr_lower_flash = NULL;
    static lv_obj_t *lbl_title = NULL;
    static lv_obj_t *lbl_sub = NULL;
    if (!scr_lower_flash) {
        scr_lower_flash = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(scr_lower_flash, COL_BG, 0);

        lbl_title = lv_label_create(scr_lower_flash);
        lv_obj_set_width(lbl_title, 164);
        lv_label_set_long_mode(lbl_title, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(lbl_title, COL_CYAN, 0);
        lv_obj_set_style_text_font(lbl_title, &font_montserrat_cyr_20, 0);
        lv_obj_align(lbl_title, LV_ALIGN_CENTER, 0, -34);

        lbl_sub = lv_label_create(scr_lower_flash);
        lv_obj_set_width(lbl_sub, 164);
        lv_label_set_long_mode(lbl_sub, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_sub, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(lbl_sub, COL_GREEN, 0);
        lv_obj_set_style_text_font(lbl_sub, &font_montserrat_cyr_16, 0);
        lv_obj_align(lbl_sub, LV_ALIGN_CENTER, 0, 26);
    }
    if (lbl_title) {
        lv_label_set_text(lbl_title, (g_set.lang == 1) ? "ПРОШИВКА\nLOWER" : "FLASH\nLOWER");
    }
    if (lbl_sub) {
        lv_label_set_text(lbl_sub, (g_set.lang == 1) ? "IGN_LATCH\nУТРИМУЄТЬСЯ" : "IGN_LATCH\nHELD HIGH");
    }
    lv_disp_load_scr(scr_lower_flash);
    lvgl_port_unlock();
}


