#pragma once
#include "lvgl.h"

// Створює елементи дашборда на активному екрані та запускає таймер оновлення (10 Гц).
// Викликати під lvgl_port_lock().
void ui_init(lv_disp_t *disp);

// Диспетчер кнопок (виклик із buttons_task). Повертає true, якщо подію
// оброблено на дисплеї локально (тоді в низ слати BTN_EVENT НЕ треба).
bool ui_handle_button_local(uint8_t id, uint8_t event);

// Джерело газу/гальма з меню: 0 = display (шлемо по CAN), 1 = main (низ), 2 = off.
int ui_get_thr_src(void);

// Captive portal: бажаний стан із меню (0/1). Реальний стан приходить з низу
// (DASH_INDIC) і синхронізує пункт меню — напр. коли портал вимкнули з веб-форми.
int ui_get_portal(void);

// BT-модуль VESC (0/1) — низ керує піном PIN_BT_KILL за ключем EBT_SET_VESC_BT.
int ui_get_vesc_bt(void);

// Стоп-сигнал примусово (0/1) — тест GPIO47 на низу, поки ручка гальма не підключена.
int ui_get_brake_sig(void);

// Поворотники: 0=off, 1=L, 2=R, 3=аварійка. Дисплей шле лише намір — блимає низ.
int ui_get_turn(void);

// Яскравість екрана (0=Auto, 1=10%, 2=20%, ..., 10=100%)
int ui_get_brightness(void);
void ui_set_brightness(int choice);

// Джерело спідометра: 0 = VESC, 1 = Sensor, 2 = Hybrid
int ui_get_speed_src(void);
void ui_set_speed_src(int choice);

// Джерело ENV-сенсора (BME280): 0 = Auto, 1 = Display, 2 = Lower, 3 = Mean
int ui_get_env_src(void);
void ui_set_env_src(int choice);

// Екран OTA-оновлення прошивки по CAN
void ui_show_ota_screen(int pct, const char *status);
void ui_hide_ota_screen(void);
void ui_show_lower_reboot_screen(void);
void ui_show_lower_flash_screen(void);
void ui_show_version_screen(void);

// Чи активний екран калібрування (для повної заборони тяги на мотор)
bool ui_is_calib_active(void);

// Bluetooth нижньої плати (LOWER BT)
int  ui_get_lower_bt(void);
void ui_set_lower_bt(int val);

// Синхронізація налаштувань та керування живленням
void ui_start_poweroff(void);
void ui_handle_remote_setting(uint8_t key, uint32_t val);


// Вікно запиту на BT-сполучення (виклики з CAN-лінка)


// Перемикання екранів та симуляція кнопок (для дебагу та serial CLI)
void ui_set_screen(int idx);
void ui_sim_button(uint8_t id, uint8_t event);
void ui_set_cruise_state(bool active, bool holding, int target_kmh);

// Збереження калібрування АЦП дисплея (з CLI або меню) у NVS
struct CtrlCalib;
void ui_set_disp_calib(const CtrlCalib &c);


