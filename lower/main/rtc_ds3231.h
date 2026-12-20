#pragma once
#include <stdint.h>
struct RtcTime { uint8_t hour, min, sec, date, month, year, dow; };
bool rtc_init(void);
bool rtc_read(RtcTime *t);
bool rtc_set(const RtcTime *t);
// Оновлення кешу з Core 0 (1 Гц) та неблокуюче читання з Core 1 (dashboard_tx)
void rtc_poll_once(void);
bool rtc_get_cached(RtcTime *t);

// ─────────────────────────────────────────────────────────────────────────────
// Календарні хелпери. RTC тримає UTC; локальний час = UTC + effectiveTzOffsetMin().
// Живуть тут, а не в dashboard_tx/gps, щоб нормалізація дати була в ОДНОМУ місці.
// ─────────────────────────────────────────────────────────────────────────────
uint8_t rtc_dow_from_date(int year_full, int month, int date);  // 1=Пн .. 7=Нд
// Додає (або віднімає) хвилини з коректним переносом через добу/місяць/рік,
// з урахуванням високосних. Перераховує dow. year — дві цифри (26 = 2026).
void    rtc_add_minutes(RtcTime *t, int minutes);