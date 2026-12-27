#include "can_link.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "config.h"
#include "controls.h"
#include "esp_log.h"
#include "ebt_enums.h"
#include "ui.h"
#include "screenshot.h"
static adc_oneshot_unit_handle_t s_adc;
static volatile uint16_t s_thr_pm = 0;   // кеш газу (оновлює controls_tx_task)
static volatile bool s_can_quiet = false;   // на poweroff / OTA: перестати слати CAN
void controls_can_quiet(void) { s_can_quiet = true; }
void controls_tx_pause(bool pause) { s_can_quiet = pause; }
static volatile uint16_t s_brk_pm = 0;   // кеш гальма

static CtrlCalib s_calib = {
    .thr_min = 1700,
    .thr_max = 2000,
    .thr_deadband = 40,
    .brk_min = 800,
    .brk_max = 2600,
    .brk_deadband = 40
};

void controls_set_calib(const CtrlCalib &c) {
    s_calib = c;
}

CtrlCalib controls_get_calib(void) {
    return s_calib;
}


void controls_adc_init(void)
{
    adc_oneshot_unit_init_cfg_t u = {};   // зануляє всі поля
    u.unit_id = ADC_UNIT_1;               // присвоюємо потрібне
    adc_oneshot_new_unit(&u, &s_adc);
    adc_oneshot_chan_cfg_t c = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_config_channel(s_adc, DISP_THROTTLE_ADC_CH, &c);
    adc_oneshot_config_channel(s_adc, DISP_BRAKE_ADC_CH, &c);

    // Pull-down на входах АЦП (GPIO3 газ, GPIO2 гальмо):
    // без підключених ручок або при обриві сигналу пін падає в 0 замість floating.
    gpio_pullup_dis(GPIO_NUM_3);
    gpio_pulldown_en(GPIO_NUM_3);
    gpio_pullup_dis(GPIO_NUM_2);
    gpio_pulldown_en(GPIO_NUM_2);
}


// Сирий ADC газу (0..4095). Калібрування — у throttle_permille().
int throttle_read_raw(void)   // 0..4095
{
    int raw = 0;
    adc_oneshot_read(s_adc, DISP_THROTTLE_ADC_CH, &raw);
    return raw;
}

// Сирий ADC гальма (0..4095). Калібрування — у brake_permille().
int brake_read_raw(void) {
    int raw = 0;
    adc_oneshot_read(s_adc, DISP_BRAKE_ADC_CH, &raw);
    return raw;
}

void buttons_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL<<DISP_BTN_MODE)|(1ULL<<DISP_BTN_PLUS)|
                        (1ULL<<DISP_BTN_MINUS),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}
// натиснута, якщо gpio_get_level(pin) == 0

// ── Параметри детектора ──────────────────────────────────────────────────────
#define BTN_POLL_MS    10
#define BTN_DEBOUNCE   3                       // 30 мс стабільності
#define BTN_LONG_MS    600
#define BTN_LONG_TICKS (BTN_LONG_MS / BTN_POLL_MS)

// Відповідність GPIO ↔ ID кнопки в протоколі.
struct BtnDef { int gpio; uint8_t id; };
static const BtnDef s_btns[] = {
    { DISP_BTN_MODE,  EBT_BTN_MODE  },
    { DISP_BTN_PLUS,  EBT_BTN_PLUS  },
    { DISP_BTN_MINUS, EBT_BTN_MINUS },
};
#define NBTN (int)(sizeof(s_btns)/sizeof(s_btns[0]))

static volatile bool s_any_btn_debounced = false;

// true, якщо ЗАРАЗ натиснута будь-яка кнопка (з 30 мс антидребезгом — без хибних пробуджень від EMI).
bool any_button_down(void) {
    return s_any_btn_debounced;
}

// ─────────────────────────────────────────────────────────────────────────────
// buttons_task — опитує 4 кнопки 100 Гц, з антидребезгом і коротким/довгим
// натисканням (логіка перенесена зі старого проєкту, адаптована під GPIO).
//   • стабільне натискання          -> запам'ятовуємо, скидаємо таймер
//   • утримання > BTN_LONG_MS        -> подія LONG (один раз)
//   • відпускання без LONG           -> подія SHORT
// Кожна кнопка обробляється незалежно.
// ─────────────────────────────────────────────────────────────────────────────
static void buttons_task(void *arg) {
    int      last_raw[NBTN]    = {0};   // останній сирий рівень
    int      same[NBTN]        = {0};   // лічильник стабільності
    bool     pressed[NBTN]     = {false};
    int      press_ticks[NBTN] = {0};
    bool     long_fired[NBTN]  = {false};
    bool     armed[NBTN]       = {false}; // захист від хибного перемикання екрана при увімкненні
    for (int i = 0; i < NBTN; i++) last_raw[i] = 1;   // підтяжка вгору = відпущено

    const int64_t BOOT_GRACE_US = 600000; // 600 мс захисний таймаут при старті

    while (true) {
        bool boot_passed = (esp_timer_get_time() > BOOT_GRACE_US);

        for (int i = 0; i < NBTN; i++) {
            int raw = gpio_get_level((gpio_num_t)s_btns[i].gpio);   // 0 = натиснута

            // Захист від стартового імпульсу: якщо кнопку затиснули для подачі живлення
            // на самопідхват (як MODE), вона не повинна спрацьовувати як SHORT при відпусканні.
            // Зводимо кнопку тільки після закінчення 600 мс та її фізичного відпускання.
            if (!armed[i]) {
                if (boot_passed && raw == 1) {
                    armed[i] = true;
                }
                last_raw[i] = raw;
                same[i] = 0;
                continue;
            }

            // антидребезг: рахуємо стабільні читання
            if (raw == last_raw[i]) {
                if (same[i] < BTN_DEBOUNCE) same[i]++;
            } else {
                same[i] = 0;
                last_raw[i] = raw;
            }

            // фронт стану реєструємо тільки коли рівень стабільний
            if (same[i] == BTN_DEBOUNCE) {
                bool now_pressed = (raw == 0);
                if (now_pressed && !pressed[i]) {           // натиснули
                    pressed[i] = true; press_ticks[i] = 0; long_fired[i] = false;
                } else if (!now_pressed && pressed[i]) {    // відпустили
                    pressed[i] = false;
                    // Семантику тримає ДИСПЛЕЙ: він вирішує й сам шле USER_CMD (0x201).
                    if (!long_fired[i]) ui_handle_button_local(s_btns[i].id, EBT_BTN_SHORT);
                }
            }

            // утримання → довге натискання (один раз)
            if (pressed[i]) {
                press_ticks[i]++;
                if (!long_fired[i] && press_ticks[i] >= BTN_LONG_TICKS) {
                    ui_handle_button_local(s_btns[i].id, EBT_BTN_LONG);
                    long_fired[i] = true;
                }
            }
        }
        bool any_now = false;
        for (int i = 0; i < NBTN; i++) {
            if (pressed[i]) { any_now = true; break; }
        }
        s_any_btn_debounced = any_now;
        screenshot_remote_poll();
        vTaskDelay(pdMS_TO_TICKS(BTN_POLL_MS));
    }
}

void buttons_start(void) { xTaskCreate(buttons_task, "btn", 4608, NULL, 6, NULL); }

static constexpr int DISP_ADC_FAULT_LOW  = 150;   // < 150: не підключено / обрив сигналу (pull-down -> ~0)
static constexpr int DISP_ADC_FAULT_HIGH = 3950;  // > 3950: обрив GND датчика Холла / КЗ на +3.3V

uint16_t throttle_raw_12b(void) { //газ 12-біт (0..4095)
    int min_val = s_calib.thr_min + s_calib.thr_deadband;
    int max_val = s_calib.thr_max;
    if (max_val <= min_val) {
        static int64_t last_warn_us = 0;
        int64_t now_us = esp_timer_get_time();
        if (now_us - last_warn_us > 3000000) {
            last_warn_us = now_us;
            ESP_LOGE("CTRL", "DISPLAY THROTTLE NOT CALIBRATED! thr_min=%u thr_max=%u", s_calib.thr_min, s_calib.thr_max);
        }
        return 0;
    }
    int raw = throttle_read_raw();
    if (raw < DISP_ADC_FAULT_LOW || raw > DISP_ADC_FAULT_HIGH) return 0;
    if (raw <= min_val) return 0;
    if (raw >= max_val) return 4095;
    return (uint16_t)((long)(raw - min_val) * 4095 / (max_val - min_val));
}

uint16_t brake_raw_12b(void) { //гальма 12-біт (0..4095)
    int min_val = s_calib.brk_min + s_calib.brk_deadband;
    int max_val = s_calib.brk_max;
    if (max_val <= min_val) {
        static int64_t last_warn_us = 0;
        int64_t now_us = esp_timer_get_time();
        if (now_us - last_warn_us > 3000000) {
            last_warn_us = now_us;
            ESP_LOGE("CTRL", "DISPLAY BRAKE NOT CALIBRATED! brk_min=%u brk_max=%u", s_calib.brk_min, s_calib.brk_max);
        }
        return 0;
    }
    int raw = brake_read_raw();
    if (raw < DISP_ADC_FAULT_LOW || raw > DISP_ADC_FAULT_HIGH) return 0;
    if (raw <= min_val) return 0;
    if (raw >= max_val) return 4095;
    return (uint16_t)((long)(raw - min_val) * 4095 / (max_val - min_val));
}

uint16_t throttle_permille(void) { //газ permille (0..1000) для UI/сумісності
    return (uint16_t)((throttle_raw_12b() * 1000UL) / 4095);
}

uint16_t brake_permille(void) { //гальма permille (0..1000) для UI/сумісності
    return (uint16_t)((brake_raw_12b() * 1000UL) / 4095);
}

static int s_last_src = -1, s_last_portal = -1, s_last_bt = -1, s_last_bsig = -1, s_last_turn = -1, s_last_calib = -1, s_last_spd = -1, s_last_env = -1;

void controls_sync_cached_settings(uint8_t key, uint32_t val)
{
    switch (key) {
    case EBT_SET_THR_SRC:      s_last_src = (int)val; break;
    case EBT_SET_PORTAL:       s_last_portal = (int)val; break;
    case EBT_SET_VESC_BT:      s_last_bt = (int)val; break;
    case EBT_SET_BRAKE_SIG:    s_last_bsig = (int)val; break;
    case EBT_SET_TURN:         s_last_turn = (int)val; break;
    case EBT_SET_SPEED_SRC:    s_last_spd = (val > 0) ? (int)(val - 1) : 0; break;
    case EBT_SET_CALIB_ACTIVE: s_last_calib = (int)val; break;
    case EBT_SET_ENV_SRC:      s_last_env = (int)val; break;
    default: break;
    }
}

// Задача 500 Гц: пакує газ та гальмо в один спільний 12-бітний кадр (0x202) й шле на низ.
static void controls_tx_task(void *arg) {
    // Частота відправки газу/гальма. 500 Гц => грануляція 2 мс замість 5.
    // ПОТРІБЕН CONFIG_FREERTOS_HZ=1000 (2 мс = 2 тіки).
    const int TX_HZ = 500;
    const int TX_PERIOD_MS = 1000 / TX_HZ;
    uint8_t counter = 0;
    while (true) {
        if (s_can_quiet) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }   // poweroff: мовчимо
        uint8_t buf[8];

        // читаємо ADC завжди (кеш для UI/скрінсейвера), але шлемо лише коли
        // джерело газу = display. main/off -> дисплей мовчить (керує низ або ніхто).
        uint16_t thr_12b = throttle_raw_12b();
        uint16_t brk_12b = brake_raw_12b();
        s_thr_pm = (uint16_t)((thr_12b * 1000UL) / 4095);
        s_brk_pm = (uint16_t)((brk_12b * 1000UL) / 4095);

        if (ui_get_thr_src() == 0) {          // 0 = display
            if (ui_is_calib_active() || brk_12b > 200) thr_12b = 0;   // ЗАБОРОНА ТЯГИ: під час калібрування або притиснутого гальма
            uint8_t flags = (brk_12b > 200) ? 0x01 : 0x00;
            ebt_drive_cmd_t dc = { thr_12b, brk_12b, counter, flags, 0 };
            ebt_drive_cmd_pack(buf, &dc);
            can_send_std(EBT_ID_DRIVE_CMD, buf);
        }

        // Налаштування -> низ (0x203): шлемо ТІЛЬКИ на РЕАЛЬНУ ЗМІНУ користувачем з дисплея.
        // Не спамимо періодично, щоб не затирати зміни з телефона / веб-порталу.
        {
            int calib = ui_is_calib_active() ? 1 : 0;
            if (s_last_calib != -1 && calib != s_last_calib) {
                s_last_calib = calib;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_CALIB_ACTIVE, (uint32_t)calib };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_calib == -1) {
                s_last_calib = calib;
            }

            int src = ui_get_thr_src();
            if (s_last_src != -1 && src != s_last_src) {
                s_last_src = src;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_THR_SRC, (uint32_t)src };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_src == -1) {
                s_last_src = src;
            }

            int portal = ui_get_portal();
            if (s_last_portal != -1 && portal != s_last_portal) {
                s_last_portal = portal;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_PORTAL, (uint32_t)portal };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_portal == -1) {
                s_last_portal = portal;
            }

            int bt = ui_get_vesc_bt();
            if (s_last_bt != -1 && bt != s_last_bt) {
                s_last_bt = bt;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_VESC_BT, (uint32_t)bt };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_bt == -1) {
                s_last_bt = bt;
            }

            int bsig = ui_get_brake_sig();
            if (s_last_bsig != -1 && bsig != s_last_bsig) {
                s_last_bsig = bsig;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_BRAKE_SIG, (uint32_t)bsig };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_bsig == -1) {
                s_last_bsig = bsig;
            }

            int turn = ui_get_turn();
            if (s_last_turn != -1 && turn != s_last_turn) {
                s_last_turn = turn;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_TURN, (uint32_t)turn };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_turn == -1) {
                s_last_turn = turn;
            }

            int spd = ui_get_speed_src();
            if (s_last_spd != -1 && spd != s_last_spd) {
                s_last_spd = spd;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_SPEED_SRC, (uint32_t)(spd + 1) };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_spd == -1) {
                s_last_spd = spd;
            }

            int env_src = ui_get_env_src();
            if (s_last_env != -1 && env_src != s_last_env) {
                s_last_env = env_src;
                ebt_settings_wr_t sw = { (uint8_t)EBT_SET_ENV_SRC, (uint32_t)env_src };
                ebt_settings_wr_pack(buf, &sw);
                can_send_std(EBT_ID_SETTINGS_WR, buf);
            } else if (s_last_env == -1) {
                s_last_env = env_src;
            }
        }

        counter++;
        vTaskDelay(pdMS_TO_TICKS(TX_PERIOD_MS));   // 500 Гц
    }
}

// Старт задачі відправки керування.
void controls_tx_start(void) {
    xTaskCreate(controls_tx_task, "ctrl_tx", 4096, NULL, 9, NULL);
}

// Останні зчитані значення (без доступу до ADC) — для UI/скрінсейвера.
uint16_t throttle_permille_last(void) { return s_thr_pm; }
uint16_t brake_permille_last(void)    { return s_brk_pm; }
