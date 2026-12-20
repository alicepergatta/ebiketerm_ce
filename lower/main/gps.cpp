#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "config.h"
#include "gps.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static const char *GTAG = "GPS";

// ─────────────────────────────────────────────────────────────────────────────
// Снапшот часу з останнього $GPRMC — щоб портал міг синхронізувати RTC.
// Пише gps_task, читає HTTP-обробник (інша задача), тож обмін іде під коротким
// спінлоком: інакше читач міг би зловити напівоновлений рядок (нове hh зі
// старим ss) і записати в RTC неіснуючий час.
// ─────────────────────────────────────────────────────────────────────────────
static portMUX_TYPE s_gps_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_snap_time[16] = {0};    // hhmmss.sss (UTC)
static char s_snap_date[16] = {0};    // ddmmyy
static char s_snap_stat[4]  = {0};    // A = валідний фікс, V = ні
static char s_snap_lat[16]  = {0};    // ddmm.mmmm
static char s_snap_ns[4]    = {0};    // N/S
static char s_snap_lon[16]  = {0};    // dddmm.mmmm
static char s_snap_ew[4]    = {0};    // E/W
static uint32_t s_total_bytes = 0;
static uint32_t s_total_sent  = 0;
static uint32_t s_total_rmc   = 0;
static uint8_t  s_snap_sats   = 0;
static int64_t  s_last_fix_us = 0;
static char     s_last_nmea[96] = {0};

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// Перевірка XOR контрольної суми NMEA ($...*XX)
static bool nmea_checksum_ok(const char *line) {
    if (!line || line[0] != '$') return false;
    const char *star = strchr(line + 1, '*');
    if (!star || !star[1] || !star[2]) return false;
    int hi = hex_nibble(star[1]);
    int lo = hex_nibble(star[2]);
    if (hi < 0 || lo < 0) return false;
    uint8_t expected = (uint8_t)((hi << 4) | lo);
    uint8_t calc = 0;
    for (const char *p = line + 1; p < star; p++) {
        calc ^= (uint8_t)(*p);
    }
    return calc == expected;
}

// ─────────────────────────────────────────────────────────────────────────────
// nmea_field — дістає N-те поле (між комами) з рядка NMEA у out.
// Поле 0 — це "$GPRMC". Порожнє поле -> "". Зупиняється на '*' (далі контр.сума).
// ─────────────────────────────────────────────────────────────────────────────
static void nmea_field(const char *s, int idx, char *out, int outsz) {
    int field = 0, oi = 0;
    out[0] = '\0';
    for (const char *p = s; *p; p++) {
        if (*p == ',' || *p == '*') {
            if (field == idx) { out[oi] = '\0'; return; }
            field++; oi = 0;
            if (*p == '*') break;
        } else if (field == idx && oi < outsz - 1) {
            out[oi++] = *p;
        }
    }
    if (field == idx) out[oi] = '\0';
}

// ─────────────────────────────────────────────────────────────────────────────
// nmea_to_deg — конвертує NMEA-координату у десяткові градуси.
//   формат: "ddmm.mmmm" (широта, deg_digits=2) або "dddmm.mmmm" (довгота, =3)
//   перші deg_digits цифр — градуси, решта — хвилини.
//   decimal = градуси + хвилини/60; знак мінус для півкуль S та W.
// ─────────────────────────────────────────────────────────────────────────────
static double nmea_to_deg(const char *val, const char *hemi, int deg_digits) {
    if ((int)strlen(val) < deg_digits + 2) return 0.0;
    char dbuf[8] = {0};
    strncpy(dbuf, val, deg_digits);          // частина «градуси»
    double deg     = atof(dbuf);
    double minutes = atof(val + deg_digits); // решта — хвилини
    double dec = deg + minutes / 60.0;
    if (hemi[0] == 'S' || hemi[0] == 'W') dec = -dec;
    return dec;
}

// ─────────────────────────────────────────────────────────────────────────────
// gps_task — читає NMEA, парсить $GPRMC (час/дата/статус/координати) і раз/сек
// виводить у лог. Координати показуються лише при валідному фіксі (статус A).
//   $GPRMC,hhmmss,A|V,ddmm.mmmm,N|S,dddmm.mmmm,E|W,spd,course,ddmmyy,...
//          1=час  2=стат 3=шир   4    5=довг    6   ...     9=дата
// ─────────────────────────────────────────────────────────────────────────────
static void gps_task(void *arg) {
    uint8_t  buf[256];
    char     line[128];
    int      line_len = 0;
    uint32_t sentences = 0;
    int64_t  last_log = 0;

    char g_time[16] = {0};   // hhmmss.sss (UTC)
    char g_date[16] = {0};   // ddmmyy
    char g_status[4] = {0};  // A = валідний фікс, V = ні
    char g_lat[16] = {0}, g_ns[4] = {0};   // широта + N/S
    char g_lon[16] = {0}, g_ew[4] = {0};   // довгота + E/W

    while (true) {
        int n = uart_read_bytes(GPS_UART_NUM, buf, sizeof(buf), pdMS_TO_TICKS(100));
        if (n > 0) {
            taskENTER_CRITICAL(&s_gps_mux);
            s_total_bytes += (uint32_t)n;
            taskEXIT_CRITICAL(&s_gps_mux);
        }
        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '\n' || c == '\r') {
                if (line_len > 0) {
                    line[line_len] = '\0';
                    if (nmea_checksum_ok(line)) {
                        sentences++;
                        taskENTER_CRITICAL(&s_gps_mux);
                        s_total_sent++;
                        strlcpy(s_last_nmea, line, sizeof(s_last_nmea));
                        taskEXIT_CRITICAL(&s_gps_mux);
                        if (strncmp(line, "$GPGGA", 6) == 0 || strncmp(line, "$GNGGA", 6) == 0) {
                            char sat_s[8] = {0};
                            nmea_field(line, 7, sat_s, sizeof(sat_s));
                            if (sat_s[0]) {
                                taskENTER_CRITICAL(&s_gps_mux);
                                s_snap_sats = (uint8_t)atoi(sat_s);
                                taskEXIT_CRITICAL(&s_gps_mux);
                            }
                        }
                        if (strncmp(line, "$GPRMC", 6) == 0 || strncmp(line, "$GNRMC", 6) == 0) {
                            nmea_field(line, 1, g_time,   sizeof(g_time));    // час
                            nmea_field(line, 2, g_status, sizeof(g_status));  // A/V
                            nmea_field(line, 3, g_lat,    sizeof(g_lat));     // широта
                            nmea_field(line, 4, g_ns,     sizeof(g_ns));      // N/S
                            nmea_field(line, 5, g_lon,    sizeof(g_lon));     // довгота
                            nmea_field(line, 6, g_ew,     sizeof(g_ew));      // E/W
                            nmea_field(line, 9, g_date,   sizeof(g_date));    // дата
                            int64_t fix_ts = (g_status[0] == 'A') ? esp_timer_get_time() : 0;
                            // публікуємо снапшот одним махом
                            taskENTER_CRITICAL(&s_gps_mux);
                            s_total_rmc++;
                            if (fix_ts != 0) s_last_fix_us = fix_ts;
                            else if (g_status[0] == 'V') s_last_fix_us = 0;
                            memcpy(s_snap_time, g_time,   sizeof(s_snap_time));
                            memcpy(s_snap_date, g_date,   sizeof(s_snap_date));
                            memcpy(s_snap_stat, g_status, sizeof(s_snap_stat));
                            memcpy(s_snap_lat,  g_lat,    sizeof(s_snap_lat));
                            memcpy(s_snap_ns,   g_ns,     sizeof(s_snap_ns));
                            memcpy(s_snap_lon,  g_lon,    sizeof(s_snap_lon));
                            memcpy(s_snap_ew,   g_ew,     sizeof(s_snap_ew));
                            taskEXIT_CRITICAL(&s_gps_mux);
                        }
                    }
                    line_len = 0;
                }
            } else if (line_len < (int)sizeof(line) - 1) {
                line[line_len++] = c;
            } else {
                line_len = 0;
            }
        }

        int64_t now = esp_timer_get_time();
        if (now - last_log > 1000000) {     // раз/сек
            last_log = now;
            if (sentences == 0) {
                ESP_LOGW(GTAG, "тиша — перевір TX->RX(9), живлення, бод 9600");
            } else if (g_status[0] == 'A' && strlen(g_lat) > 4 && strlen(g_lon) > 4 &&
                       strlen(g_time) >= 6 && strlen(g_date) >= 6) {
                // є фікс + координати
                double lat = nmea_to_deg(g_lat, g_ns, 2);
                double lon = nmea_to_deg(g_lon, g_ew, 3);
                ESP_LOGI(GTAG, "fix=OK  lat=%.6f  lon=%.6f  UTC %c%c:%c%c:%c%c  %c%c/%c%c/20%c%c",
                    lat, lon,
                    g_time[0], g_time[1], g_time[2], g_time[3], g_time[4], g_time[5],
                    g_date[0], g_date[1], g_date[2], g_date[3], g_date[4], g_date[5]);
            } else if (strlen(g_time) >= 6 && strlen(g_date) >= 6) {
                // час є, фіксу/координат ще нема
                ESP_LOGI(GTAG, "UTC %c%c:%c%c:%c%c  дата %c%c/%c%c/20%c%c  fix=нема(V)  (%lu фраз/с)",
                    g_time[0], g_time[1], g_time[2], g_time[3], g_time[4], g_time[5],
                    g_date[0], g_date[1], g_date[2], g_date[3], g_date[4], g_date[5],
                    (unsigned long)sentences);
            } else {
                ESP_LOGI(GTAG, "дані йдуть (%lu фраз/с), час ще не готовий",
                         (unsigned long)sentences);
            }
            sentences = 0;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// gps_get_datetime — час/дата з останнього RMC, У UTC. Для кнопки «синхронізувати
// RTC» у порталі: в RTC пишемо ЧИСТИЙ UTC, зсув накладається лише на показ.
// ─────────────────────────────────────────────────────────────────────────────
static bool two_digits(const char *p, int *out) {
    if (!isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[1])) return false;
    *out = (p[0] - '0') * 10 + (p[1] - '0');
    return true;
}

bool gps_get_datetime(RtcTime *out_utc, bool *out_has_fix)
{
    char t[16], d[16], st[4];
    int64_t last_fix_us = 0;
    taskENTER_CRITICAL(&s_gps_mux);
    memcpy(t,  s_snap_time, sizeof(t));
    memcpy(d,  s_snap_date, sizeof(d));
    memcpy(st, s_snap_stat, sizeof(st));
    last_fix_us = s_last_fix_us;
    taskEXIT_CRITICAL(&s_gps_mux);

    if (out_has_fix) *out_has_fix = false;
    if (strlen(t) < 6 || strlen(d) < 6) return false;   // RMC ще не приходив

    int hh, mm, ss, dd, mo, yy;
    if (!two_digits(t + 0, &hh) || !two_digits(t + 2, &mm) || !two_digits(t + 4, &ss) ||
        !two_digits(d + 0, &dd) || !two_digits(d + 2, &mo) || !two_digits(d + 4, &yy)) {
        return false;
    }
    if (hh > 23 || mm > 59 || ss > 59 || dd < 1 || dd > 31 || mo < 1 || mo > 12) return false;

    if (out_utc) {
        out_utc->hour  = (uint8_t)hh;
        out_utc->min   = (uint8_t)mm;
        out_utc->sec   = (uint8_t)ss;
        out_utc->date  = (uint8_t)dd;
        out_utc->month = (uint8_t)mo;
        out_utc->year  = (uint8_t)yy;                    // 26 — як і решта коду
        out_utc->dow   = rtc_dow_from_date(2000 + yy, mo, dd);   // GPS дня тижня не дає
    }
    bool fresh_fix = (st[0] == 'A') && (last_fix_us != 0) && ((esp_timer_get_time() - last_fix_us) < 5000000LL);
    if (out_has_fix) *out_has_fix = fresh_fix;
    return true;
}

bool gps_get_location(double *out_lat, double *out_lon, bool *out_has_fix)
{
    char lat_str[16], ns_str[4], lon_str[16], ew_str[4], stat[4];
    int64_t last_fix_us = 0;
    taskENTER_CRITICAL(&s_gps_mux);
    memcpy(lat_str, s_snap_lat, sizeof(lat_str));
    memcpy(ns_str,  s_snap_ns,  sizeof(ns_str));
    memcpy(lon_str, s_snap_lon, sizeof(lon_str));
    memcpy(ew_str,  s_snap_ew,  sizeof(ew_str));
    memcpy(stat,    s_snap_stat, sizeof(stat));
    last_fix_us = s_last_fix_us;
    taskEXIT_CRITICAL(&s_gps_mux);

    bool fix = (stat[0] == 'A') && (last_fix_us != 0) && ((esp_timer_get_time() - last_fix_us) < 5000000LL);
    if (out_has_fix) *out_has_fix = fix;

    if (fix && strlen(lat_str) > 4 && strlen(lon_str) > 4) {
        if (out_lat) *out_lat = nmea_to_deg(lat_str, ns_str, 2);
        if (out_lon) *out_lon = nmea_to_deg(lon_str, ew_str, 3);
        return true;
    }
    if (out_lat) *out_lat = 0.0;
    if (out_lon) *out_lon = 0.0;
    return false;
}

void gps_get_diag(GpsDiag *out)
{
    if (!out) return;
    int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_gps_mux);
    out->rx_bytes  = s_total_bytes;
    out->sentences = s_total_sent;
    out->rmc_count = s_total_rmc;
    out->sats      = s_snap_sats;
    out->has_fix   = (s_snap_stat[0] == 'A') && (s_last_fix_us != 0) && ((now - s_last_fix_us) < 5000000LL);
    strlcpy(out->last_nmea, s_last_nmea, sizeof(out->last_nmea));
    taskEXIT_CRITICAL(&s_gps_mux);
}

void gps_test_start(void) {
    uart_config_t cfg = {};
    cfg.baud_rate  = GPS_UART_BAUD;          // 9600
    cfg.data_bits  = UART_DATA_8_BITS;
    cfg.parity     = UART_PARITY_DISABLE;
    cfg.stop_bits  = UART_STOP_BITS_1;
    cfg.flow_ctrl  = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    uart_driver_install(GPS_UART_NUM, 1024, 0, 0, NULL, 0);
    uart_param_config(GPS_UART_NUM, &cfg);
    uart_set_pin(GPS_UART_NUM, GPS_UART_TX, GPS_UART_RX,
                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);

    xTaskCreatePinnedToCore(gps_task, "gps", 4096, NULL, 5, NULL, 0);   // CORE 0: не реалтайм
    ESP_LOGI(GTAG, "GPS UART1 @ %d, RX=GPIO%d", GPS_UART_BAUD, GPS_UART_RX);
}