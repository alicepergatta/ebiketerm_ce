#pragma once
void controls_adc_init(void);
int  throttle_read_raw(void);   // 0..4095
void buttons_init(void);
uint16_t throttle_permille(void); //газ
void controls_tx_start(void);
int      brake_read_raw(void); //гальма
uint16_t brake_permille(void);
void buttons_start(void); //кнопки
bool any_button_down(void);
uint16_t throttle_permille_last(void);   // кеш, без читання ADC (для UI)
uint16_t brake_permille_last(void);
void controls_can_quiet(void);   // poweroff: зупинити відправку CAN з дисплея
void controls_tx_pause(bool pause); // пауза відправки газу/гальма на час OTA

struct CtrlCalib {
    int thr_min;
    int thr_max;
    int thr_deadband;
    int brk_min;
    int brk_max;
    int brk_deadband;
};
void controls_set_calib(const CtrlCalib &c);
CtrlCalib controls_get_calib(void);
void controls_sync_cached_settings(uint8_t key, uint32_t val);

