#pragma once
#include <stdbool.h>
#include "rtc_ds3231.h"   // RtcTime

// GPS: читання NMEA з UART (задача на CORE 0).
void gps_test_start(void);

// Останні час/дата з $GPRMC, У UTC (GPS іншого не дає).
//   out_utc     — куди покласти час; dow рахується з дати
//   out_has_fix — статус RMC: 'A' = валідний фікс, 'V' = ні
// Повертає false, якщо RMC ще не приходив або поля короткі/не числові —
// тоді out_utc не чіпається, а out_has_fix = false.
// Не блокує: читає снапшот під коротким спінлоком.
bool gps_get_datetime(RtcTime *out_utc, bool *out_has_fix);

// Останні координати (широта/довгота в градусах) та статус фіксу
bool gps_get_location(double *out_lat, double *out_lon, bool *out_has_fix);

// Розширена діагностика GPS (для CLI `gps` та Wi-Fi дебагу)
struct GpsDiag {
    uint32_t rx_bytes;       // усього прийнято байт з UART1
    uint32_t sentences;      // усього NMEA-фраз
    uint32_t rmc_count;      // кількість $GPRMC/$GNRMC
    uint8_t  sats;           // супутників із $GPGGA/$GNGGA
    bool     has_fix;        // RMC status == 'A'
    char     last_nmea[96];  // останній прийнятий рядок NMEA
};
void gps_get_diag(GpsDiag *out);
