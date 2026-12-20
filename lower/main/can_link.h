#pragma once
#include <stdint.h>
// TWAI (CAN) на нижній платі. Пара пінів — у config.h (LOWER_CAN_TX/RX).
void can_link_start(void);   // ініціалізує TWAI і піднімає RX-задачу
void can_send_std(uint16_t id, const uint8_t d[8]); // відправити стандартний 11-бітний CAN кадр
bool screen_online(void);    // екран на зв'язку (свіжий SCREEN_HB)?
uint32_t display_uptime_s(void);      // uptime дисплея з SCREEN_HB (с, 32-біт)
uint8_t  display_reset_reason(void);  // esp_reset_reason_t дисплея з SCREEN_HB
uint8_t  display_brightness_pct(void);// поточна яскравість дисплея (%) з SCREEN_HB
bool vesc_online(void);      // VESC на зв'язку (свіжий STATUS)?
int64_t vesc_last_seen_us(void);   // час останнього VESC STATUS, мкс
bool portal_active(void);      // captive portal піднятий на низу?
void portal_request_start(void);
void portal_request_stop(void);
void headlight_set(bool on);   // фара PIN_HEADLOW (спільний стан: кнопка + веб-портал)
bool headlight_is_on(void);
void headlight_high_set(bool on); // фара дальнє (PIN_HEADHIGH)
bool headlight_high_is_on(void);
void stoplight_set(bool on);   // стоп-сигнал PIN_STOP (пише drive_ctrl_task за гальмом)
bool stoplight_is_on(void);    // для біта EBT_IND_BRAKE у 0x104
void turn_set(int mode);       // намір поворотників: 0=off, 1=L, 2=R, 3=аварійка
int  turn_active(void);        // намір поворотників: 0=off, 1=L, 2=R, 3=аварійка
                               // (саме НАМІР, не фаза блимання — для EBT_IND_TURN_*)
void can_drive_pause(bool pause); // пауза відправки команд VESC на час OTA

bool display_version_received(void);
const char* display_version_str(void);
uint16_t display_build_num(void);
void can_send_lower_version(void);

// Локальний АЦП низу (GPIO1 / GPIO4)
void lower_adc_init(void);
int  lower_throttle_read_raw(void);
int  lower_brake_read_raw(void);
uint16_t lower_throttle_permille(void);
uint16_t lower_brake_permille(void);

// Налаштування та керування живленням
int  can_get_thr_src(void);
void can_set_thr_src(int src);
bool can_get_auto_thr_fallback(void);
void can_set_auto_thr_fallback(bool en);
bool can_get_vesc_bt(void);
void can_set_vesc_bt(bool en);
bool can_get_autolight(void);
void can_set_autolight(bool en);
bool can_get_calib_inhibit(void);
void can_set_calib_inhibit(bool en);
void can_set_brake_sig_force(bool on);
bool can_get_brake_sig_force(void);
void horn_set(bool on);
bool horn_is_on(void);
void lower_shutdown(void);

// Апаратна ревізія плати з NVS ("ebt_hw" / "ver"): 11 = HW 1.1 (стенд), 18 = HW 1.8 (нова плата, дефолт)
uint16_t lower_hw_get_ver(void);
void     lower_hw_set_ver(uint16_t ver);
int      lower_can_tx_pin(void);
int      lower_can_rx_pin(void);
