#include "rtc_ds3231.h"
#include "config.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "RTC";
static i2c_master_dev_handle_t s_dev = nullptr;
static portMUX_TYPE s_rtc_mux = portMUX_INITIALIZER_UNLOCKED;
static RtcTime      s_rtc_cache = {};
static bool         s_rtc_cache_valid = false;

#include "i2c_bus.h"

static inline uint8_t bcd2dec(uint8_t b){ return (b>>4)*10 + (b&0x0F); }
static inline uint8_t dec2bcd(uint8_t d){ return ((d/10)<<4) | (d%10); }

bool rtc_init(void)
{
    i2c_master_bus_handle_t bus = lower_i2c_bus_get();
    if (!bus) return false;

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = DS3231_ADDR;
    dev_cfg.scl_speed_hz = 100000;
    if (i2c_master_bus_add_device(bus, &dev_cfg, &s_dev) != ESP_OK) { ESP_LOGE(TAG, "dev fail"); return false; }
    ESP_LOGI(TAG, "DS3231 SDA=%d SCL=%d", RTC_SDA, RTC_SCL);
    rtc_poll_once();
    return true;
}

bool rtc_read(RtcTime *t)
{
    if (!s_dev || !t) return false;
    static int s_rtc_errs = 0;
    uint8_t reg = 0x00, b[7];
    if (i2c_master_transmit_receive(s_dev, &reg, 1, b, 7, 100) != ESP_OK) {
        if (++s_rtc_errs >= 3) {
            s_rtc_errs = 0;
            lower_i2c_bus_reset();
        }
        return false;
    }
    s_rtc_errs = 0;
    t->sec  = bcd2dec(b[0] & 0x7F); t->min   = bcd2dec(b[1] & 0x7F);
    t->hour = bcd2dec(b[2] & 0x3F); t->dow   = b[3];
    t->date = bcd2dec(b[4] & 0x3F); t->month = bcd2dec(b[5] & 0x1F);
    t->year = bcd2dec(b[6]);
    taskENTER_CRITICAL(&s_rtc_mux);
    s_rtc_cache = *t;
    s_rtc_cache_valid = true;
    taskEXIT_CRITICAL(&s_rtc_mux);
    return true;
}

void rtc_poll_once(void)
{
    RtcTime tmp = {};
    rtc_read(&tmp);
}

bool rtc_get_cached(RtcTime *t)
{
    if (!t) return false;
    bool ok;
    taskENTER_CRITICAL(&s_rtc_mux);
    ok = s_rtc_cache_valid;
    if (ok) *t = s_rtc_cache;
    taskEXIT_CRITICAL(&s_rtc_mux);
    return ok;
}

bool rtc_set(const RtcTime *t)
{
    if (!s_dev || !t) return false;
    uint8_t pkt[8] = { 0x00, dec2bcd(t->sec), dec2bcd(t->min), dec2bcd(t->hour),
                       (uint8_t)(t->dow ? t->dow : 1), dec2bcd(t->date), dec2bcd(t->month), dec2bcd(t->year) };
    bool ok = (i2c_master_transmit(s_dev, pkt, 8, 100) == ESP_OK);
    if (ok) {
        taskENTER_CRITICAL(&s_rtc_mux);
        s_rtc_cache = *t;
        s_rtc_cache_valid = true;
        taskEXIT_CRITICAL(&s_rtc_mux);
    }
    return ok;
}

// ─────────────────────────────────────────────────────────────────────────────
// Календарні хелпери (без залежності від RTC-заліза).
//
// Основа — перетворення дати в «дні від 1970-01-01» і назад (алгоритм Говарда
// Гіннанта). Через нього перенос доби/місяця/року й високосні виходять самі,
// без ланцюжка if-ів, і рік 2100 (НЕ високосний) теж відпрацює правильно.
// ─────────────────────────────────────────────────────────────────────────────
static int32_t days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);
    const int32_t era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = (uint32_t)(y - era * 400);                    // [0, 399]
    const uint32_t doy = (uint32_t)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;        // [0, 146096]
    return era * 146097 + (int32_t)doe - 719468;
}

static void civil_from_days(int32_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int32_t era = (z >= 0 ? z : z - 146096) / 146097;
    const uint32_t doe = (uint32_t)(z - era * 146097);                 // [0, 146096]
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int32_t  yy  = (int32_t)yoe + era * 400;
    const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const uint32_t mp  = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp + (mp < 10 ? 3 : -9));
    *y = yy + (*m <= 2);
}

// 1970-01-01 — четвер, тож (дні + 4) % 7 дає 0=неділя. Віддаємо ISO: 1=Пн..7=Нд
// (та сама конвенція, що в закоментованому rtc_set у main.cpp: 9.06.2026 -> dow=2).
uint8_t rtc_dow_from_date(int year_full, int month, int date)
{
    int32_t days = days_from_civil(year_full, month, date);
    int w = (int)(((days % 7) + 11) % 7);   // +11 = +4 (зсув епохи) +7 (щоб не було мінуса)
    return (uint8_t)(w == 0 ? 7 : w);       // 0 (нд) -> 7
}

void rtc_add_minutes(RtcTime *t, int minutes)
{
    if (!t) return;
    const int year_full = (t->year < 100) ? 2000 + t->year : t->year;

    int64_t total = (int64_t)days_from_civil(year_full, t->month, t->date) * 1440
                  + t->hour * 60 + t->min + minutes;

    // Ділення з округленням «вниз» — щоб від'ємні зсуви теж переносили добу назад.
    int64_t days = total / 1440;
    int64_t rem  = total % 1440;
    if (rem < 0) { rem += 1440; days -= 1; }

    int y, m, d;
    civil_from_days((int32_t)days, &y, &m, &d);
    t->hour  = (uint8_t)(rem / 60);
    t->min   = (uint8_t)(rem % 60);
    t->date  = (uint8_t)d;
    t->month = (uint8_t)m;
    t->year  = (uint8_t)(y % 100);
    t->dow   = rtc_dow_from_date(y, m, d);
}