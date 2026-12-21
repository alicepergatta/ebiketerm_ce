#include "can_link.h"
#include "config.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/twai.h"
#include "ebike_data.h"
#include "portal.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ebt_vesc_can.h"
#include "esp_timer.h"
#include "ebt_enums.h"
#include "vesc_id.h"     // зчитування особи VESC (FW+UUID)
#include "sd_storage.h"  // sd_log_close() на shutdown
#include "ota_mgr.h"     // OTA дисплея по CAN
#include "disp_snap.h"   // Скріншот дисплея по CAN + дистанційне керування
#include "build_info.h"
#include "ws2812.h"
#include "ble_server.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/rtc_io.h"
#include "esp_task_wdt.h"
#include <math.h>

static const char *TAG = "CAN";
static portMUX_TYPE s_drive_mux = portMUX_INITIALIZER_UNLOCKED;
static adc_oneshot_unit_handle_t s_lower_adc = NULL;
//газ
static volatile uint16_t s_thr_permille = 0;
static volatile uint16_t s_thr_raw_12b  = 0;
static volatile int64_t  s_thr_last_us  = 0;
//гальма
static volatile uint16_t s_brk_permille = 0;
static volatile uint16_t s_brk_raw_12b  = 0;
static volatile int64_t  s_brk_last_us  = 0;
// heartbeat екрана
static volatile int64_t  s_screen_last_us    = 0;
static volatile uint32_t s_disp_uptime_s     = 0;
static volatile uint8_t  s_disp_reset_reason = 0;
static volatile uint8_t  s_disp_brightness   = 0;
// живість VESC (для прапорця vesc_ok у 0x104)
static volatile int64_t s_vesc_last_us = 0;
// джерело газу/гальма (керується з меню дисплея через 0x203): 0=display,1=main,2=off
static volatile int s_thr_src = 0;
static bool s_auto_thr_fallback = false;
static bool s_horn_on = false;
static uint16_t s_hw_ver = 0; // 0 = ще не зчитано з NVS; 11 = HW 1.1 (стенд), 18 = HW 1.8 (нова плата, дефолт)

uint16_t lower_hw_get_ver(void) {
    if (s_hw_ver == 0) {
        s_hw_ver = 18; // дефолт для нових плат на велосипеді (v1.8)
        nvs_handle_t h;
        if (nvs_open("ebt_hw", NVS_READONLY, &h) == ESP_OK) {
            uint16_t v = 18;
            if (nvs_get_u16(h, "ver", &v) == ESP_OK && v >= 10 && v <= 99) {
                s_hw_ver = v;
            }
            nvs_close(h);
        }
    }
    return s_hw_ver;
}

void lower_hw_set_ver(uint16_t ver) {
    s_hw_ver = ver;
    nvs_handle_t h;
    if (nvs_open("ebt_hw", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, "ver", ver);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGW(TAG, "Hardware version saved to NVS: %u.%u (reboot to apply pin changes)", ver / 10, ver % 10);
}

int lower_can_tx_pin(void) {
    return (lower_hw_get_ver() == 11) ? (int)LOWER_CAN_TX_HW11 : (int)LOWER_CAN_TX;
}

int lower_can_rx_pin(void) {
    return (lower_hw_get_ver() == 11) ? (int)LOWER_CAN_RX_HW11 : (int)LOWER_CAN_RX;
}

void horn_set(bool on) {
    static bool inited = false;
    if (!inited && PIN_HORN >= 0) {
        gpio_config_t io = {};
        io.pin_bit_mask = (1ULL << PIN_HORN);
        io.mode = GPIO_MODE_OUTPUT;
        io.pull_up_en = GPIO_PULLUP_DISABLE;
        io.pull_down_en = GPIO_PULLDOWN_ENABLE;
        gpio_config(&io);
        gpio_set_level((gpio_num_t)PIN_HORN, 0);
        inited = true;
    }
    s_horn_on = on;
    if (PIN_HORN >= 0) {
        gpio_set_level((gpio_num_t)PIN_HORN, on ? 1 : 0);
    }
}
bool horn_is_on(void) { return s_horn_on; }

int can_get_thr_src(void) { return s_thr_src; }
void can_set_thr_src(int src) {
    if (src < 0 || src > 2) src = 0;
    if (s_thr_src == src) return; // не смикаємо NVS без реальної зміни
    s_thr_src = src;
    nvs_handle_t h;
    if (nvs_open("ebt_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "thr_src", (uint8_t)src);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool can_get_auto_thr_fallback(void) { return s_auto_thr_fallback; }
void can_set_auto_thr_fallback(bool en) {
    if (s_auto_thr_fallback == en) return;
    s_auto_thr_fallback = en;
    nvs_handle_t h;
    if (nvs_open("ebt_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "thr_fall", en ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void vesc_set_current_rel(float rel);

void lower_shutdown(void) {
    EbikeLive live = EbikeData::instance().getLiveData();
    if (live.speed_kmh > 1.0f && fabsf(live.erpm) > 50.0f) {
        ESP_LOGW("SHUTDOWN", "REFUSED lower_shutdown while moving (spd=%.1f km/h, erpm=%.0f)", live.speed_kmh, live.erpm);
        return;
    }
    ESP_LOGW("SHUTDOWN", "lower_shutdown -> pausing drive, broadcasting poweroff to display and powering down");
    can_drive_pause(true);
    if (vesc_online()) {
        vesc_set_current_rel(0.0f);
    }
    uint8_t buf[8];
    ebt_user_cmd_msg_t uc = { EBT_CMD_POWEROFF, 0, 0 };
    ebt_user_cmd_pack(buf, &uc);
    can_send_std(EBT_ID_USER_CMD, buf);

    EbikeData::instance().saveStats();
    sd_log_close();
    vTaskDelay(pdMS_TO_TICKS(1500));
    gpio_set_level(IGN_EN_LWR, 0);
}
// captive portal (0x203, ключ EBT_SET_PORTAL)
static volatile bool s_portal_on = false;
static bool s_head_on = false;   // стан фари (PIN_HEAD_LOW)
static bool s_autolight_enabled = false; // авто-світло (0x203 EBT_SET_AUTOLIGHT)
static bool s_headlight_by_auto = false; // чи фару увімкнув авто-алгоритм
static int64_t s_low_lux_start_ms = 0;
static int64_t s_high_lux_start_ms = 0;
static bool s_bt_on   = false;   // стан BT-модуля VESC (PIN_BT_EN), 0x203 EBT_SET_VESC_BT
static bool s_stop_on = false;   // стан стоп-сигналу (PIN_STOP), керує drive_ctrl_task
// Тест стопу з меню (0x203 EBT_SET_BRAKE_SIG): гальмівна ручка ще не підключена,
// тож brk_pm завжди 0 і ліхтар інакше не запалити. OR з гальмом — реальне
// гальмо працює й при вимкненому тумблері.
static volatile bool s_brake_sig_force = false;
void can_set_brake_sig_force(bool on) { s_brake_sig_force = on; }
bool can_get_brake_sig_force(void)    { return s_brake_sig_force; }
// Намір поворотників з меню (0x203 EBT_SET_TURN): 0=off, 1=L, 2=R, 3=аварійка.
// Блимає turn_blink_task на CORE 0 — дисплей шле лише намір, тож поворотники
// переживають і його ребут, і обрив лінка (останній намір лишається чинним).
static volatile int s_turn = 0;
static TaskHandle_t  s_portal_task = NULL;   // будиться при зміні s_portal_on
// Після гасіння з веб-форми ігноруємо "portal=1" з дисплея ~2 с: меню шле свій стан
// періодично (0.5 Гц), і застарілий кадр інакше миттєво підняв би портал назад.
// За цей час біт EBT_LINK_PORTAL_ON=0 долетить наверх і меню синхронізує тумблер.
static volatile int64_t s_portal_lock_until_us = 0;
static volatile bool    s_drive_paused = false;
static volatile bool    s_calib_inhibit = false;

void can_drive_pause(bool pause)
{
    s_drive_paused = pause;
}

// Версія прошивки дисплея
static bool     s_display_ver_valid = false;
static uint16_t s_display_build_num = 0;
static char     s_display_build_str[32] = "unknown";

bool display_version_received(void) { return s_display_ver_valid; }
const char* display_version_str(void) { return s_display_build_str; }
uint16_t display_build_num(void) { return s_display_build_num; }

void can_send_lower_version(void) {
    ebt_board_ver_t v;
    v.build_num = EBT_BUILD_NUMBER;
#ifdef EBT_BUILD_YEAR
    v.year      = EBT_BUILD_YEAR;
    v.month     = EBT_BUILD_MONTH;
    v.day       = EBT_BUILD_DAY;
    v.hour      = EBT_BUILD_HOUR;
    v.min       = EBT_BUILD_MIN;
#else
    v.year      = 2026;
    v.month     = 10;
    v.day       = 15;
    v.hour      = 0;
    v.min       = 0;
#endif
    uint8_t buf[8];
    ebt_board_ver_pack(buf, &v);
    can_send_std(EBT_ID_LOWER_VER, buf);
}

// холдинг останніх значень — STATUS-кадри приходять окремо й у різний час
static struct {
    float erpm, i_motor, duty, wh, t_fet, t_mot, i_in, v_in, adc1, adc2, ppm;
    int32_t tacho;
} vs = {};


// ─────────────────────────────────────────────────────────────────────────────
// handle_btn_event — маппінг подій кнопок на дії (перенесено зі старого проєкту).
// Низ володіє режимами/поїздкою, тож рішення тут.
// ─────────────────────────────────────────────────────────────────────────────
// Фара. Власник GPIO — тут; веб-портал теж має свою кнопку, тож обидва
// шляхи мають ходити через ці функції, інакше стани розійдуться.
static bool s_head_high_on = false;

void headlight_set(bool on)
{
    static bool inited = false;
    if (!inited) {
        gpio_config_t io = {};
        io.pin_bit_mask = (1ULL << PIN_HEADLOW) | (1ULL << PIN_HEADHIGH);
        io.mode = GPIO_MODE_OUTPUT;
        gpio_config(&io);
        gpio_set_level((gpio_num_t)PIN_HEADLOW, 0);
        gpio_set_level((gpio_num_t)PIN_HEADHIGH, 0);
        inited = true;
    }
    bool changed = (s_head_on != on);
    s_head_on = on;
    gpio_set_level((gpio_num_t)PIN_HEADLOW, on ? 1 : 0);
    if (changed) {
        printf("\r\n\033[1;36m[LIGHT]\033[0m Headlight: %s%s\r\n",
               on ? "\033[1;32mON (low beam)\033[0m" : "\033[1;33mOFF\033[0m",
               s_headlight_by_auto ? " \033[1;35m(Auto: VEML7700)\033[0m" : "");
        fflush(stdout);
    }
}
bool headlight_is_on(void) { return s_head_on; }

void headlight_high_set(bool on)
{
    headlight_set(s_head_on); // ensure pins inited
    bool changed = (s_head_high_on != on);
    s_head_high_on = on;
    gpio_set_level((gpio_num_t)PIN_HEADHIGH, on ? 1 : 0);
    if (changed) {
        printf("\r\n\033[1;36m[LIGHT]\033[0m High beam: %s\r\n", on ? "\033[1;32mON\033[0m" : "\033[1;33mOFF\033[0m");
        fflush(stdout);
    }
}
bool headlight_high_is_on(void) { return s_head_high_on; }

void turn_set(int mode)
{
    if (mode < 0 || mode > 3) mode = 0;
    s_turn = mode;
}

int turn_active(void) { return s_turn; }

// ─────────────────────────────────────────────────────────────────────────────
// turn_blink_task — блималка поворотників, ~1.5 Гц (330 мс on / 330 мс off).
// CORE 0: це не реалтайм, і драйв/CAN на core 1 чіпати не можна.
// Дисплей шле лише намір (s_turn), фазу веде ця задача — тому поворотники
// продовжують блимати, навіть якщо дисплей помер із увімкненою аварійкою.
// ⚠ ПОЛЯРНІСТЬ НЕ ЗВІРЕНА НА ЗАЛІЗІ: поки on -> 1 (active-high), як у фари/стопу.
// ─────────────────────────────────────────────────────────────────────────────
static void turn_blink_task(void *arg)
{
    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << PIN_TURN_L) | (1ULL << PIN_TURN_R);
    io.mode = GPIO_MODE_OUTPUT;
    gpio_config(&io);
    gpio_set_level((gpio_num_t)PIN_TURN_L, 0);
    gpio_set_level((gpio_num_t)PIN_TURN_R, 0);

    const int TICK_MS = 50;   // 20 Гц для плавних анімацій WS2812
    int phase_accum_ms = 0;
    bool phase = false;
    while (true) {
        const int t = s_turn;
        phase_accum_ms += TICK_MS;
        if (phase_accum_ms >= 330) {
            phase_accum_ms = 0;
            phase = (t == 0) ? false : !phase;
            gpio_set_level((gpio_num_t)PIN_TURN_L, (phase && (t == 1 || t == 3)) ? 1 : 0);
            gpio_set_level((gpio_num_t)PIN_TURN_R, (phase && (t == 2 || t == 3)) ? 1 : 0);
        }

        // Анімація задньої матриці / стоп-сигналу WS2812
        ws2812_matrix_tick(s_stop_on, t);

        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}

// Стоп-сигнал (PIN_STOP). Той самий патерн, що у фари: власник GPIO — тут,
// ініт лінивий. Пише лише drive_ctrl_task (за гальмом), читає dash_tx (EBT_IND_BRAKE).
// ⚠ ПОЛЯРНІСТЬ НЕ ЗВІРЕНА НА ЗАЛІЗІ: поки on -> 1 (active-high), як у фари.
// Якщо ліхтар виявиться active-low — інвертувати рівень тут, у єдиному місці.
void stoplight_set(bool on)
{
    static bool inited = false;
    if (!inited) {
        gpio_config_t io = {};
        io.pin_bit_mask = (1ULL << PIN_STOP);
        io.mode = GPIO_MODE_OUTPUT;
        gpio_config(&io);
        inited = true;
    }
    s_stop_on = on;
    gpio_set_level((gpio_num_t)PIN_STOP, on ? 1 : 0);
}
bool stoplight_is_on(void) { return s_stop_on; }

// BT-модуль VESC (PIN_BT_EN). Полярність: високий рівень = модуль УВІМКНЕНО.
// Той самий патерн, що у фари: власник GPIO — тут, ініт лінивий (перший виклик).
// До першого 0x203 пін лишається неініціалізованим — дисплей шле ключ періодично
// (~0.5 Гц), тож стан підтягнеться сам після будь-якого ребуту низу.
static void vesc_bt_set(bool on)
{
    static bool inited = false;
    if (!inited) {
        gpio_config_t io = {};
        io.pin_bit_mask = (1ULL << PIN_BT_EN);
        io.mode = GPIO_MODE_OUTPUT;
        gpio_config(&io);
        inited = true;
    }
    s_bt_on = on;
    gpio_set_level((gpio_num_t)PIN_BT_EN, on ? 1 : 0);
}

bool can_get_vesc_bt(void) { return s_bt_on; }
void can_set_vesc_bt(bool en) {
    vesc_bt_set(en);
}

bool can_get_autolight(void) { return s_autolight_enabled; }
void can_set_autolight(bool en) {
    s_autolight_enabled = en;
    if (!en) {
        s_low_lux_start_ms = 0;
        s_high_lux_start_ms = 0;
    }
}

static RideMode s_mode_before_calib = MODE_1;
bool can_get_calib_inhibit(void) { return s_calib_inhibit; }
void can_set_calib_inhibit(bool en) {
    s_calib_inhibit = en;
    if (en) {
        RideMode cur = (RideMode)EbikeData::instance().getLiveData().current_mode;
        if (cur != MODE_N) s_mode_before_calib = cur;
        EbikeData::instance().setMode(MODE_N);
    } else {
        EbikeData::instance().setMode(s_mode_before_calib);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// handle_user_cmd — СЕМАНТИЧНІ команди з дисплея (0x201). Дисплей вирішує,
// низ виконує. Сирі BTN_EVENT (0x200) лишились лише як legacy-сумісність.
// ─────────────────────────────────────────────────────────────────────────────
static void handle_user_cmd(uint8_t cmd_id, uint8_t arg)
{
    EbikeData &d = EbikeData::instance();
    switch (cmd_id) {
        case EBT_CMD_MODE_NEXT:
            d.nextMode();
            ESP_LOGI(TAG, "CMD nextMode -> %u", d.getMode());
            if (d.getActiveMode().fw_current <= 0.0f && vesc_fw_is_active()) {
                ESP_LOGI(TAG, "Режим без FW -> вимикаємо FW у VESC (0 A)");
                vesc_request_field_weakening(0.0f, d.getActiveMode().fw_duty_start);
            }
            break;
        case EBT_CMD_MODE_PREV:
            d.prevMode();
            ESP_LOGI(TAG, "CMD prevMode -> %u", d.getMode());
            if (d.getActiveMode().fw_current <= 0.0f && vesc_fw_is_active()) {
                ESP_LOGI(TAG, "Режим без FW -> вимикаємо FW у VESC (0 A)");
                vesc_request_field_weakening(0.0f, d.getActiveMode().fw_duty_start);
            }
            break;
        case EBT_CMD_SET_MODE:
            d.setMode((RideMode)arg);
            ESP_LOGI(TAG, "CMD setMode -> %u", arg);
            if (d.getActiveMode().fw_current <= 0.0f && vesc_fw_is_active()) {
                ESP_LOGI(TAG, "Режим без FW -> вимикаємо FW у VESC (0 A)");
                vesc_request_field_weakening(0.0f, d.getActiveMode().fw_duty_start);
            }
            break;
        case EBT_CMD_TRIP_RESET: d.resetTrip(); ESP_LOGI(TAG, "CMD resetTrip"); break;
        case EBT_CMD_LIGHT_TOGGLE:
            s_headlight_by_auto = false;
            headlight_set(!s_head_on);
            //vesc_id_bind(); //debug vesc bind
            ESP_LOGI(TAG, "CMD фара -> %s", s_head_on ? "ON" : "OFF");
            break;
        case EBT_CMD_FW_TOGGLE: {
            RideModeConfig mode = d.getActiveMode();
            if (mode.fw_current <= 0.0f) {
                ESP_LOGW(TAG, "CMD FW_TOGGLE: не підтримується у поточному режимі (fw_current=%.1f)", mode.fw_current);
                break;
            }
            bool is_active = vesc_fw_is_active();
            if (is_active) {
                ESP_LOGI(TAG, "CMD FW_TOGGLE -> запит ВИМКНУТИ (0 А)");
                vesc_request_field_weakening(0.0f, mode.fw_duty_start);
            } else {
                ESP_LOGI(TAG, "CMD FW_TOGGLE -> запит УВІМКНУТИ (%.1f А @ %.2f duty)", mode.fw_current, mode.fw_duty_start);
                vesc_request_field_weakening(mode.fw_current, mode.fw_duty_start);
            }
            break;
        }
        case EBT_CMD_HORN:
            horn_set(arg != 0);
            ESP_LOGI(TAG, "CMD HORN -> %s", s_horn_on ? "ON" : "OFF");
            break;
        case EBT_CMD_POWEROFF: {
            ESP_LOGW(TAG, "CMD POWEROFF -> shutdown");
            lower_shutdown();
            break;
        }
        default:
            ESP_LOGW(TAG, "CMD %u (arg=%u) — невідома", cmd_id, arg);
            break;
    }
}

static void handle_btn_event(uint8_t button_id, uint8_t event)
{
    EbikeData &d = EbikeData::instance();
    bool lng = (event == EBT_BTN_LONG);
    switch (button_id) {
        case EBT_BTN_MODE:
            
            if (lng) { d.resetTrip();  ESP_LOGI(TAG, "BTN MODE long  -> resetTrip"); }
            else     { d.toggleMode(); ESP_LOGI(TAG, "BTN MODE short -> toggleMode"); }
            break;
        case EBT_BTN_PLUS:
            if (lng) { ESP_LOGI(TAG, "BTN PLUS long  -> TODO: фара"); }
            //if (lng) { vesc_id_bind();  ESP_LOGI(TAG, "BTN MODE long  -> vesc_id_bind()"); } //прив1язка до нового контроллера
            else     { d.nextMode();   ESP_LOGI(TAG, "BTN PLUS short -> nextMode"); }
            break;
        case EBT_BTN_MINUS:
            if (lng) { ESP_LOGI(TAG, "BTN MINUS long -> TODO: Field Weakening"); }
            else     { d.prevMode();   ESP_LOGI(TAG, "BTN MINUS short -> prevMode"); }
            break;
        case EBT_BTN_AUX:
            ESP_LOGI(TAG, "BTN AUX %s -> TODO", lng ? "long" : "short");
            break;
        default: break;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// rx_task — єдиний приймач CAN на нижній платі.
//
// На шині два типи кадрів, які РОЗРІЗНЯЮТЬСЯ за форматом ID:
//   • extended (29-bit, msg.extd == 1) — це VESC: телеметрія STATUS_x.
//     Реальну команду дістаємо з ID через VESC_CMD_FROM_EID() → switch по cmd.
//   • standard (11-bit, msg.extd == 0) — це НАШІ кадри від дисплея
//     (газ 0x202, гальмо 0x204, кнопки, heartbeat) → switch по msg.identifier.
//
// VESC-телеметрія приходить кадрами асинхронно; збираємо останні значення в
// холдинг-структуру `vs`, а на найповільнішому STATUS_5 проштовхуємо все разом
// у EbikeData. Газ/гальмо лише складаємо в s_thr_*/s_brk_* — застосовує їх
// окремий drive_ctrl_task.
// ─────────────────────────────────────────────────────────────────────────────

static void rx_task(void *arg)
{
    twai_message_t msg;
    while (true) {
        // Блокуючий прийом з таймаутом 100 мс; нема кадру — просто чекаємо далі.
        if (twai_receive(&msg, pdMS_TO_TICKS(100)) != ESP_OK) {
            continue;
        }

        if (msg.extd) {
            s_vesc_last_us = esp_timer_get_time();   // ← ДОДАТИ: VESC на зв'язку
            // ── VESC (29-bit extended) ─────────────────────────────────────
            //ESP_LOGI(TAG, "cmd=%u", (unsigned)VESC_CMD_FROM_EID(msg.identifier)); // дебаг прийому
            uint8_t cmd = VESC_CMD_FROM_EID(msg.identifier);

            // Багатокадрова відповідь VESC на НАШ запит (COMM_FW_VERSION тощо):
            // адресована нашому id (молодший байт == VESC_OWN_CAN_ID), а не STATUS.
            uint8_t vtarget = msg.identifier & 0xFF;
            if (vtarget == VESC_OWN_CAN_ID &&
                (cmd == CAN_PACKET_FILL_RX_BUFFER ||
                 cmd == CAN_PACKET_FILL_RX_BUFFER_LONG ||
                 cmd == CAN_PACKET_PROCESS_RX_BUFFER)) {
                vesc_id_rx_frame(cmd, msg.data, msg.data_length_code);
                continue;   // це відповідь нам, далі як STATUS не обробляємо
            }

            switch (cmd) {

                // STATUS: оберти, струм мотора, заповнення.
                case VESC_CMD_STATUS: {
                    if (msg.data_length_code < 8) break;
                    vesc_status_t s;
                    vesc_parse_status(msg.data, &s);
                    taskENTER_CRITICAL(&s_drive_mux);
                    vs.erpm    = s.erpm;
                    vs.i_motor = s.current_a;
                    vs.duty    = s.duty;
                    taskEXIT_CRITICAL(&s_drive_mux);
                    break;
                }

                // STATUS_3: спожита енергія, Вт·год (int32 / 10000).
                case VESC_CMD_STATUS_3:
                    vs.wh = (float)vesc_be_i32(msg.data, 0) / 10000.0f;
                    break;

                // STATUS_4: температури FET/мотора, вхідний струм.
                case VESC_CMD_STATUS_4: {
                    vesc_status4_t s;
                    vesc_parse_status4(msg.data, &s);
                    vs.t_fet = s.t_fet;
                    vs.t_mot = s.t_mot;
                    vs.i_in  = s.current_in_a;
                    break;
                }

                // STATUS_5: тахометр + напруга банку. Найповільніший кадр —
                // на ньому збираємо всі зібрані значення й оновлюємо EbikeData.
                case VESC_CMD_STATUS_5: {
                    vesc_status5_t s;
                    vesc_parse_status5(msg.data, &s);
                    vs.tacho = s.tacho;
                    vs.v_in  = s.v_in;
                    EbikeData::instance().updateFromVesc(
                        vs.v_in, vs.i_in, vs.erpm, vs.tacho, vs.wh, vs.t_fet, vs.t_mot, vs.duty);
                    break;
                }

                // STATUS_6: ADC1/ADC2/PPM (фізичні газ/гальмо/PPM на самому VESC).
                case VESC_CMD_STATUS_6: {
                    vesc_status6_t s;
                    vesc_parse_status6(msg.data, &s);
                    vs.adc1 = s.adc1;
                    vs.adc2 = s.adc2;
                    vs.ppm  = s.ppm;
                    static int64_t last = 0;
                    int64_t now = esp_timer_get_time();
                    if (now - last > 200000) {          // ~5 Гц, щоб не флудити
                        last = now;
                        //ESP_LOGI("PPM", "adc1=%.3f adc2=%.3f ppm=%.3f", s.adc1, s.adc2, s.ppm);
                    }
                    break;
                }
                default:
                    break;
            }

        } else {
            // ── Наші кадри від дисплея (11-bit standard) ────────────────────
            switch (msg.identifier) {

                // Газ / об'єднаний Drive CMD (0x202):
                case EBT_ID_THROTTLE_CMD: {
                    int64_t ts = esp_timer_get_time();
                    if (msg.data_length_code == 8) {
                        // 12-бітний об'єднаний кадр (газ + гальмо разом в одному пакеті)
                        ebt_drive_cmd_t dc;
                        ebt_drive_cmd_unpack(msg.data, &dc);
                        // SAFETY: відхиляємо/клампимо будь-які значення > 4095 (захист від битого кадру!)
                        uint16_t thr12 = (dc.throttle_12b <= 4095) ? dc.throttle_12b : 0;
                        uint16_t brk12 = (dc.brake_12b    <= 4095) ? dc.brake_12b    : 0;
                        taskENTER_CRITICAL(&s_drive_mux);
                        s_thr_raw_12b  = thr12;
                        s_thr_permille = (uint16_t)((thr12 * 1000UL) / 4095);
                        s_thr_last_us  = ts;
                        s_brk_raw_12b  = brk12;
                        s_brk_permille = (uint16_t)((brk12 * 1000UL) / 4095);
                        s_brk_last_us  = ts;
                        taskEXIT_CRITICAL(&s_drive_mux);
                    } else if (msg.data_length_code >= 3 && msg.data_length_code < 6) {
                        // Legacy 3-байтовий кадр газу
                        ebt_throttle_cmd_t tc;
                        ebt_throttle_unpack(msg.data, &tc);
                        uint16_t pm = (tc.permille <= 1000) ? tc.permille : 0;
                        taskENTER_CRITICAL(&s_drive_mux);
                        s_thr_permille = pm;
                        s_thr_raw_12b  = (uint16_t)((pm * 4095UL) / 1000);
                        s_thr_last_us  = ts;
                        taskEXIT_CRITICAL(&s_drive_mux);
                    }
                    break;
                }

                // Гальмо legacy (0x204):
                case EBT_ID_BRAKE_CMD: {
                    if (msg.data_length_code < 3) break;
                    ebt_throttle_cmd_t bc;
                    ebt_throttle_unpack(msg.data, &bc);
                    uint16_t pm = (bc.permille <= 1000) ? bc.permille : 0;
                    int64_t ts = esp_timer_get_time();
                    taskENTER_CRITICAL(&s_drive_mux);
                    s_brk_permille = pm;
                    s_brk_raw_12b  = (uint16_t)((pm * 4095UL) / 1000);
                    s_brk_last_us  = ts;
                    taskEXIT_CRITICAL(&s_drive_mux);
                    break;
                }

                // Подія кнопки (0x200) — поки заглушка.
                case EBT_ID_BTN_EVENT: {
                    ebt_btn_evt_t e; ebt_btn_evt_unpack(msg.data, &e);
                    // LEGACY: новий дисплей шле семантичні USER_CMD (0x201).
                    // Лишено для сумісності зі старою прошивкою верху.
                    ESP_LOGW(TAG, "BTN_EVENT (legacy) id=%u", e.button_id);
                    handle_btn_event(e.button_id, e.event);
                    break; 
                }

                // Користувацька команда (0x201) — поки заглушка.
                case EBT_ID_USER_CMD: {
                    ebt_user_cmd_msg_t c;
                    ebt_user_cmd_unpack(msg.data, &c);
                    handle_user_cmd(c.cmd_id, c.arg);
                    break;
                }

                // Налаштування з дисплея (0x203): key-value.
                case EBT_ID_SETTINGS_WR: {
                    if (msg.data_length_code < 5) break;
                    ebt_settings_wr_t sw; ebt_settings_wr_unpack(msg.data, &sw);
                    bool notify_ble = false;
                    if (sw.key == EBT_SET_THR_SRC) {
                        int prev = s_thr_src;
                        can_set_thr_src((int)sw.val);
                        if (s_thr_src != prev) notify_ble = true;
                    }
                    else if (sw.key == EBT_SET_AUTO_THR_FALLBACK) {
                        bool prev = s_auto_thr_fallback;
                        can_set_auto_thr_fallback(sw.val != 0);
                        if (s_auto_thr_fallback != prev) notify_ble = true;
                    }
                    else if (sw.key == EBT_SET_PORTAL) {
                        bool want = (sw.val != 0);
                        // Якщо активний домашній Wi-Fi STA — AP-портал заблоковано
                        if (want && wifi_sta_active()) break;
                        // свіжозгашений з вебу -> не даємо застарілому кадру підняти назад
                        if (want && esp_timer_get_time() < s_portal_lock_until_us) break;
                        // SAFETY: піднімати портал лише коли СТОЇМО. Гасити — завжди можна.
                        float spd = EbikeData::instance().getLiveData().speed_kmh;
                        if (want && spd > 1.0f) {
                            if (!s_portal_on) ESP_LOGW("PORTAL", "відмова: рухаємось (%.1f км/год)", spd);
                        } else if (want != s_portal_on) {          // лише на ЗМІНУ
                            s_portal_on = want;
                            notify_ble = true;
                            ESP_LOGI("PORTAL", "%s", want ? "ON (запит з меню)" : "OFF");
                            // Підняття/гасіння WiFi — НЕ тут: esp_wifi_start блокує сотні мс,
                            // а rx_task стопорити не можна. Будимо окрему задачу на CORE 0.
                            if (s_portal_task) xTaskNotifyGive(s_portal_task);
                        }
                    }
                    else if (sw.key == EBT_SET_WIFI_STA) {
                        bool want = (sw.val != 0);
                        if (want) wifi_sta_request_start();
                        else      wifi_sta_request_stop();
                        notify_ble = true;
                    }
                    else if (sw.key == EBT_SET_WIFI_STA_KEEP) {
                        wifi_sta_set_keep(sw.val != 0);
                        notify_ble = true;
                    }
                    else if (sw.key == EBT_SET_REVERSE_EN) {
                        EbikeSettings cur = EbikeData::instance().getSettings();
                        uint8_t want = (sw.val != 0) ? 1 : 0;
                        if (cur.reverse_enabled != want) {
                            EbikeData::instance().setReverseConfig(want, cur.reverse_speed_limit, cur.reverse_current_scale);
                            notify_ble = true;
                        }
                    }
                    else if (sw.key == EBT_SET_VESC_BT) {
                        bool want = (sw.val != 0);
                        bool changed = (want != s_bt_on);
                        // ставимо рівень на КОЖНОМУ кадрі (перший же — ще й ініціалізує пін,
                        // інакше при want==0 після ребуту він так і висів би входом),
                        // а в лог пишемо лише на зміну — ключ шлеться періодично.
                        vesc_bt_set(want);
                        if (changed) {
                            ESP_LOGI(TAG, "VESC BT -> %s", want ? "ON" : "OFF");
                            notify_ble = true;
                        }
                    }
                    else if (sw.key == EBT_SET_BRAKE_SIG) {
                        bool want = (sw.val != 0);
                        if (want != s_brake_sig_force) {
                            s_brake_sig_force = want;   // сам пін смикне drive_ctrl_task
                            notify_ble = true;
                            ESP_LOGI(TAG, "стоп-сигнал (тест з меню) -> %s", want ? "ON" : "OFF");
                        }
                    }
                    else if (sw.key == EBT_SET_TURN) {
                        int want = (int)sw.val;
                        if (want < 0 || want > 3) want = 0;   // сміття з шини -> вимкнено
                        if (want != s_turn) {
                            s_turn = want;   // фазу веде turn_blink_task
                            notify_ble = true;
                            static const char *nm[] = { "OFF", "L", "R", "АВАРІЙКА" };
                            ESP_LOGI(TAG, "поворотники -> %s", nm[want]);
                        }
                    }
                    else if (sw.key >= EBT_SET_LOWER_THR_MIN && sw.key <= EBT_SET_LOWER_BRK_DB) {
                        EbikeData::instance().setLowerCalibParam(sw.key, sw.val);
                        ESP_LOGI(TAG, "LOWER Calib key %d -> %u", (int)sw.key, (unsigned)sw.val);
                    }
                    else if (sw.key == EBT_SET_LOWER_CALIB_SAVE) {
                        EbikeData::instance().saveCalibToNvs();
                        notify_ble = true;
                        ESP_LOGI(TAG, "LOWER Calib saved to NVS!");
                    }
                    else if (sw.key == EBT_SET_CALIB_ACTIVE) {
                        bool active = (sw.val != 0);
                        if (s_calib_inhibit != active) {
                            s_calib_inhibit = active;
                            notify_ble = true;
                            if (active) {
                                EbikeData::instance().setMode(MODE_N);
                                ESP_LOGW(TAG, "CALIBRATION ACTIVE: motor drive INHIBITED, forced MODE_N");
                            } else {
                                EbikeSettings st = EbikeData::instance().getSettings();
                                bool valid_lower = (st.lower_thr_max > st.lower_thr_min + st.lower_thr_deadband);
                                if (s_thr_src == 1 && !valid_lower) {
                                    ESP_LOGE(TAG, "CALIBRATION ERROR: LOWER ADC not calibrated (thr_min=%u thr_max=%u)",
                                             st.lower_thr_min, st.lower_thr_max);
                                } else {
                                    ESP_LOGI(TAG, "CALIBRATION DONE, OK");
                                }
                            }
                        }
                    }
                    else if (sw.key == EBT_SET_AUTOLIGHT) {
                        bool want = (sw.val != 0);
                        if (s_autolight_enabled != want) {
                            s_autolight_enabled = want;
                            notify_ble = true;
                            ESP_LOGI("LIGHT", "Auto-headlight: %s", s_autolight_enabled ? "ENABLED" : "DISABLED");
                            if (!s_autolight_enabled) {
                                s_low_lux_start_ms = 0;
                                s_high_lux_start_ms = 0;
                            }
                        }
                    }
                    else if (sw.key == EBT_SET_SPEED_SRC) {
                        uint8_t mode = (uint8_t)sw.val;
                        if (mode >= 1 && mode <= 3 && mode != EbikeData::instance().getSettings().speedometer_mode) {
                            EbikeData::instance().setSpeedometerMode(mode);
                            EbikeData::instance().saveSettings();
                            notify_ble = true;
                            ESP_LOGI(TAG, "Speedometer mode set via CAN -> %d (%s)",
                                     mode, (mode == 2) ? "Sensor" : (mode == 3 ? "Hybrid" : "VESC"));
                        }
                    }
                    else if (sw.key == EBT_SET_PAS_PULSES_PER_REV) {
                        uint8_t magnets = (uint8_t)sw.val;
                        if (magnets >= 4 && magnets <= 36) {
                            EbikeData::instance().setPasMagnets(magnets);
                            notify_ble = true;
                            ESP_LOGI(TAG, "PAS magnets set via CAN -> %d", (int)magnets);
                        }
                    }
                    else if (sw.key == EBT_SET_LOWER_BT) {
                        ble_server_set_enabled(sw.val != 0);
                        notify_ble = true;
                    }
                    else if (sw.key == EBT_SET_BLACKBOX_REC) {
                        if (sw.val == 0) {
                            sd_bb_stop();
                            ESP_LOGI(TAG, "Blackbox STOP via CAN");
                        } else {
                            bool ok = sd_bb_start(sw.val);
                            ESP_LOGI(TAG, "Blackbox START via CAN (%u s) -> %s", (unsigned)sw.val, ok ? "OK" : "FAIL");
                        }
                    }
                    else if (sw.key == EBT_SET_ENV_SRC) {
                        uint8_t src = (sw.val <= EBT_ENV_SRC_MEAN) ? (uint8_t)sw.val : EBT_ENV_SRC_AUTO;
                        if (src != EbikeData::instance().getEnvSource()) {
                            EbikeData::instance().setEnvSource(src);
                            EbikeData::instance().saveSettings();
                            notify_ble = true;
                            static const char *nm[] = { "Auto", "Display", "Lower", "Mean" };
                            ESP_LOGI(TAG, "ENV source set via CAN -> %u (%s)", (unsigned)src, nm[src]);
                        }
                    }
                    if (notify_ble) {
                        ble_server_notify_settings();
                    }
                    break;
                }

                // Відповідь на запит BT сполучення від дисплея (0x220)
                case EBT_ID_BT_PAIR_RESP: {
                    ebt_bt_pair_resp_t resp;
                    ebt_bt_pair_resp_unpack(msg.data, &resp);
                    ble_server_handle_pair_resp(resp.action);
                    break;
                }

                // Heartbeat екрана (0x20E) — ознака, що дисплей живий (+ uptime/reset_reason/brightness).
                case EBT_ID_SCREEN_HB: {
                    bool was_offline = ((esp_timer_get_time() - s_screen_last_us) >= 500000);
                    s_screen_last_us = esp_timer_get_time();   // екран живий
                    ebt_screen_hb_t hb;
                    ebt_screen_hb_unpack(msg.data, &hb);
                    s_disp_uptime_s     = hb.uptime_s;
                    s_disp_brightness   = hb.brightness;
                    s_disp_reset_reason = hb.reset_reason;
                    if (was_offline) {
                        ESP_LOGI("VERSION", "Display came online (up=%lus, rst=%s), sending Lower build version (b%u)...",
                                 (unsigned long)hb.uptime_s, ebt_reset_reason_str(hb.reset_reason), EBT_BUILD_NUMBER);
                        can_send_lower_version();
                    }
                    break;
                }

                // Версія прошивки дисплея (0x207)
                case EBT_ID_SCREEN_VER: {
                    ebt_board_ver_t v;
                    ebt_board_ver_unpack(msg.data, &v);
                    s_display_ver_valid = true;
                    s_display_build_num = v.build_num;
                    snprintf(s_display_build_str, sizeof(s_display_build_str), "b%u (%04u-%02u-%02u %02u:%02u)",
                             v.build_num, v.year, v.month, v.day, v.hour, v.min);
                    ESP_LOGI("VERSION", "Display FW version: %s", s_display_build_str);
                    // Відповідаємо своєю версією, щоб дисплей теж знав нашу
                    can_send_lower_version();
                    break;
                }

                // Відповідь OTA від дисплея (0x2E0)
                case EBT_ID_OTA_ACK: {
                    ota_mgr_display_rx_ack(msg);
                    break;
                }

                // Скріншот дисплея по CAN (0x2E1 / 0x2E2)
                case EBT_ID_SNAP_META: {
                    s_screen_last_us = esp_timer_get_time();
                    disp_snap_rx_meta(msg.data);
                    break;
                }
                case EBT_ID_SNAP_DATA: {
                    s_screen_last_us = esp_timer_get_time();
                    disp_snap_rx_data(msg.data);
                    break;
                }

                // Сенсори дисплея (0x205: lux, raw_als, raw_white)
                case EBT_ID_DISP_SENSORS: {
                    ebt_disp_sensors_t sens;
                    ebt_disp_sensors_unpack(msg.data, &sens);
                    EbikeData::instance().setAmbientLux(sens.lux);

                    // Авто-ближнє світло: < 30 lx понад 3 с -> увімкнути; > 60 lx понад 5 с -> вимкнути
                    if (s_autolight_enabled && sens.lux >= 0.0f) {
                        int64_t now_ms = esp_timer_get_time() / 1000;
                        if (sens.lux < 30.0f) {
                            s_high_lux_start_ms = 0;
                            if (s_low_lux_start_ms == 0) {
                                s_low_lux_start_ms = now_ms;
                            } else if (!headlight_is_on() && (now_ms - s_low_lux_start_ms >= 3000)) {
                                s_headlight_by_auto = true;
                                headlight_set(true);
                            }
                        } else if (sens.lux > 60.0f) {
                            s_low_lux_start_ms = 0;
                            if (s_high_lux_start_ms == 0) {
                                s_high_lux_start_ms = now_ms;
                            } else if (headlight_is_on() && s_headlight_by_auto && (now_ms - s_high_lux_start_ms >= 5000)) {
                                s_headlight_by_auto = false;
                                headlight_set(false);
                            }
                        } else {
                            s_low_lux_start_ms = 0;
                            s_high_lux_start_ms = 0;
                        }
                    }
                    break;
                }

                // Сенсор середовища дисплея BME280 (0x206)
                case EBT_ID_DISP_ENV: {
                    ebt_dash_env_t env;
                    ebt_dash_env_unpack(msg.data, &env);
                    bool valid = (env.flags & EBT_ENV_FLAG_VALID) != 0;
                    EbikeData::instance().setDispEnv(env.t_amb, env.press_hpa, (float)env.humidity, valid);
                    break;
                }

                default:
                    break;
            }
        }
    }
}


// true, якщо останній SCREEN_HB свіжіший за 500 мс (екран на зв'язку).
bool screen_online(void) {
    return (esp_timer_get_time() - s_screen_last_us) < 500000;
}
uint32_t display_uptime_s(void)      { return s_disp_uptime_s; }
uint8_t  display_reset_reason(void)  { return s_disp_reset_reason; }
uint8_t  display_brightness_pct(void){ return s_disp_brightness; }
// true, якщо VESC слав STATUS свіжіше за 500 мс.
// Швидкий індикатор для біта vesc_ok у DASH_INDIC (0x104) — має реагувати миттєво.
// Чи піднятий captive portal (для біта стану в 0x104 і для safe-режиму тяги).
bool portal_active(void) { return s_portal_on; }

bool vesc_online(void) {
    return (esp_timer_get_time() - s_vesc_last_us) < 500000;
}

// Час (мкс) останнього отриманого VESC STATUS-кадру.
// Потрібен для логів з іншим порогом (напр. «offline >5s» у dashboard_tx),
// щоб не плодити кілька таймерів — джерело правди одне.
int64_t vesc_last_seen_us(void) {
    return s_vesc_last_us;
}

void can_send_std(uint16_t id, const uint8_t d[8]) {
    twai_message_t m = {};
    m.identifier = id; m.extd = 0; m.data_length_code = 8;
    for (int i = 0; i < 8; i++) m.data[i] = d[i];
    twai_transmit(&m, pdMS_TO_TICKS(10));
}

static void vesc_set_current_rel(float rel) {
    if (rel < -1.0f) { rel = -1.0f; }
    if (rel > 1.0f) { rel = 1.0f; }
    int32_t v = (int32_t)(rel * 100000.0f);
    uint32_t u = (uint32_t)v;
    twai_message_t m = {};
    m.identifier = VESC_EID(VESC_CMD_SET_CURRENT_REL, VESC_NODE_ID);
    m.extd = 1; m.data_length_code = 4;
    m.data[0]=(u>>24)&0xFF; m.data[1]=(u>>16)&0xFF; m.data[2]=(u>>8)&0xFF; m.data[3]=u&0xFF;
    // Таймаут 0: контур цокає 5 мс; чекати 10 мс на місце в черзі = відставання
    // гірше за пропущений кадр. Не влізло -> наступна команда через 5 мс.
    twai_transmit(&m, 0);
}

static void vesc_set_brake_rel(float rel) {
    if (rel < 0.0f) { rel = 0.0f; }
    if (rel > 1.0f) { rel = 1.0f; }
    int32_t v = (int32_t)(rel * 100000.0f);
    uint32_t u = (uint32_t)v;
    twai_message_t m = {};
    m.identifier = VESC_EID(VESC_CMD_SET_CURRENT_BRAKE_REL, VESC_NODE_ID);
    m.extd = 1; m.data_length_code = 4;
    m.data[0]=(u>>24)&0xFF; m.data[1]=(u>>16)&0xFF; m.data[2]=(u>>8)&0xFF; m.data[3]=u&0xFF;
    twai_transmit(&m, 0);
}


// ─────────────────────────────────────────────────────────────────────────────
// ramp_toward — плавно підводить поточне значення `cur` до `target`
// кроком не більше `step` за один виклик. Захищає від ривків, коли уставка
// стрибає різко (раптовий full-газ або full-гальмо).
// ─────────────────────────────────────────────────────────────────────────────
static inline float ramp_toward(float cur, float target, float step) {
    if (cur < target) {
        cur += step;
        if (cur > target) {
            cur = target;        // не перестрибуємо ціль угору
        }
    } else {
        cur -= step;
        if (cur < target) {
            cur = target;        // не перестрибуємо ціль униз
        }
    }
    return cur;
}

// Локальний газ/гальмо на НИЗУ (джерело "main").
// Пін газу:  GPIO1 (ADC1_CHANNEL_0, PIN_SPARE1)
// Пін гальма: GPIO4 (ADC1_CHANNEL_3, PIN_SPARE2)
void lower_adc_init(void) {
    if (s_lower_adc) return;
    adc_oneshot_unit_init_cfg_t u = {};
    u.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&u, &s_lower_adc) == ESP_OK) {
        adc_oneshot_chan_cfg_t c = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
        adc_oneshot_config_channel(s_lower_adc, ADC_CHANNEL_0, &c);
        adc_oneshot_config_channel(s_lower_adc, ADC_CHANNEL_3, &c);

        // Digital IO MUX: disable pullup, enable pulldown
        gpio_pullup_dis((gpio_num_t)PIN_SPARE1);
        gpio_pulldown_en((gpio_num_t)PIN_SPARE1);
        gpio_pullup_dis((gpio_num_t)PIN_SPARE2);
        gpio_pulldown_en((gpio_num_t)PIN_SPARE2);

        // RTC IO domain: on ESP32-S3, RTC pads (GPIO 0-21) can have hardware RTC pull-up
        // enabled by default after reset. We explicitly disable RTC pullup and enable RTC pulldown.
        if (rtc_gpio_is_valid_gpio((gpio_num_t)PIN_SPARE1)) {
            rtc_gpio_init((gpio_num_t)PIN_SPARE1);
            rtc_gpio_pullup_dis((gpio_num_t)PIN_SPARE1);
            rtc_gpio_pulldown_en((gpio_num_t)PIN_SPARE1);
        }
        if (rtc_gpio_is_valid_gpio((gpio_num_t)PIN_SPARE2)) {
            rtc_gpio_init((gpio_num_t)PIN_SPARE2);
            rtc_gpio_pullup_dis((gpio_num_t)PIN_SPARE2);
            rtc_gpio_pulldown_en((gpio_num_t)PIN_SPARE2);
        }
        ESP_LOGI(TAG, "LOWER ADC initialized on GPIO1 (ADC1_CH0) and GPIO4 (ADC1_CH3) with digital and RTC pull-downs");
    }
}

int lower_throttle_read_raw(void) {
    if (!s_lower_adc) lower_adc_init();
    int raw = 0;
    if (s_lower_adc) adc_oneshot_read(s_lower_adc, ADC_CHANNEL_0, &raw);
    return raw;
}

int lower_brake_read_raw(void) {
    if (!s_lower_adc) lower_adc_init();
    int raw = 0;
    if (s_lower_adc) adc_oneshot_read(s_lower_adc, ADC_CHANNEL_3, &raw);
    return raw;
}

uint16_t lower_throttle_permille(void) {
    EbikeSettings st = EbikeData::instance().getSettings();
    int min_val = (int)st.lower_thr_min + (int)st.lower_thr_deadband;
    int max_val = (int)st.lower_thr_max;
    if (!st.lower_calib_done || max_val <= min_val) {
        return 0;
    }
    int raw = lower_throttle_read_raw();
    // SAFETY: захист від обриву GND Холла / КЗ сигналу на +3.3V (інакше 4095 дав би 100% тяги!)
    if (raw > 3950 || (max_val < 3800 && raw > max_val + 250)) return 0;
    if (raw <= min_val) return 0;
    if (raw >= max_val) return 1000;
    return (uint16_t)((long)(raw - min_val) * 1000 / (max_val - min_val));
}

uint16_t lower_brake_permille(void) {
    EbikeSettings st = EbikeData::instance().getSettings();
    int min_val = (int)st.lower_brk_min + (int)st.lower_brk_deadband;
    int max_val = (int)st.lower_brk_max;
    if (!st.lower_calib_done || max_val <= min_val) {
        return 0;
    }
    int raw = lower_brake_read_raw();
    if (raw <= min_val) return 0;
    if (raw >= max_val) return 1000;
    return (uint16_t)((long)(raw - min_val) * 1000 / (max_val - min_val));
}

// ─────────────────────────────────────────────────────────────────────────────
// drive_ctrl_task — контур керування тягою/гальмом, 50 Гц.
//
// Алгоритм за цикл:
//   1. Беремо останні уставки, отримані по CAN: газ (s_thr_permille / 0x202)
//      і гальмо (s_brk_permille / 0x204), кожна 0..1000.
//   2. WATCHDOG: якщо кадр по каналу не оновлювався > STALE_US — канал
//      вважаємо «протухлим», його уставку в 0. Безпечна деградація: обрив
//      лінка/екрана = накат, а не фантомне гальмування чи газ.
//   3. Масштабуємо в відносний струм VESC через стелі THR_CAP / BRK_CAP
//      (обмеження потужності на час налагодження — підіймати ОБЕРЕЖНО).
//   4. ПРІОРИТЕТ ГАЛЬМА: поки є гальмо, газ примусово ведемо в 0.
//   5. РАМПА: уставка змінюється плавно (крок RAMP за цикл), без ривків.
//   6. Шлемо у VESC рівно ОДНУ команду за цикл: brake_rel АБО current_rel.
//
// Фізика: SET_CURRENT_BRAKE_REL на нерухомому колесі ефекту майже не дає —
// рекуперація потребує обертів. Ознака робочого пріоритету гальма — це
// ЗНИКНЕННЯ тяги, а не «відчуття гальмування» на місці.
// ─────────────────────────────────────────────────────────────────────────────
static void drive_ctrl_task(void *arg) {
    // ⚠️ ГЛОБАЛЬНА запобіжна стеля. 1.0 = режими працюють на повну (current_scale
    // як є). Знижуй, якщо треба обмежити потужність на час налагодження.
    // Частота контуру. 500 Гц => команда у VESC кожні 2 мс замість 5.
    // ПОТРІБЕН CONFIG_FREERTOS_HZ=1000 (2 мс = 2 тіки).
    const int     DRIVE_HZ = 500;
    const int     DRIVE_PERIOD_MS = 1000 / DRIVE_HZ;      // 2 мс
    const float   RATE_K   = 50.0f / (float)DRIVE_HZ;     // масштаб «за-цикл» кроків від старих 50 Гц

    const float   DRIVE_SAFETY_CAP = 1.0f;
    const float   BRK_CAP    = 0.15f;         // стеля гальма (теж піднімати обережно)
    const int64_t STALE_US   = 300000;        // 300 мс — поріг «протухання» каналу (час, не цикли)

    // Тюнінг контуру — з налаштувань (крутиться з веб-форми). Кеш оновлюємо
    // за тим же прапорцем, що й конфіг режиму.
    float RAMP            = 0.02f * RATE_K;
    float TAPER_KMH       = 13.0f;
    float REC_SPEED       = 0.02f;
    float TAPER_DUTY      = 0.05f;
    float REC_DUTY        = 0.05f;
    float TAPER_ERPM_FRAC = 0.10f;

    float   thr_applied = 0.0f;
    float   brk_applied = 0.0f;
    float   speed_k     = 1.0f;           // коеф. ліміту швидкості (асиметричний)
    float   erpm_k      = 1.0f;           // коеф. ліміту ERPM
    float   duty_k      = 1.0f;           // коеф. ліміту duty
    int64_t last_log    = 0;

    // Ціль коефіцієнта у вікні перед лімітом: 1 → 0. limit<=0 означає «без ліміту».
    auto window_target = [](float value, float limit, float window) -> float {
        if (limit <= 0.0f || window <= 0.0f) return 1.0f;
        float over = value - (limit - window);
        if (over <= 0.0f) return 1.0f;
        float t = 1.0f - over / window;
        return (t < 0.0f) ? 0.0f : t;
    };

    // Асиметричне згладжування: ріжемо ОДРАЗУ (безпека), відновлюємо ПОВІЛЬНО (~5 с),
    // щоб на межі ліміту газ не «вжжикав».
    auto taper = [&](float &k, float target, float rec = 0.004f) {
        if (target < k) k = target;
        else            k += fminf(rec * RATE_K, target - k);
    };

    // Кеш конфіга режиму; оновлюємо лише при перемиканні (не щоцикл).
    RideModeConfig mode = EbikeData::instance().getActiveMode();

    auto reload_tuning = [&]() {
        EbikeSettings st = EbikeData::instance().getSettings();
        RAMP            = st.tune_ramp * RATE_K;   // «за цикл» -> незалежно від DRIVE_HZ
        TAPER_KMH       = (st.tune_taper_kmh > 0.5f && st.tune_taper_kmh <= 8.0f) ? st.tune_taper_kmh : 2.5f;
        REC_SPEED       = (st.tune_rec_speed >= 0.01f) ? st.tune_rec_speed : 0.08f;
        TAPER_DUTY      = st.tune_taper_duty;
        REC_DUTY        = st.tune_rec_duty;
        TAPER_ERPM_FRAC = st.tune_erpm_frac;
    };
    reload_tuning();
    stoplight_set(false);   // ініціалізуємо пін одразу: інакше він висів би входом
                            // до першого гальмування (плаваючий рівень на ліхтарі)
    esp_task_wdt_add(NULL); // моніторимо контур тяги апаратним TWDT (10 с -> panic/reboot)
    bool prev_reverse = false;

    while (true) {
        esp_task_wdt_reset();
        const int64_t now = esp_timer_get_time();

        // getLiveData() бере мютекс (до 10 мс), який ділять sd_log/gps/dash_tx.
        // У контурі 200 Гц смикати щоцикл марно — але при зміні режиму оновлюємо НЕГАЙНО!
        static EbikeLive live;
        static int64_t   live_ts = 0;

        // Режим змінився? (nextMode/prevMode/setManualLimits ставлять прапорець)
        if (EbikeData::instance().isLimitsUpdateNeeded()) {
            mode = EbikeData::instance().getActiveMode();
            live = EbikeData::instance().getLiveData();
            live_ts = now;
            reload_tuning();
            EbikeData::instance().clearLimitsUpdateFlag();
        } else if (now - live_ts > 50000) {
            live = EbikeData::instance().getLiveData();
            live_ts = now;
        }

        // Атомарний снапшот CAN-входів та VESC erpm/duty (захист від torn 64-бітних таймстемпів на 32-біт Xtensa!)
        uint16_t snap_thr_pm, snap_thr_12b, snap_brk_pm, snap_brk_12b;
        int64_t  snap_thr_us, snap_brk_us;
        float    snap_erpm, snap_duty;
        taskENTER_CRITICAL(&s_drive_mux);
        snap_thr_pm  = s_thr_permille;
        snap_thr_12b = s_thr_raw_12b;
        snap_thr_us  = s_thr_last_us;
        snap_brk_pm  = s_brk_permille;
        snap_brk_12b = s_brk_raw_12b;
        snap_brk_us  = s_brk_last_us;
        snap_erpm    = vs.erpm;
        snap_duty    = vs.duty;
        taskEXIT_CRITICAL(&s_drive_mux);

        int64_t thr_dt = now - snap_thr_us;
        int64_t brk_dt = now - snap_brk_us;

        // Джерело газу/гальма — з меню дисплея (0x203): 0=display, 1=main, 2=off.
        int src = s_thr_src;
        if (s_auto_thr_fallback && src == 0 && (thr_dt < 0 || thr_dt > 500000)) {
            if (EbikeData::instance().getSettings().lower_calib_done) {
                src = 1; // Dev: автоперехід на ADC низу при зникненні CAN від дисплея (лише якщо калібровано!)
            }
        }
        uint16_t thr_pm, brk_pm;
        float thr_norm = 0.0f, brk_norm = 0.0f;
        bool thr_fresh, brk_fresh;
        if (src == 1) {                 // main: локальний ADC низу
            thr_pm = lower_throttle_permille();
            brk_pm = lower_brake_permille();
            thr_norm = thr_pm / 1000.0f;
            brk_norm = brk_pm / 1000.0f;
            thr_fresh = brk_fresh = true;
        } else if (src == 2) {          // off: тяги нема (дебаг / антиконфлікт джерел)
            thr_pm = brk_pm = 0;
            thr_norm = brk_norm = 0.0f;
            thr_fresh = brk_fresh = false;
        } else {                        // display: газ/гальмо з CAN 0x202 (12-біт)
            thr_pm = snap_thr_pm;
            brk_pm = snap_brk_pm;
            thr_fresh = (thr_dt >= 0 && thr_dt < STALE_US);
            brk_fresh = (brk_dt >= 0 && brk_dt < STALE_US);
            thr_norm = thr_fresh ? (snap_thr_12b / 4095.0f) : 0.0f;
            brk_norm = brk_fresh ? (snap_brk_12b / 4095.0f) : 0.0f;
        }
        if (thr_norm < 0.0f) thr_norm = 0.0f; else if (thr_norm > 1.0f) thr_norm = 1.0f;
        if (brk_norm < 0.0f) brk_norm = 0.0f; else if (brk_norm > 1.0f) brk_norm = 1.0f;

        const int thr_age_ms = (int)(thr_dt / 1000);

        // ── Стоп-сигнал за гальмом, з гістерезисом ───────────────────────────
        // Беремо brk_pm — те саме, що бачить контур для ПОТОЧНОГО джерела, а не
        // сирий CAN-permille (інакше при src=main/off ліхтар жив би своїм життям).
        // Протухлий канал = 0: драйв гальмо теж занулює, і ліхтар не залипне,
        // якщо дисплей помер із затиснутою ручкою.
        // Гістерезис 150/100 ‰ — щоб на тремтінні ручки не блимало.
        {
            const uint16_t brk_eff = brk_fresh ? brk_pm : 0;
            const bool brk_want = s_stop_on ? (brk_eff >= 100) : (brk_eff > 150);
            const bool want = brk_want || s_brake_sig_force;   // тумблер меню тільки ДОДАЄ
            if (want != s_stop_on) stoplight_set(want);
        }

        // Стеля газу = масштаб струму режиму, але не вище запобіжної стелі.
        // MODE_N має current_scale=0 → газу нема взагалі.
        float thr_ceiling = mode.current_scale;
        if (thr_ceiling > DRIVE_SAFETY_CAP) thr_ceiling = DRIVE_SAFETY_CAP;
        if (s_calib_inhibit) {
            thr_ceiling = 0.0f;
            thr_norm = 0.0f;
        }

        float thr_t = thr_norm * thr_ceiling;
        const float brk_t = brk_norm * BRK_CAP;

        // ── Ліміти режиму: швидкість / ERPM / duty ───────────────────────────
        // Усі три працюють однаково: у вікні перед лімітом газ плавно спадає до 0.
        // Беремо НАЙЖОРСТКІШИЙ (перемноженням), тож спрацьовує той, що ближче.

        // швидкість (км/год) — з телеметрії; max_speed<=0.5 → без ліміту
        taper(speed_k, window_target(live.speed_kmh,
                                     (mode.max_speed > 0.5f) ? mode.max_speed : 0.0f,
                                     TAPER_KMH), REC_SPEED);

        // ERPM — сирі оберти від VESC; erpm_limit<=0 → без ліміту
        taper(erpm_k, window_target(fabsf(snap_erpm), mode.erpm_limit,
                                    mode.erpm_limit * TAPER_ERPM_FRAC));

        // duty — VESC присилає його в STATUS. Ліміт має сенс лише в діапазоні
        // (0.01 .. 0.99): 0.99+ = стеля самого VESC, ~0 = нейтраль (там і струм 0).
        float duty_lim = (mode.max_duty > 0.01f && mode.max_duty < 0.99f) ? mode.max_duty : 0.0f;
        taper(duty_k, window_target(fabsf(snap_duty), duty_lim,
                                    fminf(TAPER_DUTY, duty_lim * 0.5f)), REC_DUTY);

        thr_t *= speed_k * erpm_k * duty_k;

        // SAFETY: поки портал піднятий — тяги нема (конфігуруємо стоячи).
        if (s_portal_on) { thr_t = 0.0f; }

        // GUARD: пауза на час OTA або поки радіо стартує/гаситься — не шлемо у VESC.
        if (s_drive_paused || portal_radio_settling()) {
            thr_applied = 0.0f;
            brk_applied = 0.0f;
            vTaskDelay(pdMS_TO_TICKS(DRIVE_PERIOD_MS));
            continue;
        }

        // GUARD: поки VESC не на шині — НЕ шлемо йому нічого. Інакше кадри не ACK-аються,
        // TEC росте на +8 за кадр і на 200 Гц ми влітаємо в BUS-OFF за ~160 мс (стартовий шторм).
        if (!vesc_online()) {
            thr_applied = 0.0f;
            brk_applied = 0.0f;
            vTaskDelay(pdMS_TO_TICKS(DRIVE_PERIOD_MS));
            continue;
        }

        const bool is_reverse = (live.current_mode == MODE_R);
        if (is_reverse != prev_reverse) {
            thr_applied = 0.0f; // обнулюємо рампу при перемиканні R <-> вперед
            prev_reverse = is_reverse;
        }

        // Захист заднього ходу: блокуємо реверс лише якщо байк рухається УПЕРЕД (знаковий snap_erpm > 100)
        // (раніше перевіряли беззнаковий speed_kmh > 1.5, що різало сам задній хід на 1.5 км/год!)
        if (is_reverse && snap_erpm > 100.0f) {
            thr_t = 0.0f;
        }

        if (brk_t > 0.01f) {
            // ── Гілка ГАЛЬМА (пріоритет; гальмо НЕ масштабуємо режимом — повна влада) ─
            brk_applied = ramp_toward(brk_applied, brk_t, RAMP);
            thr_applied = 0.0f;   // Негайне обнулення тяги при гальмуванні (безпека!)
            vesc_set_brake_rel(brk_applied);
        } else {
            // ── Гілка ГАЗУ (асиметрична рампа: плавний старт, швидке скидання без "шлейфу") ─
            brk_applied = 0.0f;
            const float RAMP_UP = RAMP;
            // При повному відпусканні газу (thr_t <= 0.005f) скидання за ~40 мс; при частковому — у 5 разів швидше за наростання
            const float RAMP_DOWN = (thr_t <= 0.005f) ? 0.04f : (RAMP * 5.0f);
            if (thr_applied < thr_t) {
                thr_applied += RAMP_UP;
                if (thr_applied > thr_t) thr_applied = thr_t;
            } else if (thr_applied > thr_t) {
                thr_applied -= RAMP_DOWN;
                if (thr_applied < thr_t) thr_applied = thr_t;
            }
            // У режимі R надсилаємо від'ємний відносний струм (реверс VESC)
            vesc_set_current_rel(is_reverse ? -thr_applied : thr_applied);
        }

        if (now - last_log > 500000) {
            last_log = now;
            ESP_LOGI("DRIVE",
                     "src=%d mode=%u scale=%.2f spd=%.1f/%.0f erpm=%.0f/%.0f duty=%.2f/%.2f "
                     "k=%.2f/%.2f/%.2f thr=%u(age=%dms) brk=%u -> %s applied=%.3f",
                     src, (unsigned)live.current_mode, mode.current_scale,
                     live.speed_kmh, mode.max_speed,
                     vs.erpm, mode.erpm_limit,
                     vs.duty, mode.max_duty,
                     speed_k, erpm_k, duty_k,
                     (unsigned)thr_pm, thr_age_ms,
                     (unsigned)brk_pm,
                     (brk_t > 0.01f) ? "BRAKE" : "throttle",
                     (brk_t > 0.01f) ? brk_applied : thr_applied);
            EbikeData::instance().flushSettings();   // зберегти режим у NVS, якщо змінився
        }

        vTaskDelay(pdMS_TO_TICKS(DRIVE_PERIOD_MS));   // 500 Гц
    }
}


// ─────────────────────────────────────────────────────────────────────────────
// can_health_task — стежить за станом TWAI і піднімає шину після bus-off.
// Драйвер сам із bus-off НЕ виходить, тому це робимо вручну:
//   BUS_OFF      -> twai_initiate_recovery() (контролер іде в RECOVERING)
//   BUS_RECOVERED-> twai_start()             (повертаємось у RUNNING)
// ─────────────────────────────────────────────────────────────────────────────
static void can_health_task(void *arg)
{
    while (true) {
        uint32_t alerts = 0;
        // Блокуюче очікування алертів; таймаут 1 с — щоб таск періодично «дихав».
        if (twai_read_alerts(&alerts, pdMS_TO_TICKS(1000)) != ESP_OK) {
            continue;
        }

        if (alerts & TWAI_ALERT_ERR_PASS) {
            ESP_LOGW(TAG, "CAN: error-passive (помилки ростуть)");
        }
        if (alerts & TWAI_ALERT_RX_QUEUE_FULL) {
            ESP_LOGW(TAG, "CAN: RX-черга переповнена");
        }
        if (alerts & TWAI_ALERT_BUS_OFF) {
            ESP_LOGW(TAG, "CAN: BUS-OFF -> ініціюю відновлення");
            twai_initiate_recovery();   // BUS_OFF -> RECOVERING
        }
        if (alerts & TWAI_ALERT_BUS_RECOVERED) {
            ESP_LOGW(TAG, "CAN: відновлено -> twai_start()");
            twai_start();               // STOPPED -> RUNNING
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// screen_watch_task — логує появу/зникнення екрана (за свіжістю SCREEN_HB).
// ─────────────────────────────────────────────────────────────────────────────
static void screen_watch_task(void *arg)
{
    bool was_online = false;
    while (true) {
        bool on = screen_online();
        if (on != was_online) {
            ESP_LOGW(TAG, "SCREEN %s", on ? "online" : "OFFLINE");
            was_online = on;
        }
        vTaskDelay(pdMS_TO_TICKS(200));   // 5 Гц
    }
}


static volatile bool s_wifi_sta_on = false;
static volatile bool s_wifi_sta_keep = false;

bool wifi_sta_active(void) { return s_wifi_sta_on; }
bool wifi_sta_keep_enabled(void) { return s_wifi_sta_keep; }

void wifi_sta_set_keep(bool en)
{
    if (s_wifi_sta_keep == en) return;
    s_wifi_sta_keep = en;
    nvs_handle_t h;
    if (nvs_open("ebt_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "sta_keep", en ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Keep STA after reboot -> %s", en ? "ON" : "OFF");
}

void wifi_sta_request_start(void)
{
    s_portal_on = false;   // взаємовиключення з AP-порталом
    s_wifi_sta_on = true;
    if (s_portal_task) xTaskNotifyGive(s_portal_task);
}

void wifi_sta_request_stop(void)
{
    s_wifi_sta_on = false;
    if (s_portal_task) xTaskNotifyGive(s_portal_task);
}

// Запит на гасіння порталу з веб-форми. Скидаємо ТОЙ САМИЙ прапорець, що й меню:
// s_portal_on -> false, тож біт EBT_LINK_PORTAL_ON перестане йти наверх, і пункт
// у меню дисплея згасне сам. Саме гасіння радіо робить portal_apply_task.
void portal_request_start(void)
{
    if (s_wifi_sta_on) return; // AP-портал заблоковано, поки активний Wi-Fi STA
    s_portal_on = true;
    s_portal_lock_until_us = 0;
    if (s_portal_task) xTaskNotifyGive(s_portal_task);
}

void portal_request_stop(void)
{
    s_portal_on = false;
    s_portal_lock_until_us = esp_timer_get_time() + 2000000;   // 2 с "не вмикати назад"
    if (s_portal_task) xTaskNotifyGive(s_portal_task);
}

// Піднімає/гасить WiFi AP або STA поза rx_task (esp_wifi_start блокує сотні мс). CORE 0.
static void portal_apply_task(void *arg)
{
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        bool want_sta = s_wifi_sta_on;
        bool want_ap  = s_portal_on && !want_sta;

        if (!want_ap  && portal_is_up())   portal_stop();
        if (!want_sta && wifi_sta_is_up()) wifi_sta_stop();

        if (want_sta && !wifi_sta_is_up()) {
            wifi_sta_start();
            if (!wifi_sta_is_up()) s_wifi_sta_on = false; // напр. SSID ще не задано
        } else if (want_ap && !portal_is_up()) {
            portal_start();
        }
    }
}

void can_link_start(void)
{
    nvs_handle_t h;
    if (nvs_open("ebt_cfg", NVS_READONLY, &h) == ESP_OK) {
        uint8_t u = 0;
        if (nvs_get_u8(h, "thr_src", &u) == ESP_OK) s_thr_src = (int)u;
        if (nvs_get_u8(h, "thr_fall", &u) == ESP_OK) s_auto_thr_fallback = (u != 0);
        if (nvs_get_u8(h, "sta_keep", &u) == ESP_OK) s_wifi_sta_keep = (u != 0);
        nvs_close(h);
        ESP_LOGI(TAG, "Loaded ebt_cfg from NVS: thr_src=%d auto_thr_fallback=%d sta_keep=%d",
                 s_thr_src, s_auto_thr_fallback, (int)s_wifi_sta_keep);
    }

    uint16_t hw_v = lower_hw_get_ver();
    int tx_pin = lower_can_tx_pin();
    int rx_pin = lower_can_rx_pin();

    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
        (gpio_num_t)tx_pin, (gpio_num_t)rx_pin, TWAI_MODE_NORMAL);
    twai_timing_config_t  t = TWAI_TIMING_CONFIG_500KBITS();   // узгодити з VESC
    twai_filter_config_t  f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    g.rx_queue_len = 64;   // буфер під сплески кадрів
    g.tx_queue_len = 16;
    ESP_ERROR_CHECK(twai_driver_install(&g, &t, &f));
    gpio_set_pull_mode((gpio_num_t)rx_pin, GPIO_PULLUP_ONLY);
    ESP_ERROR_CHECK(twai_start());
    twai_reconfigure_alerts(
    TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED |
    TWAI_ALERT_ERR_PASS | TWAI_ALERT_RX_QUEUE_FULL, NULL);
    xTaskCreatePinnedToCore(can_health_task, "can_health", 3072, NULL, 10, NULL, 1);
    ESP_LOGI(TAG, "TWAI up @500k (HW %u.%u) TX=%d RX=%d", hw_v / 10, hw_v % 10, tx_pin, rx_pin);
    // can_rx — пріоритет 12 (ВИЩЕ за драйв): краще пропустити цикл газу,
    // ніж загубити кадр і переповнити RX-чергу.
    xTaskCreatePinnedToCore(rx_task, "can_rx", 6144, NULL, 12, NULL, 1);
    // Драйв — ЖОРСТКО на CORE 1. WiFi (портал) працює на CORE 0 і не чіпає
    // реалтайм-контур тяги (200 Гц).
    xTaskCreatePinnedToCore(drive_ctrl_task, "drv_ctrl", 4096, NULL, 11, NULL, 1);
    xTaskCreatePinnedToCore(portal_apply_task, "portal", 4096, NULL, 4, &s_portal_task, 0);
    if (s_wifi_sta_keep) {
        ESP_LOGI(TAG, "Keep STA after reboot enabled -> auto-starting Wi-Fi STA");
        wifi_sta_request_start();
    }
    xTaskCreatePinnedToCore(screen_watch_task, "scr_watch", 3584, NULL, 5, NULL, 0);
    // Блималка поворотників — теж CORE 0 (не реалтайм).
    xTaskCreatePinnedToCore(turn_blink_task, "turn_blink", 3072, NULL, 5, NULL, 0);
}