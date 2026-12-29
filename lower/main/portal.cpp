#include "portal.h"
#include "ebike_data.h"
#include "can_link.h"
#include "config.h"
#include "sd_storage.h"
#include "gps.h"
#include "rtc_ds3231.h"
#include "vesc_id.h"
#include "ota_mgr.h"
#include "build_info.h"
#include "esp_ota_ops.h"
#include "ws2812.h"
#include "esp_heap_caps.h"
#include "sys_metrics.h"
#include "speed_sensor.h"
#include "pas_sensor.h"
#include "bme280.h"
#include "bmi160.h"
#include "ble_server.h"
#include "disp_snap.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ebt_enums.h"
#include "ebt_edition.h"

#include "esp_log.h"
#include "esp_system.h"
#include <math.h>
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/gpio.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "freertos/semphr.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>    // strcasecmp
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>

static const char *TAG = "PORTAL";

// Дефолти. Реальні SSID/пароль читаються з NVS — їх можна змінити з веб-форми.
#define PORTAL_SSID_DEF  "me0west7"
#define PORTAL_PASS_DEF  "ride8420"     // >= 8 символів, інакше AP буде відкритою
#define PORTAL_CHAN      1
#define PORTAL_MAXC      4
#define NVS_NS           "portal"

static volatile bool    s_up        = false;
static httpd_handle_t   s_httpd     = NULL;
static esp_netif_t     *s_netif_ap  = NULL;
static esp_netif_t     *s_netif_sta = NULL;
static bool             s_wifi_init = false;   // esp_wifi_init робимо ОДИН раз
static bool             s_sta_events_reg = false;
static volatile bool    s_sta_up    = false;
static volatile bool    s_sta_has_ip = false;
static uint8_t          s_sta_ip[4] = {0, 0, 0, 0};
static volatile int64_t s_settle_until_us = 0; // радіо ще "дзвенить" (PHY-транзієнт)

static char s_ssid[33] = PORTAL_SSID_DEF;
static char s_pass[65] = PORTAL_PASS_DEF;
static char s_sta_ssid[33] = "";
static char s_sta_pass[65] = "";
static TaskHandle_t s_dns_task = NULL;         // captive-DNS
static TaskHandle_t s_telnet_task = NULL;      // TCP debug console (port 23)

// ── NVS: креденшели порталу та домашнього Wi-Fi STA ──────────────────────────
static void creds_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;   // ще не збережено -> дефолти
    size_t n = sizeof(s_ssid);     nvs_get_str(h, "ssid", s_ssid, &n);
    n = sizeof(s_pass);            nvs_get_str(h, "pass", s_pass, &n);
    n = sizeof(s_sta_ssid);        nvs_get_str(h, "sta_ssid", s_sta_ssid, &n);
    n = sizeof(s_sta_pass);        nvs_get_str(h, "sta_pass", s_sta_pass, &n);
    nvs_close(h);
}

static void creds_save(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (ssid && *ssid) { strlcpy(s_ssid, ssid, sizeof(s_ssid)); nvs_set_str(h, "ssid", s_ssid); }
    if (pass && *pass) { strlcpy(s_pass, pass, sizeof(s_pass)); nvs_set_str(h, "pass", s_pass); }
    nvs_commit(h);
    nvs_close(h);
}

void wifi_sta_set_creds(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (ssid) {
        strlcpy(s_sta_ssid, ssid, sizeof(s_sta_ssid));
        nvs_set_str(h, "sta_ssid", s_sta_ssid);
    }
    if (pass) {
        strlcpy(s_sta_pass, pass, sizeof(s_sta_pass));
        nvs_set_str(h, "sta_pass", s_sta_pass);
    }
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "STA creds saved: ssid='%s' (pass_len=%u)", s_sta_ssid, (unsigned)strlen(s_sta_pass));
}

void wifi_sta_get_ssid(char *out_ssid, size_t out_sz)
{
    creds_load();
    if (out_ssid && out_sz > 0) strlcpy(out_ssid, s_sta_ssid, out_sz);
}

// ── Фара ──────────────────────────────────────────────────────────────────────
// Фарою керує can_link (headlight_set/headlight_is_on) — спільний стан із кнопкою.

// ── Розбір form-urlencoded ────────────────────────────────────────────────────
static bool form_get(const char *body, const char *key, char *out, size_t out_sz)
{
    char pat[40];
    snprintf(pat, sizeof(pat), "%s=", key);
    const char *p = body;
    while ((p = strstr(p, pat)) != NULL) {
        if (p == body || *(p - 1) == '&') break;   // щоб "pass=" не збігся з хвостом іншого ключа
        p += 1;
    }
    if (!p) return false;

    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '&' && i < out_sz - 1) {
        if (*p == '+') { out[i++] = ' '; }
        else if (*p == '%' && p[1] && p[2]) {      // %XX
            char hex[3] = { p[1], p[2], 0 };
            out[i++] = (char)strtol(hex, NULL, 16);
            p += 2;
        }
        else { out[i++] = *p; }
        p++;
    }
    out[i] = 0;
    return true;
}

static int form_int(const char *body, const char *key, int def)
{
    char buf[24];
    if (!form_get(body, key, buf, sizeof(buf)) || !*buf) return def;
    return atoi(buf);
}

static float form_float(const char *body, const char *key, float def)
{
    char buf[24];
    if (!form_get(body, key, buf, sizeof(buf)) || !*buf) return def;
    return (float)atof(buf);
}

// ── Сторінка ──────────────────────────────────────────────────────────────────
static const char *PAGE_HEAD =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>setup</title><style>"
    "*,*:before,*:after{box-sizing:border-box}"
    "body{background:#111;color:#eee;font-family:system-ui,sans-serif;margin:0;padding:12px;max-width:600px}"
    "h1{color:#40C4D0;font-size:20px;margin:0 0 4px}"
    "h2{color:#40C4D0;font-size:15px;margin:20px 0 8px;border-bottom:1px solid #262626;padding-bottom:4px}"
    "table{width:100%;border-collapse:collapse}"
    "td{padding:6px 4px;border-bottom:1px solid #1c1c1c}"
    "td:last-child{text-align:right;color:#fff;font-weight:600}"
    ".k{color:#888}"
    "label{display:flex;justify-content:space-between;align-items:center;gap:12px;padding:7px 0}"
    "label span{color:#bbb;font-size:14px}"
    "input,select{background:#1c1c1c;color:#fff;border:1px solid #333;border-radius:5px;"
    "padding:7px 8px;width:130px;font-size:15px}"
    "button{width:100%;padding:12px;margin-top:8px;border:0;border-radius:6px;"
    "font-size:15px;font-weight:600;cursor:pointer}"
    ".pri{background:#40C4D0;color:#08282c}"
    ".sec{background:#2a2a2a;color:#eee}"
    ".warn{color:#E5A50A;font-size:13px;margin:12px 0}"
    ".ok{background:#14351b;color:#7BD88F;padding:10px;border-radius:6px;margin-bottom:12px}"
    ".bad{background:#3a1a1a;color:#FF8A8A;padding:10px;border-radius:6px;margin-bottom:12px}"
    ".table-wrap{width:100%;overflow-x:auto;-webkit-overflow-scrolling:touch;margin-bottom:8px}"
    ".modes{width:100%;min-width:340px;border-collapse:collapse;font-size:12px}"
    ".modes th{color:#888;font-weight:500;padding:4px 2px;text-align:center;font-size:11px}"
    ".modes td{padding:3px 2px;border:0}"
    ".modes td:first-child{color:#40C4D0;font-weight:700;text-align:left;width:20px}"
    ".modes input{width:100%;min-width:44px;padding:5px 2px;font-size:12px;text-align:center}"
    "a.btn{display:block;text-align:center;padding:12px;margin-top:8px;border-radius:6px;"
    "background:#2a2a2a;color:#eee;text-decoration:none;font-weight:600;font-size:15px}"
    "a.btn.pri{background:#40C4D0;color:#08282c}"
    ".logs td:last-child{text-align:right}"
    ".logs a{color:#40C4D0;text-decoration:none}"
    ".sz{color:#888;font-size:13px}"
    "</style></head><body>";

// warn=true -> червоний банер (напр. «GPS без fix»), інакше звичний зелений.
static esp_err_t send_page(httpd_req_t *req, const char *banner, bool warn = false)
{
    EbikeSettings st   = EbikeData::instance().getSettings();
    EbikeLive     live = EbikeData::instance().getLiveData();

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);

    char b[2048];
    if (banner && *banner) {
        snprintf(b, sizeof(b), "<div class='%s'>%s</div>", warn ? "bad" : "ok", banner);
        httpd_resp_sendstr_chunk(req, b);
    }

    // Стан RTC (UTC + локальний час)
    static const char *DOW_UA[] = { "?", "Пн", "Вт", "Ср", "Чт", "Пт", "Сб", "Нд" };
    RtcTime rtc_utc = {};
    char rtc_cell[72];
    if (rtc_read(&rtc_utc)) {
        RtcTime rtc_loc = rtc_utc;
        rtc_add_minutes(&rtc_loc, EbikeData::instance().effectiveTzOffsetMin(rtc_utc));
        const char *dw = (rtc_loc.dow >= 1 && rtc_loc.dow <= 7) ? DOW_UA[rtc_loc.dow] : "?";
        snprintf(rtc_cell, sizeof(rtc_cell), "%02u.%02u.20%02u %s %02u:%02u:%02u (UTC %02u:%02u)",
                 rtc_loc.date, rtc_loc.month, rtc_loc.year, dw,
                 rtc_loc.hour, rtc_loc.min, rtc_loc.sec,
                 rtc_utc.hour, rtc_utc.min);
    } else {
        strlcpy(rtc_cell, "нема зв'язку", sizeof(rtc_cell));
    }

    // Стан GPS — щоб було видно, чи вже є сенс тиснути «синхронізувати RTC».
    RtcTime gt = {}; bool gfix = false;
    bool ghave = gps_get_datetime(&gt, &gfix);
    char gps_cell[48];
    if (!ghave)     snprintf(gps_cell, sizeof(gps_cell), "нема даних");
    else if (!gfix) snprintf(gps_cell, sizeof(gps_cell), "без fix (UTC %02u:%02u:%02u)",
                             gt.hour, gt.min, gt.sec);
    else            snprintf(gps_cell, sizeof(gps_cell), "fix є — UTC %02u:%02u:%02u %02u.%02u.20%02u",
                             gt.hour, gt.min, gt.sec, gt.date, gt.month, gt.year);

    uint32_t free_ram = esp_get_free_heap_size();
    uint32_t total_ram = heap_caps_get_total_size(MALLOC_CAP_DEFAULT);
    uint32_t used_ram = (total_ram > free_ram) ? (total_ram - free_ram) : 0;
    unsigned int ram_pct = total_ram ? (unsigned int)((used_ram * 100ULL) / total_ram) : 0;
    SysMetrics sys = sys_metrics_get();

    float tl = 0.0f, pl = 0.0f, hl = 0.0f;
    bool lwr_ok = bme280_get_data(&tl, &pl, &hl);
    float td = 0.0f, pd = 0.0f, hd = 0.0f;
    bool disp_ok = EbikeData::instance().getDispEnv(&td, &pd, &hd);
    float tr = 0.0f, pr = 0.0f, hr = 0.0f;
    uint8_t active_src = EBT_ENV_ACTIVE_NONE;
    bool res_ok = EbikeData::instance().resolveEnvData(&tr, &pr, &hr, &active_src);
    float lux = EbikeData::instance().getAmbientLux();

    static const char *BADGE[] = { "", " [D]", " [L]", " [M]" };
    char env_res_cell[64], env_lwr_cell[64], env_disp_cell[64], lux_cell[24];
    if (res_ok) {
        snprintf(env_res_cell, sizeof(env_res_cell), "%.1f C / %.0f%% / %.1f hPa%s",
                 tr, hr, pr, (active_src <= 3) ? BADGE[active_src] : "");
    } else {
        strlcpy(env_res_cell, "NA", sizeof(env_res_cell));
    }
    if (lwr_ok) {
        snprintf(env_lwr_cell, sizeof(env_lwr_cell), "%.1f C / %.0f%% / %.1f hPa", tl, hl, pl);
    } else {
        strlcpy(env_lwr_cell, "NA", sizeof(env_lwr_cell));
    }
    if (disp_ok) {
        snprintf(env_disp_cell, sizeof(env_disp_cell), "%.1f C / %.0f%% / %.1f hPa", td, hd, pd);
    } else {
        strlcpy(env_disp_cell, "NA", sizeof(env_disp_cell));
    }
    if (lux >= 0.0f) {
        snprintf(lux_cell, sizeof(lux_cell), "%.0f lx", lux);
    } else {
        strlcpy(lux_cell, "NA", sizeof(lux_cell));
    }

    char sd_cell[128];
    const char *sd_err_s = sd_get_error_str();
    if (!sd_mounted()) {
        if (sd_err_s && sd_err_s[0]) snprintf(sd_cell, sizeof(sd_cell), "<span style='color:#FF8A8A'>NO SD CARD (%s)</span>", sd_err_s);
        else                         strlcpy(sd_cell, "<span style='color:#FF8A8A'>NO SD CARD</span>", sizeof(sd_cell));
    } else if (sd_get_error_code() != SD_ERR_NONE) {
        snprintf(sd_cell, sizeof(sd_cell), "<span style='color:#FF8A8A'>SD ERR (%s)</span>", sd_err_s[0] ? sd_err_s : "I/O");
    } else if (sd_bb_is_active()) {
        snprintf(sd_cell, sizeof(sd_cell), "<span style='color:#FF8A8A'>● REC 25Hz (%u s)</span>", (unsigned)sd_bb_remaining_s());
    } else {
        snprintf(sd_cell, sizeof(sd_cell), "OK (%.0f MB вільно)", sys.sd_free_mb);
    }

    snprintf(b, sizeof(b),
        "<h1>ebike setup</h1>"
        "<h2>Стан</h2><table>"
        "<tr><td class='k'>Батарея</td><td>%.1f V (%u%%)</td></tr>"
        "<tr><td class='k'>ODO</td><td>%.1f км</td></tr>"
        "<tr><td class='k'>Trip</td><td>%.2f км / %.1f Wh</td></tr>"
        "<tr><td class='k'>Темп. FET / мотор</td><td>%.0f / %.0f C</td></tr>"
        "<tr><td class='k'>ENV (активне)</td><td>%s</td></tr>"
        "<tr><td class='k'>ENV Display</td><td>%s</td></tr>"
        "<tr><td class='k'>ENV Lower</td><td>%s</td></tr>"
        "<tr><td class='k'>Освітлення</td><td>%s</td></tr>"
        "<tr><td class='k'>VESC</td><td>%s</td></tr>"
        "<tr><td class='k'>RTC</td><td>%s</td></tr>"
        "<tr><td class='k'>GPS</td><td>%s</td></tr>"
        "<tr><td class='k'>SD-карта</td><td>%s</td></tr>"
        "<tr><td class='k'>CPU Lower</td><td>%.1f%% (C0: %.1f%% / C1: %.1f%%)</td></tr>"
        "<tr><td class='k'>RAM Lower</td><td>%lu / %lu KB (%u%%) · Int %lu KB · PSRAM %lu KB</td></tr>"
        "<tr><td class='k'>Прошивка</td><td>%s</td></tr>"
        "</table>"
        "<p class='warn'>Поки портал увімкнено, тяга заблокована, а запис логу на паузі.</p>"
        "<a class='btn' href='/screen'>Екран дисплея</a>"
        "<a class='btn' href='/logs'>Логи на SD</a>"
        "<a class='btn' href='/pas'>Осцилограф PAS</a>"
        "<a class='btn' href='/vesc'>Діагностика VESC</a>"
        "<a class='btn pri' href='/ota'>Оновлення прошивки (OTA)</a>",
        live.voltage, (unsigned)live.battery_percent,
        live.odo_km, live.trip_km, live.trip_wh,
        live.temp_mosfet, live.temp_motor,
        env_res_cell, env_disp_cell, env_lwr_cell, lux_cell,
        vesc_online() ? "на зв'язку" : "нема", rtc_cell, gps_cell,
        sd_cell,
        sys.cpu_pct, sys.cpu0_pct, sys.cpu1_pct,
        (unsigned long)(used_ram / 1024), (unsigned long)(total_ram / 1024), ram_pct,
        (unsigned long)(sys.heap_int / 1024), (unsigned long)(sys.psram_free / 1024),
        EBT_BUILD_STR);
    httpd_resp_sendstr_chunk(req, b);

    snprintf(b, sizeof(b),
        "<form method='POST' action='/save'>"
        "<h2>Параметри</h2>"
        "<label><span>Діаметр колеса, мм</span><input name='wheel' type='number' step='any' value='%u'></label>"
        "<label><span>Полюси мотора</span><input name='poles' type='number' step='any' value='%u'></label>"
        "<label><span>Банок у батареї</span><input name='cells' type='number' step='any' value='%u'></label>"
        "<label><span>Мін. напруга банки</span><input name='vmin' type='number' step='any' value='%.2f'></label>"
        "<label><span>Макс. напруга банки</span><input name='vmax' type='number' step='any' value='%.2f'></label>"
        "<label><span>Спідометр</span><select name='spd'>"
        "<option value='1'%s>VESC</option>"
        "<option value='2'%s>Датчик</option>"
        "<option value='3'%s>Гібрид</option></select></label>"
        "<label><span>Датчик ENV (BME280)</span><select name='env'>"
        "<option value='0'%s>Auto (Display &rarr; Lower)</option>"
        "<option value='1'%s>Display (кермо)</option>"
        "<option value='2'%s>Lower (бокс)</option>"
        "<option value='3'%s>Mean (середнє)</option></select></label>",
        (unsigned)st.wheel_diam_mm, (unsigned)st.motor_poles,
        (unsigned)st.battery_cells, st.battery_min_v, st.battery_max_v,
        st.speedometer_mode == 1 ? " selected" : "",
        st.speedometer_mode == 2 ? " selected" : "",
        st.speedometer_mode == 3 ? " selected" : "",
        st.env_source == 0 ? " selected" : "",
        st.env_source == 1 ? " selected" : "",
        st.env_source == 2 ? " selected" : "",
        st.env_source == 3 ? " selected" : "");
    httpd_resp_sendstr_chunk(req, b);

    snprintf(b, sizeof(b),
        "<label><span>Часовий пояс, хв</span><input name='tz' type='number' step='any' value='%d'></label>"
        "<label><span>DST (літній час)</span><select name='dst'>"
        "<option value='0'%s>OFF</option>"
        "<option value='1'%s>AUTO</option>"
        "<option value='2'%s>ON</option></select></label>"
        "<p class='warn'>RTC тримає UTC; тут лише зсув для показу. "
        "Синхронізація з GPS — кнопка в розділі «Дії» нижче "
        "(окрема форма: вкладати форму у форму не можна).</p>"
        "<label><span>Скрінсейвер, хв (0=off)</span><input name='ss' type='number' step='any' value='%u'></label>",
        (int)st.tz_offset_min,
        st.tz_dst_mode == 0 ? " selected" : "",
        st.tz_dst_mode == 1 ? " selected" : "",
        st.tz_dst_mode == 2 ? " selected" : "",
        (unsigned)st.screensaver_timeout_min);
    httpd_resp_sendstr_chunk(req, b);

    snprintf(b, sizeof(b),
        "<h2>Адресна підсвітка (WS2812)</h2>"
        "<label><span>WLED1 (рама) режим</span><select name='w1_m'>"
        "<option value='0'%s>Вимкнено</option>"
        "<option value='1'%s>Статичний RGB</option>"
        "<option value='2'%s>Переливання (Rainbow)</option>"
        "<option value='3'%s>Новорічна гірлянда</option>"
        "<option value='4'%s>Дихання (Breathe)</option></select></label>"
        "<label><span>WLED1 діодів (1..120)</span><input name='w1_n' type='number' min='1' max='120' value='%u'></label>"
        "<label><span>WLED1 яскравість, %% (макс 50%%)</span><input name='w1_b' type='number' min='5' max='50' value='%u'></label>"
        "<label><span>WLED1 Static RGB</span><div style='display:flex;gap:6px'>"
        "<input name='rgb_r' type='number' min='0' max='255' value='%u' placeholder='R' style='width:33%%'>"
        "<input name='rgb_g' type='number' min='0' max='255' value='%u' placeholder='G' style='width:33%%'>"
        "<input name='rgb_b' type='number' min='0' max='255' value='%u' placeholder='B' style='width:33%%'></div></label>",
        st.wled1_mode == 0 ? " selected" : "",
        st.wled1_mode == 1 ? " selected" : "",
        st.wled1_mode == 2 ? " selected" : "",
        st.wled1_mode == 3 ? " selected" : "",
        st.wled1_mode == 4 ? " selected" : "",
        (unsigned)st.wled1_count, (unsigned)st.wled1_bright,
        (unsigned)st.ws2812_r, (unsigned)st.ws2812_g, (unsigned)st.ws2812_b);
    httpd_resp_sendstr_chunk(req, b);

    snprintf(b, sizeof(b),
        "<label><span>WLED2 (задній) режим</span><select name='w2_m'>"
        "<option value='0'%s>Вимкнено</option>"
        "<option value='1'%s>Матриця 8x8 (Серце/Стоп/Пов.)</option>"
        "<option value='2'%s>Простий задній стоп</option></select></label>"
        "<label><span>WLED2 діодів (для простого стопу, 1..64)</span><input name='w2_n' type='number' min='1' max='64' value='%u'></label>"
        "<label><span>WLED2 яскравість, %% (макс 50%%)</span><input name='w2_b' type='number' min='5' max='50' value='%u'></label>"
        "<label><span>Матриця 8x8 розводка</span><select name='w2_z'>"
        "<option value='1'%s>Змійка (Zigzag)</option>"
        "<option value='0'%s>Рядкова (Progressive)</option></select></label>"
        "<label><span>Поміняти піни WLED1/WLED2</span><select name='w_sw'>"
        "<option value='0'%s>Стандарт (WLED1=GPIO11, WLED2=GPIO12)</option>"
        "<option value='1'%s>Навпаки (WLED1=GPIO12, WLED2=GPIO11)</option></select></label>",
        st.wled2_mode == 0 ? " selected" : "",
        st.wled2_mode == 1 ? " selected" : "",
        st.wled2_mode == 2 ? " selected" : "",
        (unsigned)st.wled2_count, (unsigned)st.wled2_bright,
        st.wled2_zigzag ? " selected" : "", !st.wled2_zigzag ? " selected" : "",
        !st.wled_swap ? " selected" : "", st.wled_swap ? " selected" : "");
    httpd_resp_sendstr_chunk(req, b);

    snprintf(b, sizeof(b),
        "<h2>PAS (3-провідний Hall-effect)</h2>"
        "<label><span>Магнітів на диску (4..36)</span><input name='pas_mag' type='number' min='4' max='36' value='%u'></label>"
        "<label><span>Детектор напряму (FWD/REV)</span><select name='pas_de'>"
        "<option value='1'%s>Увімкнено</option><option value='0'%s>Вимкнено</option></select></label>"
        "<label><span>Інверсія напряму</span><select name='pas_inv'>"
        "<option value='0'%s>FWD &gt; REV (типовий)</option><option value='1'%s>FWD &lt; REV (інверт.)</option></select></label>"
        "<label><span>Поріг FWD, Duty_H %%</span><input name='pas_fwd' type='number' step='0.5' min='30' max='90' value='%.1f'></label>"
        "<label><span>Поріг REV, Duty_H %%</span><input name='pas_rev' type='number' step='0.5' min='10' max='70' value='%.1f'></label>"
        "<label><span>Підтвердження FWD, імп. (1..5)</span><input name='pas_cfm' type='number' min='1' max='5' value='%u'></label>",
        (unsigned)st.pas_magnets,
        st.pas_dir_en ? " selected" : "", !st.pas_dir_en ? " selected" : "",
        !st.pas_dir_invert ? " selected" : "", st.pas_dir_invert ? " selected" : "",
        st.pas_duty_fwd_x2 * 0.5f, st.pas_duty_rev_x2 * 0.5f,
        (unsigned)st.pas_dir_confirm);
    httpd_resp_sendstr_chunk(req, b);

    // ── режими їзди (N,1..5) ──
    httpd_resp_sendstr_chunk(req,
        "<h2>Режими</h2><div class='table-wrap'>"
        "<table class='modes'><tr><th></th><th>струм</th><th>duty</th>"
        "<th>erpm ліміт</th><th>км/год</th><th>FW А</th><th>FW duty</th></tr>");
    static const char *MODE_NAME[RIDE_MODE_COUNT] = { "N", "1", "2", "3", "4", "5" };
    for (uint8_t i = 0; i < RIDE_MODE_COUNT; i++) {
        RideModeConfig m = EbikeData::instance().getModeConfig(i);
        snprintf(b, sizeof(b),
            "<tr><td>%s</td>"
            "<td><input name='m%us' type='number' step='any' value='%.2f'></td>"
            "<td><input name='m%ud' type='number' step='any' value='%.3f'></td>"
            "<td><input name='m%ue' type='number' step='any' value='%.0f'></td>"
            "<td><input name='m%uv' type='number' step='any' value='%.0f'></td>"
            "<td><input name='m%ufw' type='number' step='any' value='%.1f'></td>"
            "<td><input name='m%ufd' type='number' step='any' value='%.2f'></td></tr>",
            MODE_NAME[i],
            (unsigned)i, m.current_scale,
            (unsigned)i, m.max_duty,
            (unsigned)i, m.erpm_limit,
            (unsigned)i, m.max_speed,
            (unsigned)i, m.fw_current,
            (unsigned)i, m.fw_duty_start);
        httpd_resp_sendstr_chunk(req, b);
    }
    httpd_resp_sendstr_chunk(req,
        "</table></div><p class='warn'>струм/duty: 0..1. erpm ліміт 0 = без ліміту. "
        "FW: струм ослаблення поля (А) та поріг duty (0..1, реком. 0.85-0.94). "
        "FW діє тільки якщо струм > 0. N — нейтраль (струм 0).</p>");

    snprintf(b, sizeof(b),
        "<h2>Точка доступу (AP)</h2>"
        "<label><span>SSID</span><input name='ssid' value='%s' maxlength='32'></label>"
        "<label><span>Пароль (>=8)</span><input name='pass' value='%s' maxlength='63'></label>"
        "<p class='sz'>Рекомендовано змінити на власні для більшої безпеки.</p>"
        "<h2>Домашній Wi-Fi (STA / Dev)</h2>"
        "<label><span>STA SSID</span><input name='sta_ssid' value='%s' maxlength='32' placeholder='Назва роутера'></label>"
        "<label><span>STA Пароль</span><input name='sta_pass' value='%s' maxlength='63' placeholder='Пароль Wi-Fi'></label>"
        "<p class='warn'>Нові SSID/пароль почнуть діяти при наступному вмиканні AP або Wi-Fi STA (Dev-меню). ⚠ Wi-Fi STA — Dev-режим: використання під час руху на власний страх і ризик.</p>"
        "<button class='pri' name='act' value='save'>Зберегти</button>"
        "<button class='pri' name='act' value='saveoff'>Зберегти та вимкнути портал</button>"
        "</form>",
        s_ssid, s_pass, s_sta_ssid, s_sta_pass);
    httpd_resp_sendstr_chunk(req, b);

    snprintf(b, sizeof(b),
        "<h2>Дії</h2>"
        "<form id='actf' method='POST' action='/act'>"
        "<input type='hidden' id='web_utc' name='utc' value=''>"
        "<button class='sec' name='do' value='head'>Фара: %s</button>"
        "<button class='sec' name='do' value='trip'>Скинути trip</button>"
        "<button class='sec' name='do' value='gpssync'>Синхронізувати RTC з GPS</button>"
        "<button class='sec' name='do' value='websync' onclick=\"var d=new Date(),p=function(n){return n<10?'0'+n:n;};"
        "document.getElementById('web_utc').value=d.getUTCFullYear()+'-'+p(d.getUTCMonth()+1)+'-'+p(d.getUTCDate())+"
        "' '+p(d.getUTCHours())+':'+p(d.getUTCMinutes())+':'+p(d.getUTCSeconds());\">Синхронізувати RTC з браузера</button>"
        "<button class='sec' name='do' value='bind'>VESC bind</button>"
        "</form></body></html>",
        headlight_is_on() ? "ВИМКНУТИ" : "УВІМКНУТИ");
    httpd_resp_sendstr_chunk(req, b);

    httpd_resp_sendstr_chunk(req, NULL);   // кінець відповіді
    return ESP_OK;
}

static esp_err_t root_get(httpd_req_t *req) { return send_page(req, NULL); }

static int read_body(httpd_req_t *req, char *buf, size_t sz)
{
    int total = req->content_len;
    if (total <= 0 || (size_t)total >= sz) {
        ESP_LOGE(TAG, "тіло форми не влізло: content_len=%d, буфер=%u", total, (unsigned)sz);
        return -1;
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r <= 0) return -1;
        got += r;
    }
    buf[got] = 0;
    return got;
}

// POST /save — застосувати налаштування (+ опційно погасити портал)
static esp_err_t save_post(httpd_req_t *req)
{
    char body[1280];   // 6 режимів x 4 поля + базові + креденшели
    if (read_body(req, body, sizeof(body)) < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad form");
        return ESP_FAIL;
    }

    EbikeData    &d  = EbikeData::instance();
    EbikeSettings st = d.getSettings();

    d.setWheelDiameter((uint16_t)form_int(body, "wheel", st.wheel_diam_mm));
    d.setMotorPoles((uint8_t)form_int(body, "poles", st.motor_poles));
    d.setBatterySpec((uint8_t)form_int(body, "cells", st.battery_cells),
                     form_float(body, "vmin", st.battery_min_v),
                     form_float(body, "vmax", st.battery_max_v));
    d.setSpeedometerMode((uint8_t)form_int(body, "spd", st.speedometer_mode));
    int env_src = form_int(body, "env", st.env_source);
    if (env_src < 0 || env_src > EBT_ENV_SRC_MEAN) env_src = st.env_source;
    d.setEnvSource((uint8_t)env_src);

    // DST — тепер select 0/1/2 (був чекбокс). select шлеться завжди, тож
    // «ключа нема» більше не означає «вимкнено» — дефолт беремо з поточного стану.
    int dst_mode = form_int(body, "dst", st.tz_dst_mode);
    if (dst_mode < 0 || dst_mode > 2) dst_mode = st.tz_dst_mode;
    d.setTimezone((int16_t)form_int(body, "tz", st.tz_offset_min), (uint8_t)dst_mode);
    d.setScreensaverTimeout((uint8_t)form_int(body, "ss", st.screensaver_timeout_min));

    uint8_t rgb_r = (uint8_t)form_int(body, "rgb_r", st.ws2812_r);
    uint8_t rgb_g = (uint8_t)form_int(body, "rgb_g", st.ws2812_g);
    uint8_t rgb_b = (uint8_t)form_int(body, "rgb_b", st.ws2812_b);
    d.setWs2812Color(rgb_r, rgb_g, rgb_b);
    ws2812_set_color(rgb_r, rgb_g, rgb_b);

    uint8_t w1_m = (uint8_t)form_int(body, "w1_m", st.wled1_mode);
    uint8_t w1_n = (uint8_t)form_int(body, "w1_n", st.wled1_count);
    uint8_t w1_b = (uint8_t)form_int(body, "w1_b", st.wled1_bright);
    uint8_t w2_m = (uint8_t)form_int(body, "w2_m", st.wled2_mode);
    uint8_t w2_n = (uint8_t)form_int(body, "w2_n", st.wled2_count);
    uint8_t w2_b = (uint8_t)form_int(body, "w2_b", st.wled2_bright);
    uint8_t w2_z = (uint8_t)form_int(body, "w2_z", st.wled2_zigzag);
    uint8_t w_sw = (uint8_t)form_int(body, "w_sw", st.wled_swap);
    d.setWledConfig(w1_m, w1_n, w1_b, w2_m, w2_n, w2_b, w2_z, w_sw);
    {
        EbikeSettings nst = d.getSettings();
        ws2812_cfg_t wcfg = {
            .wled1_mode   = nst.wled1_mode,
            .wled1_count  = nst.wled1_count,
            .wled1_bright = nst.wled1_bright,
            .wled2_mode   = nst.wled2_mode,
            .wled2_count  = nst.wled2_count,
            .wled2_bright = nst.wled2_bright,
            .wled2_zigzag = nst.wled2_zigzag,
            .wled_swap    = nst.wled_swap,
        };
        ws2812_set_config(&wcfg);
    }

    d.setPasDirConfig(
        (uint8_t)form_int(body, "pas_mag", st.pas_magnets),
        (uint8_t)form_int(body, "pas_de",  st.pas_dir_en),
        (uint8_t)form_int(body, "pas_inv", st.pas_dir_invert),
        form_float(body, "pas_fwd", st.pas_duty_fwd_x2 * 0.5f),
        form_float(body, "pas_rev", st.pas_duty_rev_x2 * 0.5f),
        (uint8_t)form_int(body, "pas_cfm", st.pas_dir_confirm)
    );

    // режими: m0s/m0d/m0e/m0v ... m5v
    for (uint8_t i = 0; i < RIDE_MODE_COUNT; i++) {
        RideModeConfig m = d.getModeConfig(i);
        char k[8];
        snprintf(k, sizeof(k), "m%us", (unsigned)i); m.current_scale = form_float(body, k, m.current_scale);
        snprintf(k, sizeof(k), "m%ud", (unsigned)i); m.max_duty      = form_float(body, k, m.max_duty);
        snprintf(k, sizeof(k), "m%ue", (unsigned)i); m.erpm_limit    = form_float(body, k, m.erpm_limit);
        snprintf(k, sizeof(k), "m%uv", (unsigned)i); m.max_speed     = form_float(body, k, m.max_speed);
        snprintf(k, sizeof(k), "m%ufw", (unsigned)i); m.fw_current   = form_float(body, k, m.fw_current);
        snprintf(k, sizeof(k), "m%ufd", (unsigned)i); m.fw_duty_start = form_float(body, k, m.fw_duty_start);
        d.setModeConfig(i, m);   // клампи всередині
    }

    d.saveSettings();   // один запис у NVS на всі зміни

    // Синхронізуємо вибір джерела ENV та спідометра з дисплеєм (CAN) та застосунком (BLE)
    {
        uint8_t can_pkt[8];
        ebt_settings_wr_t sw = { EBT_SET_ENV_SRC, (uint32_t)env_src };
        ebt_settings_wr_pack(can_pkt, &sw);
        can_send_std(EBT_ID_SETTINGS_WR, can_pkt);
        ebt_settings_wr_t sw_spd = { EBT_SET_SPEED_SRC, (uint32_t)d.getSettings().speedometer_mode };
        ebt_settings_wr_pack(can_pkt, &sw_spd);
        can_send_std(EBT_ID_SETTINGS_WR, can_pkt);
        ble_server_notify_settings();
    }

    char ssid[33] = {}, pass[65] = {};
    form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "pass", pass, sizeof(pass));
    creds_save(ssid, pass);

    char sta_ssid[33] = {}, sta_pass[65] = {};
    bool has_sta_ssid = form_get(body, "sta_ssid", sta_ssid, sizeof(sta_ssid));
    bool has_sta_pass = form_get(body, "sta_pass", sta_pass, sizeof(sta_pass));
    if (has_sta_ssid || has_sta_pass) {
        wifi_sta_set_creds(has_sta_ssid ? sta_ssid : NULL, has_sta_pass ? sta_pass : NULL);
    }

    char act[16] = {};
    form_get(body, "act", act, sizeof(act));
    bool close_portal = (strcmp(act, "saveoff") == 0);

    ESP_LOGI(TAG, "налаштування збережено%s", close_portal ? " + гасимо портал" : "");

    if (close_portal) {
        // Спершу віддаємо сторінку, і лише потім гасимо радіо — інакше клієнт
        // не встигне отримати відповідь. Саме гасіння — асинхронне.
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_sendstr(req,
            "<!DOCTYPE html><html><head><meta charset='utf-8'><style>"
            "body{background:#111;color:#eee;font-family:system-ui,sans-serif;padding:24px;text-align:center}"
            "h1{color:#7BD88F;font-size:19px}p{color:#aaa}</style></head><body>"
            "<h1>Збережено</h1><p>Портал вимикається. Дашборд синхронізується сам.</p>"
            "</body></html>");
        portal_request_stop();
        return ESP_OK;
    }
    return send_page(req, "Налаштування збережено.");
}

// POST /act — фара / скидання trip
static esp_err_t vesc_page_get(httpd_req_t *req);

static void vesc_send_hex_chunks(httpd_req_t *req, const uint8_t *buf, int len)
{
    char line[80];
    for (int r = 0; r < len; r += 16) {
        int p = snprintf(line, sizeof(line), "%04X: ", r);
        for (int c = 0; c < 16 && r + c < len; c++) {
            p += snprintf(line + p, sizeof(line) - p, "%02X ", buf[r + c]);
        }
        line[p++] = '\n';
        line[p] = '\0';
        httpd_resp_sendstr_chunk(req, line);
    }
}

static void vesc_send_dump_text_chunks(httpd_req_t *req)
{
    const vesc_bind_report_t *rep = vesc_id_get_report();
    const vesc_id_t *id = vesc_id_get();
    const vesc_id_t *st = vesc_id_get_stored();
    const vesc_mcconf_t *mc = vesc_mcconf_get_live();
    char hdr[512];

    char uuid_hex[40] = "none";
    const vesc_id_t *u = id->valid ? id : (st->valid ? st : NULL);
    if (u) {
        int p = 0;
        for (int i = 0; i < 12; i++) {
            p += snprintf(uuid_hex + p, sizeof(uuid_hex) - p, "%02X%s", u->uuid[i], (i == 11) ? "" : ":");
        }
    }

    snprintf(hdr, sizeof(hdr),
        "# ebiketerm VESC diagnostic report\n"
        "build=%s\n"
        "status=%s\n"
        "can_online=%d fw_ok=%d mcconf_rx=%d crc_ok=%d sig_ok=%d\n"
        "attempts_fw=%u attempts_mc=%u\n"
        "nvs_saved_id=%d nvs_saved_lim=%d\n"
        "fw=%u.%02u hw=%s uuid=%s\n"
        "rx_len=%u crc_rx=0x%04X crc_calc=0x%04X sig=0x%08X\n"
        "unknown_cmd=%u unknown_len=%u\n",
        EBT_BUILD_STR,
        vesc_bind_status_str(rep->status),
        (int)rep->can_online, (int)rep->fw_ok, (int)rep->mcconf_rx, (int)rep->crc_ok, (int)rep->sig_ok,
        (unsigned)rep->attempts_fw, (unsigned)rep->attempts_mc,
        (int)rep->nvs_saved_id, (int)rep->nvs_saved_lim,
        u ? (unsigned)u->fw_major : 0u, u ? (unsigned)u->fw_minor : 0u,
        (u && u->hw_name[0]) ? u->hw_name : "unknown", uuid_hex,
        (unsigned)rep->rx_len, (unsigned)rep->crc_rx, (unsigned)rep->crc_calc, (unsigned)rep->sig,
        (unsigned)rep->unknown_cmd, (unsigned)rep->unknown_len);
    httpd_resp_sendstr_chunk(req, hdr);

    if (mc && mc->valid) {
        snprintf(hdr, sizeof(hdr),
            "limits_valid=1 motor_max=%.1fA motor_min=%.1fA abs=%.1fA batt_max=%.1fA batt_min=%.1fA "
            "erpm_max=%.0f duty_max=%.3f vin=%.1f..%.1fV cut=%.1f..%.1fV fw=%.1fA@%.2f\n",
            mc->current_max, mc->current_min, mc->abs_current_max, mc->in_current_max, mc->in_current_min,
            mc->max_erpm, mc->max_duty, mc->min_vin, mc->max_vin, mc->batt_cut_start, mc->batt_cut_end,
            mc->fw_current_max, mc->fw_duty_start);
        httpd_resp_sendstr_chunk(req, hdr);
    }

    const uint8_t *fw_buf = NULL;
    int fw_len = vesc_id_get_fw_raw(&fw_buf);
    if (fw_buf && fw_len > 0) {
        snprintf(hdr, sizeof(hdr), "\n[COMM_FW_VERSION len=%d]\n", fw_len);
        httpd_resp_sendstr_chunk(req, hdr);
        vesc_send_hex_chunks(req, fw_buf, fw_len);
    }

    const uint8_t *mc_buf = NULL;
    int mc_len = vesc_id_get_mcconf_raw(&mc_buf);
    if (mc_buf && mc_len > 0) {
        snprintf(hdr, sizeof(hdr), "\n[COMM_GET_MCCONF len=%d (incl. cmd byte 0x%02X)]\n", mc_len, mc_buf[0]);
        httpd_resp_sendstr_chunk(req, hdr);
        vesc_send_hex_chunks(req, mc_buf, mc_len);
    } else {
        httpd_resp_sendstr_chunk(req, "\n[COMM_GET_MCCONF: empty — no packet received]\n");
    }
}

static esp_err_t api_vesc_dump_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"vesc_diag_report.txt\"");
    httpd_resp_set_hdr(req, "Connection", "close");
    vesc_send_dump_text_chunks(req);
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t vesc_page_get(httpd_req_t *req)
{
    const vesc_bind_report_t *rep = vesc_id_get_report();
    const vesc_id_t *id = vesc_id_get();
    const vesc_id_t *st = vesc_id_get_stored();
    const vesc_mcconf_t *mc = vesc_mcconf_get_live();
    if (!mc->valid) mc = vesc_mcconf_get();

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);

    char b[1280];
    const char *banner_cls = "warn";
    const char *banner_txt = "Ще не запускався VESC Bind у цій сесії. Натисни кнопку нижче.";
    const char *hint = "";
    switch (rep->status) {
        case VESC_BIND_OK:
            banner_cls = "ok";
            banner_txt = "VESC Bind: OK — контролер розпізнано, ліміти розібрано й збережено в NVS.";
            break;
        case VESC_BIND_OFFLINE:
            banner_cls = "bad";
            banner_txt = "ПОМИЛКА: VESC не на зв'язку по CAN (немає heartbeat).";
            hint = "Перевір: живлення VESC, 500 кбіт/с, CAN_H/CAN_L, термінацію 120 Ом (Lower + VESC), VESC_NODE_ID.";
            break;
        case VESC_BIND_NO_FW_RESP:
            banner_cls = "bad";
            banner_txt = "ПОМИЛКА: VESC шле heartbeat, але не відповів на COMM_FW_VERSION.";
            hint = "Перевір VESC_OWN_CAN_ID (чи не збігається з ID VESC) і чи ввімкнені CAN status/commands у VESC Tool.";
            break;
        case VESC_BIND_MCCONF_TIMEOUT:
            banner_cls = "bad";
            banner_txt = "ПОМИЛКА: FW отримано, але COMM_GET_MCCONF не прийшов (таймаут).";
            hint = "Перевір стабільність CAN-шини (перешкоди/швидкість/довжина) і повтори Bind.";
            break;
        case VESC_BIND_MCCONF_CRC:
            banner_cls = "bad";
            banner_txt = "ПОМИЛКА: COMM_GET_MCCONF прийшов, але CRC не зійшовся.";
            hint = "Можлива втрата кадрів на шині. Нижче збережено останній сирий HEX-дамп пакета.";
            break;
        case VESC_BIND_UNKNOWN_SIG:
            banner_cls = "bad";
            banner_txt = "УВАГА: пакет mcconf отримано цілим (CRC OK), але сигнатура прошивки VESC НЕВІДОМА.";
            hint = "Запис COMM_SET_MCCONF / FW заблоковано для безпеки. Скопіюй HEX-дамп нижче й прикріпи до GitHub Issue.";
            break;
        case VESC_BIND_MCCONF_TOO_LARGE:
            banner_cls = "bad";
            banner_txt = "ПОМИЛКА: відповідь COMM_GET_MCCONF більша за буфер прийому (1024 Б).";
            hint = "Збережено початок пакета для діагностики (сигнатура в перших байтах).";
            break;
        case VESC_BIND_NVS_FAIL:
            banner_cls = "bad";
            banner_txt = "ПОМИЛКА: не вдалося записати дані VESC у NVS.";
            break;
        default:
            break;
    }

    snprintf(b, sizeof(b),
        "<h1>Діагностика VESC</h1>"
        "<div class='%s'><b>%s</b>%s%s%s</div>"
        "<h2>Стан кроків (статус: %s)</h2><table>"
        "<tr><td class='k'>1. CAN heartbeat</td><td>%s</td></tr>"
        "<tr><td class='k'>2. COMM_FW_VERSION</td><td>%s (спроб: %u)</td></tr>"
        "<tr><td class='k'>3. COMM_GET_MCCONF</td><td>%s (len=%u, спроб: %u)</td></tr>"
        "<tr><td class='k'>4. CRC16</td><td>%s (rx=0x%04X / calc=0x%04X)</td></tr>"
        "<tr><td class='k'>5. Signature</td><td>%s (0x%08X)</td></tr>"
        "<tr><td class='k'>6. NVS</td><td>ID=%s · Ліміти=%s</td></tr>"
        "</table>",
        banner_cls, banner_txt, hint[0] ? "<br><small>" : "", hint, hint[0] ? "</small>" : "",
        vesc_bind_status_str(rep->status),
        vesc_online() ? "ONLINE" : (rep->can_online ? "був OK" : "OFFLINE"),
        rep->fw_ok ? "OK" : (id->valid ? "OK (з опитування)" : "—"), (unsigned)rep->attempts_fw,
        rep->mcconf_rx ? "отримано" : "—", (unsigned)rep->rx_len, (unsigned)rep->attempts_mc,
        rep->mcconf_rx ? (rep->crc_ok ? "OK" : "MISMATCH") : "—",
        (unsigned)rep->crc_rx, (unsigned)rep->crc_calc,
        rep->sig ? (rep->sig_ok ? "відома" : "НЕВІДОМА") : "—", (unsigned)rep->sig,
        rep->nvs_saved_id ? "OK" : (st->valid ? "стара" : "—"),
        rep->nvs_saved_lim ? "OK" : (mc->valid ? "старі" : "—"));
    httpd_resp_sendstr_chunk(req, b);

    const vesc_id_t *u = id->valid ? id : (st->valid ? st : NULL);
    if (u) {
        char uuid_hex[40] = {};
        int p = 0;
        for (int i = 0; i < 12; i++) {
            p += snprintf(uuid_hex + p, sizeof(uuid_hex) - p, "%02X%s", u->uuid[i], (i == 11) ? "" : ":");
        }
        snprintf(b, sizeof(b),
            "<h2>Контролер VESC</h2><table>"
            "<tr><td class='k'>Прошивка (FW)</td><td>%u.%02u</td></tr>"
            "<tr><td class='k'>Залізо (HW)</td><td>%s</td></tr>"
            "<tr><td class='k'>UUID</td><td>%s</td></tr></table>",
            (unsigned)u->fw_major, (unsigned)u->fw_minor,
            u->hw_name[0] ? u->hw_name : "—", uuid_hex);
        httpd_resp_sendstr_chunk(req, b);
    }

    if (mc && mc->valid) {
        snprintf(b, sizeof(b),
            "<h2>Зчитані ліміти (sig 0x%08X)</h2><table>"
            "<tr><td class='k'>Мотор (тяга / гальмо)</td><td>%.1f A / %.1f A (abs %.1f A)</td></tr>"
            "<tr><td class='k'>Батарея (розряд / рекуп.)</td><td>%.1f A / %.1f A</td></tr>"
            "<tr><td class='k'>ERPM / Max duty</td><td>%.0f / %.3f</td></tr>"
            "<tr><td class='k'>Напруга / відсічка</td><td>%.1f–%.1f V (cut %.1f–%.1f V)</td></tr>"
            "<tr><td class='k'>Field Weakening</td><td>%.1f A @ %.2f duty</td></tr></table>",
            (unsigned)mc->signature,
            mc->current_max, mc->current_min, mc->abs_current_max,
            mc->in_current_max, mc->in_current_min,
            mc->max_erpm, mc->max_duty,
            mc->min_vin, mc->max_vin, mc->batt_cut_start, mc->batt_cut_end,
            mc->fw_current_max, mc->fw_duty_start);
        httpd_resp_sendstr_chunk(req, b);
    }

    httpd_resp_sendstr_chunk(req,
        "<h2>Дії</h2>"
        "<form method='POST' action='/act'><button class='pri' name='do' value='bind'>Запустити VESC Bind</button></form>"
        "<button class='sec' type='button' onclick=\"navigator.clipboard.writeText(document.getElementById('vdump').textContent).then(function(){alert('Скопійовано!');});\">Копіювати звіт + HEX</button>"
        "<a class='btn sec' href='/api/vesc/dump.txt'>Завантажити vesc_diag_report.txt</a>"
        "<a class='btn sec' href='/'>← Назад на головну</a>"
        "<h2>Сирий звіт + HEX-дамп</h2>"
        "<pre id='vdump' style='background:#0b0b0b;border:1px solid #2a2a2a;border-radius:6px;padding:10px;font-size:11px;overflow-x:auto;color:#bfe'>");
    vesc_send_dump_text_chunks(req);
    httpd_resp_sendstr_chunk(req, "</pre></body></html>");
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t act_post(httpd_req_t *req)
{
    char body[128];
    if (read_body(req, body, sizeof(body)) < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad form");
        return ESP_FAIL;
    }
    char what[16] = {};
    form_get(body, "do", what, sizeof(what));

    if (strcmp(what, "head") == 0) {
        headlight_set(!headlight_is_on());
        ESP_LOGI(TAG, "фара -> %s", headlight_is_on() ? "ON" : "OFF");
        return send_page(req, headlight_is_on() ? "Фара увімкнена." : "Фара вимкнена.");
    }
    if (strcmp(what, "trip") == 0) {
        EbikeData::instance().resetTrip();
        ESP_LOGI(TAG, "trip скинуто");
        return send_page(req, "Trip скинуто.");
    }
    if (strcmp(what, "bind") == 0) {
        ESP_LOGI(TAG, "VESC bind started via web portal");
        vesc_id_bind_sync(5000);
        return vesc_page_get(req);
    }
    if (strcmp(what, "gpssync") == 0) {
        RtcTime utc = {}; bool fix = false;
        if (!gps_get_datetime(&utc, &fix) || !fix) {
            ESP_LOGW(TAG, "GPS-синхронізація: fix=%d — відмова", (int)fix);
            return send_page(req, "GPS без fix — синхронізація неможлива.", true);
        }
        // У RTC пишемо ЧИСТИЙ UTC. Жодних зсувів: пояс і DST накладаються
        // тільки на показ (dashboard_tx), інакше зсув застосувався б двічі.
        if (!rtc_set(&utc)) {
            ESP_LOGE(TAG, "GPS-синхронізація: rtc_set не вдався");
            return send_page(req, "RTC не відповідає — час не записано.", true);
        }
        char msg[96];
        snprintf(msg, sizeof(msg), "RTC синхронізовано з GPS (UTC %02u:%02u:%02u %02u.%02u.20%02u).",
                 utc.hour, utc.min, utc.sec, utc.date, utc.month, utc.year);
        ESP_LOGI(TAG, "RTC <- GPS: UTC %02u:%02u:%02u", utc.hour, utc.min, utc.sec);
        return send_page(req, msg);
    }
    if (strcmp(what, "websync") == 0) {
        char ustr[32] = {};
        int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0;
        if (!form_get(body, "utc", ustr, sizeof(ustr)) ||
            sscanf(ustr, "%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6 ||
            Y < 2000 || Y > 2099 || M < 1 || M > 12 || D < 1 || D > 31 ||
            h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) {
            return send_page(req, "Невірний формат UTC часу з браузера.", true);
        }
        RtcTime utc = {};
        utc.year  = (uint8_t)(Y - 2000);
        utc.month = (uint8_t)M;
        utc.date  = (uint8_t)D;
        utc.hour  = (uint8_t)h;
        utc.min   = (uint8_t)m;
        utc.sec   = (uint8_t)s;
        utc.dow   = rtc_dow_from_date(Y, M, D);
        if (!rtc_set(&utc)) {
            return send_page(req, "RTC не відповідає — час не записано.", true);
        }
        char msg[96];
        snprintf(msg, sizeof(msg), "RTC синхронізовано з браузера (UTC %02u:%02u:%02u %02u.%02u.20%02u).",
                 utc.hour, utc.min, utc.sec, utc.date, utc.month, utc.year);
        ESP_LOGI(TAG, "RTC <- Web: UTC 20%02u-%02u-%02u %02u:%02u:%02u",
                 utc.year, utc.month, utc.date, utc.hour, utc.min, utc.sec);
        return send_page(req, msg);
    }
    return send_page(req, NULL);
}

// ── Captive DNS ───────────────────────────────────────────────────────────────
// Відповідає на БУДЬ-який A-запит адресою 192.168.4.1. Телефон, підключившись до
// AP, сам стукає у свій "connectivity check" домен, отримує нашу IP, бачить не той
// контент, який очікував, — і показує банер "увійти в мережу" зі сторінкою порталу.
static void dns_task(void *arg)
{
    uint8_t buf[512];
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) { ESP_LOGE(TAG, "DNS: socket() не вдався"); s_dns_task = NULL; vTaskDelete(NULL); }

    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port   = htons(53);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&a, sizeof(a)) < 0) {
        ESP_LOGE(TAG, "DNS: bind(53) не вдався");
        close(sock); s_dns_task = NULL; vTaskDelete(NULL);
    }

    // 1 с таймаут, щоб задача могла коректно померти після portal_stop
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    while (portal_is_up()) {
        struct sockaddr_in from = {};
        socklen_t flen = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (n < 12) continue;               // не схоже на DNS-запит

        // Відповідь = запит + прапорці
        buf[2] |= 0x80;                     // QR = response
        buf[3] |= 0x80;                     // recursion available

        // Визначаємо тип запиту (QTYPE)
        int idx = 12;
        while (idx < n && buf[idx] != 0) {
            idx += 1 + buf[idx];
        }
        idx++;                              // кінець імені (0x00)

        uint16_t qtype = 0;
        if (idx + 2 <= n) {
            qtype = ((uint16_t)buf[idx] << 8) | buf[idx + 1];
        }

        if (qtype == 28) {                  // AAAA (IPv6)
            // Повертаємо NOERROR, але 0 відповідей — тоді ОС клієнта відразу робить фалбек на IPv4 A
            buf[7] = 0;                     // ANCOUNT = 0
            sendto(sock, buf, n, 0, (struct sockaddr *)&from, flen);
            continue;
        }

        // Для запитів типу A (IPv4) повертаємо 192.168.4.1
        buf[7]  = 1;                        // ANCOUNT = 1
        if (n + 16 > (int)sizeof(buf)) continue;

        uint8_t *p = buf + n;
        *p++ = 0xC0; *p++ = 0x0C;           // покажчик на ім'я із запиту
        *p++ = 0x00; *p++ = 0x01;           // TYPE  A
        *p++ = 0x00; *p++ = 0x01;           // CLASS IN
        *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 60;   // TTL 60 c
        *p++ = 0x00; *p++ = 0x04;           // RDLENGTH 4
        *p++ = 192; *p++ = 168; *p++ = 4; *p++ = 1;

        sendto(sock, buf, p - buf, 0, (struct sockaddr *)&from, flen);
    }

    close(sock);
    ESP_LOGI(TAG, "DNS зупинено");
    s_dns_task = NULL;
    vTaskDelete(NULL);
}

// ─────────────────────────────────────────────────────────────────────────────
// Логи на SD: список (/logs) і завантаження (/dl?f=ІМ'Я).
//
// Поки портал живий, логування на паузі (sd_log_pause у portal_start), тож на
// карті НЕМА відкритого на запис файлу — усі файли цілі й віддаються як є.
// ─────────────────────────────────────────────────────────────────────────────
#define SD_DIR        "/sdcard"
#define LOGS_MAX      200        // стеля списку (щоб не з'їсти купу на іменах)
#define LOG_NAME_MAX  40         // "YYYYMMDD_HHMMSS.csv" = 19 символів, запас є
#define DL_CHUNK      2048       // читаємо/віддаємо файл шматками, не в RAM цілком

static bool has_csv_ext(const char *n, size_t len)
{
    return len >= 4 && strcasecmp(n + len - 4, ".csv") == 0;
}

// Ім'я з ?f= : лише [A-Za-z0-9._-] і обов'язково .csv або .png на кінці. Ані '/', ані '\',
// ані ".." сюди не проходять — шлях складаємо самі з SD_DIR + перевірене ім'я.
static bool has_png_ext(const char *n, size_t len)
{
    return len >= 4 && strcasecmp(n + len - 4, ".png") == 0;
}

static bool dl_name_ok(const char *n)
{
    size_t len = strlen(n);
    if (len == 0 || len >= LOG_NAME_MAX) return false;
    for (size_t i = 0; i < len; i++) {
        char c = n[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
    }
    if (strstr(n, "..")) return false;
    return has_csv_ext(n, len) || has_png_ext(n, len);
}

// Спадно за хронологією: датовані (YYYYMMDD_* / bb_YYYYMMDD_*) завжди вище за бездатні log_*.csv.
static int name_desc(const void *a, const void *b)
{
    return sd_log_name_cmp((const char *)b, (const char *)a);
}

static long file_size_bytes(const char *name)
{
    char path[sizeof(SD_DIR) + LOG_NAME_MAX + 1];
    snprintf(path, sizeof(path), SD_DIR "/%s", name);
    struct stat st;
    return (stat(path, &st) == 0) ? (long)st.st_size : -1;
}

static esp_err_t logs_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req, "<h1>Логи на SD</h1>");

    if (!sd_mounted()) {
        httpd_resp_sendstr_chunk(req,
            "<p class='warn'>SD-карта не змонтована.</p>"
            "<a class='btn' href='/'>Назад</a></body></html>");
        httpd_resp_sendstr_chunk(req, NULL);
        return ESP_OK;
    }

    // Збираємо ЛИШЕ імена (не HTML) — інакше не відсортувати «нові зверху».
    // Сама сторінка йде чанками, рядок за рядком.
    char (*names)[LOG_NAME_MAX] = (char (*)[LOG_NAME_MAX])malloc(LOGS_MAX * LOG_NAME_MAX);
    int n = 0, skipped = 0;
    if (names) {
        DIR *d = opendir(SD_DIR);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                size_t len = strlen(e->d_name);
                if (!has_csv_ext(e->d_name, len)) continue;
                if (len >= LOG_NAME_MAX) { skipped++; continue; }
                if (n < LOGS_MAX) {
                    strcpy(names[n++], e->d_name);
                } else {
                    // Тримаємо найновіші LOGS_MAX файлів навіть якщо на карті >200 старих логів
                    int min_i = 0;
                    for (int i = 1; i < n; i++) {
                        if (sd_log_name_cmp(names[i], names[min_i]) < 0) min_i = i;
                    }
                    if (sd_log_name_cmp(e->d_name, names[min_i]) > 0) {
                        strcpy(names[min_i], e->d_name);
                    }
                    skipped++;
                }
            }
            closedir(d);
        }
        qsort(names, n, LOG_NAME_MAX, name_desc);
    } else {
        ESP_LOGE(TAG, "нема купи під список логів");
    }

    char b[300];
    if (n == 0) {
        httpd_resp_sendstr_chunk(req, "<p class='warn'>Лог-файлів нема.</p>");
    } else {
        // Найсвіжіший — окремим помітним рядком (після сортування він перший).
        snprintf(b, sizeof(b),
            "<a class='btn pri' href='/dl?f=%s'>Останній лог: %s</a>"
            "<h2>Усі файли (%d)</h2><table class='logs'>",
            names[0], names[0], n);
        httpd_resp_sendstr_chunk(req, b);

        for (int i = 0; i < n; i++) {
            long sz = file_size_bytes(names[i]);
            snprintf(b, sizeof(b),
                "<tr><td><a href='/dl?f=%s'>%s</a></td>"
                "<td class='sz'>%ld КБ</td></tr>",
                names[i], names[i], (sz >= 0) ? (sz + 1023) / 1024 : 0L);
            httpd_resp_sendstr_chunk(req, b);
        }
        httpd_resp_sendstr_chunk(req, "</table>");
    }

    if (skipped > 0) {
        snprintf(b, sizeof(b), "<p class='warn'>Показано не всі: пропущено %d файл(ів) "
                               "(стеля списку %d).</p>", skipped, LOGS_MAX);
        httpd_resp_sendstr_chunk(req, b);
    }
    free(names);

    httpd_resp_sendstr_chunk(req,
        "<p class='warn'>Запис логу на паузі, поки портал увімкнено. "
        "Після вимкнення порталу почнеться новий файл.</p>"
        "<a class='btn' href='/'>Назад</a></body></html>");
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

// Проста текстова відповідь із кодом. НЕ через httpd_resp_send_err: на 404
// висить captive-редірект, і замість помилки клієнт отримав би 302 на портал.
static esp_err_t plain_status(httpd_req_t *req, const char *status, const char *msg)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, msg);
    return ESP_OK;
}

static esp_err_t dl_get(httpd_req_t *req)
{
    char q[96], name[LOG_NAME_MAX];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK ||
        httpd_query_key_value(q, "f", name, sizeof(name)) != ESP_OK ||
        !dl_name_ok(name)) {
        ESP_LOGW(TAG, "/dl: відхилено ім'я файлу");
        return plain_status(req, "400 Bad Request", "погане ім'я файлу");
    }

    char path[sizeof(SD_DIR) + LOG_NAME_MAX + 1];
    snprintf(path, sizeof(path), SD_DIR "/%s", name);

    FILE *f = fopen(path, "rb");
    if (!f) return plain_status(req, "404 Not Found", "файлу нема");

    char *buf = (char *)malloc(DL_CHUNK);
    if (!buf) { fclose(f); return plain_status(req, "500 Internal Server Error", "нема пам'яті"); }

    // cd має жити до кінця відповіді: httpd_resp_set_hdr зберігає ВКАЗІВНИК.
    char cd[LOG_NAME_MAX + 40];
    snprintf(cd, sizeof(cd), "attachment; filename=\"%s\"", name);
    httpd_resp_set_type(req, has_png_ext(name, strlen(name)) ? "image/png" : "text/csv; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition", cd);

    bool aborted = false;
    size_t r;
    while ((r = fread(buf, 1, DL_CHUNK, f)) > 0) {
        if (httpd_resp_send_chunk(req, buf, r) != ESP_OK) { aborted = true; break; }
    }
    fclose(f);
    free(buf);

    if (aborted) {                      // клієнт відвалився — просто рвемо з'єднання
        ESP_LOGW(TAG, "/dl: віддача %s обірвана", name);
        return ESP_FAIL;
    }
    httpd_resp_send_chunk(req, NULL, 0);
    ESP_LOGI(TAG, "/dl: віддано %s", name);
    return ESP_OK;
}

// ── Real-time Telemetry & Diagnostics API for Mobile App ─────────────────────
static esp_err_t api_live_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, no-store, must-revalidate");

    EbikeLive live = EbikeData::instance().getLiveData();
    EbikeStats stats = EbikeData::instance().getStats();
    SysMetrics sys = sys_metrics_get();

    float bme_temp = 0.0f, bme_press = 0.0f, bme_hum = 0.0f;
    uint8_t env_active = EBT_ENV_ACTIVE_NONE;
    bool bme_ok = EbikeData::instance().resolveEnvData(&bme_temp, &bme_press, &bme_hum, &env_active);

    float tl = 0.0f, pl = 0.0f, hl = 0.0f;
    bool lwr_ok = bme280_get_data(&tl, &pl, &hl);
    float td = 0.0f, pd = 0.0f, hd = 0.0f;
    bool disp_ok = EbikeData::instance().getDispEnv(&td, &pd, &hd);
    float lux = EbikeData::instance().getAmbientLux();
    bool lux_ok = (lux >= 0.0f);

    bmi160_data_t imu = {};
    bool imu_ok = bmi160_get_data(&imu);

    uint16_t thr_permille = lower_throttle_permille();
    uint16_t brk_permille = lower_brake_permille();
    int thr_raw = lower_throttle_read_raw();
    int brk_raw = lower_brake_read_raw();

    RtcTime rtc_u = {};
    bool rtc_ok = rtc_read(&rtc_u);
    char rtc_utc_s[32] = "", rtc_loc_s[32] = "";
    if (rtc_ok) {
        RtcTime rtc_l = rtc_u;
        rtc_add_minutes(&rtc_l, EbikeData::instance().effectiveTzOffsetMin(rtc_u));
        snprintf(rtc_utc_s, sizeof(rtc_utc_s), "20%02u-%02u-%02u %02u:%02u:%02u",
                 rtc_u.year, rtc_u.month, rtc_u.date, rtc_u.hour, rtc_u.min, rtc_u.sec);
        snprintf(rtc_loc_s, sizeof(rtc_loc_s), "20%02u-%02u-%02u %02u:%02u:%02u",
                 rtc_l.year, rtc_l.month, rtc_l.date, rtc_l.hour, rtc_l.min, rtc_l.sec);
    }

    char json[1664];
    snprintf(json, sizeof(json),
        "{\"speed\":%.1f,\"sensor_speed\":%.1f,\"voltage\":%.2f,\"current\":%.2f,\"power\":%.1f,"
        "\"erpm\":%.0f,\"rpm\":%.0f,\"duty\":%.3f,\"temp_fet\":%.1f,\"temp_mot\":%.1f,"
        "\"soc\":%d,\"trip_km\":%.2f,\"total_odo\":%.2f,\"trip_wh\":%.1f,\"wh_km\":%.1f,"
        "\"trip_min\":%u,\"mode\":%d,\"vesc_online\":%s,\"brake\":%s,"
        "\"thr_raw\":%d,\"thr_pct\":%.1f,\"brk_raw\":%d,\"brk_pct\":%.1f,"
        "\"light\":%s,\"high\":%s,\"stop\":%s,\"turn\":%d,\"fault\":%d,"
        "\"bme_temp\":%.1f,\"bme_press\":%.1f,\"bme_hum\":%.1f,"
        "\"env_valid\":%s,\"env_src_active\":%u,"
        "\"env_lwr\":{\"valid\":%s,\"t\":%.1f,\"p\":%.1f,\"h\":%.1f},"
        "\"env_disp\":{\"valid\":%s,\"t\":%.1f,\"p\":%.1f,\"h\":%.1f},"
        "\"lux_valid\":%s,\"lux\":%.1f,"
        "\"pas_active\":%s,\"pas_rpm\":%.1f,"
        "\"sd_ok\":%s,\"sd_err\":%d,\"sd_err_msg\":\"%s\","
        "\"rtc\":{\"ok\":%s,\"utc\":\"%s\",\"local\":\"%s\"},"
        "\"imu\":{\"ax\":%.2f,\"ay\":%.2f,\"az\":%.2f,\"gx\":%.1f,\"gy\":%.1f,\"gz\":%.1f},"
        "\"ts_ms\":%llu,"
        "\"sys\":{\"cpu\":%.1f,\"cpu0\":%.1f,\"cpu1\":%.1f,\"tasks\":%lu,"
        "\"heap\":%lu,\"heap_min\":%lu,\"heap_int\":%lu,\"heap_int_min\":%lu,"
        "\"psram\":%lu,\"psram_min\":%lu,\"sd_mb\":%.1f,"
        "\"can_tx_err\":%lu,\"can_rx_err\":%lu,\"can_bus_err\":%lu,\"uptime\":%lu,\"rst\":\"%s\","
        "\"disp_online\":%s,\"disp_up\":%lu,\"disp_rst\":\"%s\",\"disp_bl\":%u}}",
        live.speed_kmh, SpeedSensor::instance().getSpeedKmh(), live.voltage, live.current, live.power,
        live.erpm, live.rpm, live.duty, live.temp_mosfet, live.temp_motor,
        live.battery_percent, stats.trip_km, stats.total_odo_km, stats.trip_wh,
        (stats.trip_km > 0.05f) ? (float)(stats.trip_wh / stats.trip_km) : 0.0f,
        live.trip_min, live.current_mode, vesc_online() ? "true" : "false", stoplight_is_on() ? "true" : "false",
        thr_raw, (float)thr_permille / 10.0f, brk_raw, (float)brk_permille / 10.0f,
        headlight_is_on() ? "true" : "false", headlight_high_is_on() ? "true" : "false",
        stoplight_is_on() ? "true" : "false", turn_active(),
        (!vesc_online() ? 100 : (live.speed_fault ? 101 : (live.temp_mosfet > 85.0f ? 5 : (live.temp_motor > 85.0f ? 6 : (!sd_mounted() ? 102 : (sd_get_error_code() != SD_ERR_NONE ? 103 : 0)))))),
        bme_ok ? bme_temp : 0.0f, bme_ok ? bme_press : 0.0f, bme_ok ? bme_hum : 0.0f,
        bme_ok ? "true" : "false", (unsigned)env_active,
        lwr_ok ? "true" : "false", lwr_ok ? tl : 0.0f, lwr_ok ? pl : 0.0f, lwr_ok ? hl : 0.0f,
        disp_ok ? "true" : "false", disp_ok ? td : 0.0f, disp_ok ? pd : 0.0f, disp_ok ? hd : 0.0f,
        lux_ok ? "true" : "false", lux_ok ? lux : -1.0f,
        live.pas_active ? "true" : "false", live.pas_cadence_rpm,
        sd_mounted() ? "true" : "false", (int)sd_get_error_code(), sd_get_error_str(),
        rtc_ok ? "true" : "false", rtc_utc_s, rtc_loc_s,
        imu_ok ? imu.ax : 0.0f, imu_ok ? imu.ay : 0.0f, imu_ok ? imu.az : 0.0f,
        imu_ok ? imu.gx : 0.0f, imu_ok ? imu.gy : 0.0f, imu_ok ? imu.gz : 0.0f,
        (unsigned long long)(esp_timer_get_time() / 1000ULL),
        sys.cpu_pct, sys.cpu0_pct, sys.cpu1_pct, (unsigned long)sys.task_count,
        (unsigned long)sys.heap_free, (unsigned long)sys.heap_min,
        (unsigned long)sys.heap_int, (unsigned long)sys.heap_int_min,
        (unsigned long)sys.psram_free, (unsigned long)sys.psram_min,
        sys.sd_free_mb,
        (unsigned long)sys.can_tx_err, (unsigned long)sys.can_rx_err, (unsigned long)sys.can_bus_err,
        (unsigned long)sys.uptime_s, ebt_reset_reason_str((uint8_t)esp_reset_reason()),
        screen_online() ? "true" : "false", (unsigned long)display_uptime_s(),
        ebt_reset_reason_str(display_reset_reason()), (unsigned)display_brightness_pct()
    );

    return httpd_resp_sendstr(req, json);
}

static esp_err_t api_gps_get(httpd_req_t *req)
{
    GpsDiag gd = {};
    gps_get_diag(&gd);
    double lat = 0.0, lon = 0.0;
    bool fix = false;
    gps_get_location(&lat, &lon, &fix);
    RtcTime utc = {};
    bool have_utc = gps_get_datetime(&utc, NULL);

    // Екрануємо лапки/слеші в last_nmea на всяк випадок
    char safe_nmea[96];
    size_t j = 0;
    for (size_t i = 0; gd.last_nmea[i] && j < sizeof(safe_nmea) - 1; i++) {
        char c = gd.last_nmea[i];
        if (c == '"' || c == '\\' || (unsigned char)c < 0x20) continue;
        safe_nmea[j++] = c;
    }
    safe_nmea[j] = '\0';

    char json[384];
    snprintf(json, sizeof(json),
        "{\"rx_bytes\":%lu,\"sentences\":%lu,\"rmc_count\":%lu,\"sats\":%u,"
        "\"fix\":%s,\"lat\":%.6f,\"lon\":%.6f,"
        "\"utc\":\"%02u:%02u:%02u\",\"date\":\"20%02u-%02u-%02u\","
        "\"last_nmea\":\"%s\"}",
        (unsigned long)gd.rx_bytes, (unsigned long)gd.sentences,
        (unsigned long)gd.rmc_count, (unsigned)gd.sats,
        fix ? "true" : "false", lat, lon,
        have_utc ? utc.hour : 0, have_utc ? utc.min : 0, have_utc ? utc.sec : 0,
        have_utc ? utc.year : 0, have_utc ? utc.month : 0, have_utc ? utc.date : 0,
        safe_nmea);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

// ── OTA handlers ─────────────────────────────────────────────────────────────
static esp_err_t ota_status_get(httpd_req_t *req)
{
    static const char *STATE_NAMES[] = {
        "IDLE", "CONNECTING", "SENDING", "VERIFYING", "SUCCESS", "ERROR"
    };
    ota_disp_state_t st = ota_mgr_display_get_state();
    int pct = ota_mgr_display_get_progress();
    const char *status_str = ota_mgr_display_get_status_str();

    char json[256];
    snprintf(json, sizeof(json),
             "{\"state\":\"%s\",\"progress\":%d,\"status\":\"%s\"}",
             STATE_NAMES[st], pct, status_str);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

static esp_err_t ota_lower_post(httpd_req_t *req)
{
    EbikeLive lv = EbikeData::instance().getLiveData();
    if (lv.speed_kmh > 0.5f || fabsf(lv.erpm) > 50.0f) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "Оновлення заблоковано під час руху! Зупиніть велосипед.");
        return ESP_FAIL;
    }
    size_t total = req->content_len;
    if (total == 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "Порожній файл");
        return ESP_FAIL;
    }

    esp_err_t err = ota_mgr_lower_begin(total);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "Помилка ініціалізації OTA");
        return ESP_FAIL;
    }

    char *buf = (char *)malloc(2048);
    if (!buf) {
        ota_mgr_lower_abort();
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "Не вистачає RAM");
        return ESP_FAIL;
    }

    size_t received = 0;
    int timeouts = 0;
    while (received < total) {
        size_t chunk = (total - received < 2048) ? (total - received) : 2048;
        int r = httpd_req_recv(req, buf, chunk);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 3) continue;
            free(buf);
            ota_mgr_lower_abort();
            return ESP_FAIL;
        }
        timeouts = 0;
        err = ota_mgr_lower_write(buf, r);
        if (err != ESP_OK) {
            free(buf);
            ota_mgr_lower_abort();
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "Помилка запису у flash");
            return ESP_FAIL;
        }
        received += r;
    }
    free(buf);

    err = ota_mgr_lower_finish();
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "Помилка перевірки цілісності образу");
        return ESP_FAIL;
    }

    httpd_resp_sendstr(req, "Lower успішно оновлено! Контролер перезавантажується...");
    return ESP_OK;
}

static esp_err_t ota_display_post(httpd_req_t *req)
{
    EbikeLive lv = EbikeData::instance().getLiveData();
    if (lv.speed_kmh > 0.5f || fabsf(lv.erpm) > 50.0f) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "Оновлення заблоковано під час руху! Зупиніть велосипед.");
        return ESP_FAIL;
    }
    size_t total = req->content_len;
    if (total == 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "Порожній файл");
        return ESP_FAIL;
    }

    if (ota_mgr_display_get_state() == OTA_DISP_CONNECTING ||
        ota_mgr_display_get_state() == OTA_DISP_SENDING ||
        ota_mgr_display_get_state() == OTA_DISP_VERIFYING) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "Оновлення дисплея вже виконується!");
        return ESP_FAIL;
    }

    char *buf = (char *)malloc(2048);
    if (!buf) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "Не вистачає RAM");
        return ESP_FAIL;
    }

    if (sd_mounted()) {
        const char *tmp_path = "/sdcard/update_display.bin";
        FILE *f = fopen(tmp_path, "wb");
        if (!f) {
            free(buf);
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "Не вдалося створити файл на SD");
            return ESP_FAIL;
        }

        size_t received = 0;
        int timeouts = 0;
        bool ok = true;
        while (received < total) {
            size_t chunk = (total - received < 2048) ? (total - received) : 2048;
            int r = httpd_req_recv(req, buf, chunk);
            if (r <= 0) {
                if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 3) continue;
                ok = false;
                break;
            }
            timeouts = 0;
            if (fwrite(buf, 1, r, f) != (size_t)r) {
                ok = false;
                break;
            }
            received += r;
        }
        fclose(f);
        free(buf);

        if (!ok || received < total) {
            remove(tmp_path);
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "Обірвано завантаження файлу на SD");
            return ESP_FAIL;
        }

        esp_err_t err = ota_mgr_display_start_from_file(tmp_path);
        if (err != ESP_OK) {
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "Помилка запуску оновлення Display");
            return ESP_FAIL;
        }
        httpd_resp_sendstr(req, "Файл збережено на SD. Розпочато передачу по CAN...");
        return ESP_OK;

    } else {
        // Потоковий режим
        esp_err_t err = ota_mgr_display_stream_begin(total);
        if (err != ESP_OK) {
            free(buf);
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "Помилка запуску потоку CAN");
            return ESP_FAIL;
        }

        size_t received = 0;
        int timeouts = 0;
        bool ok = true;
        while (received < total) {
            size_t chunk = (total - received < 2048) ? (total - received) : 2048;
            int r = httpd_req_recv(req, buf, chunk);
            if (r <= 0) {
                if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 3) continue;
                ok = false;
                break;
            }
            timeouts = 0;
            if (ota_mgr_display_stream_write(buf, r) != ESP_OK) {
                ok = false;
                break;
            }
            received += r;
        }
        free(buf);

        if (!ok || received < total) {
            ota_mgr_display_abort();
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "Обірвано потокове завантаження");
            return ESP_FAIL;
        }

        ota_mgr_display_stream_finish();
        httpd_resp_sendstr(req, "Потокову передачу на Display по CAN розпочато...");
        return ESP_OK;
    }
}

static esp_err_t ota_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);

    const esp_partition_t *running = esp_ota_get_running_partition();
    const char *part_name = running ? running->label : "unknown";

    char b[1500];
    snprintf(b, sizeof(b),
        "<h1>Оновлення прошивки (OTA)</h1>"
        "<a class='btn sec' href='/'>&larr; Назад у налаштування</a>"
        "<h2>Поточний стан</h2><table>"
        "<tr><td class='k'>Прошивка Lower</td><td>%s</td></tr>"
        "<tr><td class='k'>Розділ Lower</td><td>%s</td></tr>"
        "<tr><td class='k'>Дисплей по CAN</td><td>%s</td></tr>"
        "<tr><td class='k'>SD-карта</td><td>%s</td></tr>"
        "</table>",
        EBT_BUILD_STR, part_name,
        screen_online() ? "на зв'язку" : "нема",
        sd_mounted() ? "вставлена (режим буферизації)" : "нема (потоковий режим)");
    httpd_resp_sendstr_chunk(req, b);

    snprintf(b, sizeof(b),
        "<h2>Оновлення Lower (ESP32-S3)</h2>"
        "<form id='f_low'>"
        "<label><span>Файл lower (.bin)</span><input type='file' id='in_low' accept='.bin'></label>"
        "<button type='submit' class='pri'>Прошити Lower</button>"
        "<p id='low_stat' class='warn' style='margin:6px 0;'></p>"
        "</form>"
        "<h2>Оновлення Display (ESP32-C6 по CAN)</h2>"
        "<form id='f_disp'>"
        "<label><span>Файл display (.bin)</span><input type='file' id='in_disp' accept='.bin'></label>"
        "<button type='submit' class='pri'>Прошити Display</button>"
        "<div id='disp_box' style='display:none;margin-top:10px;'>"
        "<div style='background:#222;border:1px solid #333;border-radius:6px;overflow:hidden;height:18px;'>"
        "<div id='disp_bar' style='background:#40C4D0;width:0%%;height:100%%;transition:width 0.3s;'></div>"
        "</div>"
        "<p id='disp_stat' style='font-size:13px;color:#aaa;margin-top:6px;'>Очікування...</p>"
        "</div>"
        "</form>");
    httpd_resp_sendstr_chunk(req, b);

    static const char *OTA_JS =
        "<script>\n"
        "document.getElementById('f_low').onsubmit = function(e){\n"
        " e.preventDefault(); var f=document.getElementById('in_low').files[0];\n"
        " if(!f){alert('Оберіть файл lower (.bin)!');return;}\n"
        " var btn=e.target.querySelector('button'); btn.disabled=true;\n"
        " var st=document.getElementById('low_stat'); st.innerText='Вивантаження: 0%...';\n"
        " var xhr=new XMLHttpRequest();\n"
        " xhr.open('POST','/ota/lower',true);\n"
        " xhr.upload.onprogress=function(ev){\n"
        "  if(ev.lengthComputable){\n"
        "   var p=Math.round((ev.loaded/ev.total)*100);\n"
        "   st.innerText='Завантаження на Lower: '+p+'% (запис у flash)...';\n"
        "  }\n"
        " };\n"
        " xhr.onload=function(){\n"
        "  btn.disabled=false;\n"
        "  if(xhr.status===200){ st.innerText=xhr.responseText; }\n"
        "  else { st.innerText='Помилка ('+xhr.status+'): '+xhr.responseText; }\n"
        " };\n"
        " xhr.onerror=function(){\n"
        "  btn.disabled=false;\n"
        "  st.innerText='Помилка мережі при завантаженні Lower!';\n"
        " };\n"
        " xhr.send(f);\n"
        "};\n"
        "document.getElementById('f_disp').onsubmit = function(e){\n"
        " e.preventDefault(); var f=document.getElementById('in_disp').files[0];\n"
        " if(!f){alert('Оберіть файл display (.bin)!');return;}\n"
        " var btn=e.target.querySelector('button'); btn.disabled=true;\n"
        " document.getElementById('disp_box').style.display='block';\n"
        " var bar=document.getElementById('disp_bar');\n"
        " var st=document.getElementById('disp_stat');\n"
        " bar.style.width='0%'; st.innerText='Вивантаження на Lower: 0%...';\n"
        " var xhr=new XMLHttpRequest();\n"
        " xhr.open('POST','/ota/display',true);\n"
        " xhr.upload.onprogress=function(ev){\n"
        "  if(ev.lengthComputable){\n"
        "   var p=Math.round((ev.loaded/ev.total)*100);\n"
        "   st.innerText='Завантаження на Lower: '+p+'%...';\n"
        "  }\n"
        " };\n"
        " xhr.onload=function(){\n"
        "  if(xhr.status===200){\n"
        "   st.innerText=xhr.responseText;\n"
        "   var timer=setInterval(function(){\n"
        "    fetch('/ota/status')\n"
        "     .then(function(r){return r.json();})\n"
        "     .then(function(j){\n"
        "      bar.style.width=j.progress+'%';\n"
        "      st.innerText=j.status+' ('+j.progress+'%)';\n"
        "      if(j.state==='SUCCESS'||j.state==='ERROR'){\n"
        "       clearInterval(timer); btn.disabled=false;\n"
        "      }\n"
        "     }).catch(function(){});\n"
        "   },700);\n"
        "  } else {\n"
        "   btn.disabled=false;\n"
        "   st.innerText='Помилка ('+xhr.status+'): '+xhr.responseText;\n"
        "  }\n"
        " };\n"
        " xhr.onerror=function(){\n"
        "  btn.disabled=false;\n"
        "  st.innerText='Помилка мережі при завантаженні Display!';\n"
        " };\n"
        " xhr.send(f);\n"
        "};\n"
        "</script></body></html>";
    httpd_resp_sendstr_chunk(req, OTA_JS);
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

// Будь-який невідомий URL -> редірект на сторінку порталу (щоб банер "увійти" відкрив нас).
static esp_err_t captive_redirect(httpd_req_t *req, httpd_err_code_t err)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t captive_probe_get(httpd_req_t *req)
{
    return captive_redirect(req, HTTPD_404_NOT_FOUND);
}

static esp_err_t favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t api_pas_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    PasDiag d = PasSensor::instance().getDiag();
    static constexpr size_t MAX_JSON_EDGES = 120;
    PasEdge *edges = (PasEdge *)malloc(sizeof(PasEdge) * MAX_JSON_EDGES);
    size_t n = 0;
    uint32_t total_seq = d.edge_seq;
    if (edges) {
        n = PasSensor::instance().getRecentEdges(edges, MAX_JSON_EDGES, &total_seq);
    }

    char buf[448];
    const char *dir_str = (d.dir == PAS_DIR_FWD) ? "FWD" : (d.dir == PAS_DIR_REV ? "REV" : "IDLE");
    snprintf(buf, sizeof(buf),
        "{\"gpio\":%u,\"active\":%s,\"dir\":%d,\"dir_str\":\"%s\",\"fwd_streak\":%u,"
        "\"dir_en\":%s,\"dir_invert\":%s,\"fwd_thr\":%.1f,\"rev_thr\":%.1f,\"confirm\":%u,"
        "\"pulses\":%lu,\"edges_total\":%lu,\"noise\":%lu,\"glitches\":%lu,"
        "\"low_us\":%lu,\"high_us\":%lu,\"period_us\":%lu,\"duty_low\":%.1f,\"duty_high\":%.1f,\"rpm\":%.1f,\"magnets\":%u,\"edges\":[",
        (unsigned)d.gpio_level, d.active ? "true" : "false",
        (int)d.dir, dir_str, (unsigned)d.fwd_streak,
        d.dir_en ? "true" : "false", d.dir_invert ? "true" : "false",
        d.fwd_thr_pct, d.rev_thr_pct, (unsigned)d.confirm_pulses,
        (unsigned long)d.pulses, (unsigned long)total_seq,
        (unsigned long)d.noise, (unsigned long)d.glitches,
        (unsigned long)d.last_low_us, (unsigned long)d.last_high_us, (unsigned long)d.last_period_us,
        d.duty_low_pct, d.duty_high_pct, d.cadence_rpm, (unsigned)d.magnets);
    httpd_resp_sendstr_chunk(req, buf);

    for (size_t i = 0; i < n; i++) {
        snprintf(buf, sizeof(buf), "%s[%lu,%u]",
                 (i == 0) ? "" : ",",
                 (unsigned long)edges[i].dt_us,
                 (unsigned)edges[i].level);
        httpd_resp_sendstr_chunk(req, buf);
    }
    if (edges) free(edges);
    httpd_resp_sendstr_chunk(req, "]}");
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t api_pas_csv_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/csv; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"pas_capture.csv\"");
    httpd_resp_set_hdr(req, "Connection", "close");

    PasEdge *edges = (PasEdge *)malloc(sizeof(PasEdge) * PasSensor::EDGE_BUF_CAP);
    uint32_t total_seq = 0;
    size_t n = edges ? PasSensor::instance().getRecentEdges(edges, PasSensor::EDGE_BUF_CAP, &total_seq) : 0;
    uint32_t start_seq = total_seq - (uint32_t)n;

    httpd_resp_sendstr_chunk(req, "seq,ts_us,new_level,prev_state,prev_dur_us\n");
    char line[96];
    for (size_t i = 0; i < n; i++) {
        const PasEdge &e = edges[i];
        snprintf(line, sizeof(line), "%lu,%llu,%u,%s,%lu\n",
                 (unsigned long)(start_seq + i + 1),
                 (unsigned long long)e.ts_us,
                 (unsigned)e.level,
                 (e.level == 1) ? "LOW" : "HIGH",
                 (unsigned long)e.dt_us);
        httpd_resp_sendstr_chunk(req, line);
    }
    if (edges) free(edges);
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t api_pas_clear_post(httpd_req_t *req)
{
    PasSensor::instance().clearCapture();
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    return ESP_OK;
}

static esp_err_t pas_page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req,
        "<h1>Осцилограф PAS (GPIO13 / KL817)</h1>"
        "<p><a class='btn' href='/'>← Назад</a> "
        "<button class='btn' onclick='clr()'>Очистити буфер</button> "
        "<button class='btn' id='pb' onclick='tog()'>Пауза</button> "
        "<a class='btn pri' href='/api/pas.csv'>Завантажити CSV</a></p>"
        "<canvas id='cv' width='640' height='160' style='width:100%;max-width:640px;height:160px;background:#0b1220;border:1px solid #334155;border-radius:8px'></canvas>"
        "<div id='dirb' style='padding:14px;border-radius:8px;margin:10px 0;font-size:20px;font-weight:700;text-align:center;background:#1e293b;color:#94a3b8'>IDLE (стоїть)</div>"
        "<table id='st'><tr><td class='k'>Стан</td><td id='v_st'>...</td></tr>"
        "<tr><td class='k'>Напрям / Поріг</td><td id='v_dir'>-</td></tr>"
        "<tr><td class='k'>Фронти / Імпульси</td><td id='v_cnt'>0 / 0</td></tr>"
        "<tr><td class='k'>T_low / T_high</td><td id='v_lh'>-</td></tr>"
        "<tr><td class='k'>Період / Duty_H / Duty_L</td><td id='v_dp'>-</td></tr>"
        "<tr><td class='k'>Каденс / Брязкіт (&lt;200мкс)</td><td id='v_rg'>-</td></tr></table>"
        "<h2>Останні цикли (LOW + HIGH)</h2>"
        "<pre id='tbl' style='background:#0b1220;padding:8px;border-radius:8px;overflow:auto;font-size:12px;color:#cbd5e1'>Крутни педалі вперед або назад...</pre>"
        "<script>"
        "let run=true;"
        "function tog(){run=!run;document.getElementById('pb').textContent=run?'Пауза':'Старт';}"
        "function clr(){fetch('/api/pas/clear',{method:'POST'}).then(poll);}"
        "function draw(edges,curLvl){"
        " const c=document.getElementById('cv'),x=c.getContext('2d'),W=c.width,H=c.height;"
        " x.fillStyle='#0b1220';x.fillRect(0,0,W,H);"
        " x.strokeStyle='#1e293b';x.beginPath();x.moveTo(0,30);x.lineTo(W,30);x.moveTo(0,H-30);x.lineTo(W,H-30);x.stroke();"
        " x.fillStyle='#64748b';x.font='11px monospace';x.fillText('1 (HIGH)',6,24);x.fillText('0 (LOW)',6,H-10);"
        " if(!edges.length)return;"
        " let segs=[];let tot=0;"
        " for(let i=edges.length-1;i>=0&&tot<2000000;i--){"
        "  let dt=Math.min(edges[i][0],400000);if(dt<=0)continue;"
        "  let st=1-edges[i][1];segs.unshift([dt,st]);tot+=dt;"
        " }"
        " if(!tot)return;"
        " x.strokeStyle='#38bdf8';x.lineWidth=2;x.beginPath();"
        " let px=0,py=segs[0][1]?30:H-30;x.moveTo(px,py);"
        " for(const [dt,st] of segs){"
        "  let ny=st?30:H-30;x.lineTo(px,ny);px+=(dt/tot)*W;x.lineTo(px,ny);"
        " }"
        " x.stroke();"
        "}"
        "function poll(){"
        " if(!run)return;"
        " fetch('/api/pas').then(r=>r.json()).then(d=>{"
        "  document.getElementById('v_st').textContent='GPIO13='+d.gpio+(d.active?' (PEDALING)':' (idle)');"
        "  const db=document.getElementById('dirb');"
        "  if(d.dir===1){db.textContent='ВПЕРЕД (FWD)  •  Duty_H '+d.duty_high.toFixed(1)+'%';db.style.background='#14532d';db.style.color='#86efac';}"
        "  else if(d.dir===-1){db.textContent='НАЗАД (REV)  •  Duty_H '+d.duty_high.toFixed(1)+'%';db.style.background='#7c2d12';db.style.color='#fdba74';}"
        "  else{db.textContent='IDLE (стоїть)';db.style.background='#1e293b';db.style.color='#94a3b8';}"
        "  document.getElementById('v_dir').textContent=d.dir_str+' | en='+(d.dir_en?'ON':'OFF')+' | FWD>='+d.fwd_thr.toFixed(1)+'% REV<='+d.rev_thr.toFixed(1)+'% (x'+d.confirm+')';"
        "  document.getElementById('v_cnt').textContent=d.edges_total+' фронтів / '+d.pulses+' імп. (noise='+d.noise+')';"
        "  document.getElementById('v_lh').textContent=(d.low_us/1000).toFixed(2)+' мс / '+(d.high_us/1000).toFixed(2)+' мс';"
        "  document.getElementById('v_dp').textContent=(d.period_us/1000).toFixed(2)+' мс | H='+d.duty_high.toFixed(1)+'% / L='+d.duty_low.toFixed(1)+'%';"
        "  document.getElementById('v_rg').textContent=d.rpm.toFixed(1)+' RPM ('+d.magnets+' mag) | glitches='+d.glitches;"
        "  draw(d.edges,d.gpio);"
        "  let rows=[],low=null;"
        "  for(const [dt,lvl] of d.edges){"
        "   if(lvl===1){low=dt;}else if(low!==null){"
        "    let p=low+dt,dh=p?(100*dt/p):0,dl=p?(100*low/p):0;"
        "    rows.push('LOW='+(low/1000).toFixed(2).padStart(6)+'ms  HIGH='+(dt/1000).toFixed(2).padStart(6)+'ms  T='+(p/1000).toFixed(2).padStart(6)+'ms  dutyH='+dh.toFixed(1).padStart(5)+'%  dutyL='+dl.toFixed(1).padStart(5)+'%');"
        "    low=null;"
        "   }"
        "  }"
        "  document.getElementById('tbl').textContent=rows.slice(-14).reverse().join('\\n')||'Чекаю імпульси...';"
        " }).catch(()=>{});"
        "}"
        "setInterval(poll,200);poll();"
        "</script>");
    httpd_resp_sendstr_chunk(req, "</body></html>");
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

// ── Системні ресурси (CPU по ядрах, RAM/PSRAM, таблиця задач) ────────────────
static esp_err_t api_sys_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, no-store, must-revalidate");

    char *buf = (char *)malloc(4096);
    if (!buf) {
        return plain_status(req, "500 Internal Server Error", "{\"err\":\"OOM\"}");
    }
    sys_metrics_format_top_json(buf, 4096);
    esp_err_t ret = httpd_resp_sendstr(req, buf);
    free(buf);
    return ret;
}

// ── Скріншот дисплея по CAN -> PNG (PSRAM + ROM miniz) ───────────────────────
static esp_err_t api_snap_png_get(httpd_req_t *req)
{
    bool wake_ss = true;
    char q[64], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
        httpd_query_key_value(q, "wake", v, sizeof(v)) == ESP_OK && v[0] == '0') {
        wake_ss = false;
    }

    uint8_t *png = NULL;
    size_t png_len = 0;
    DispSnapStats st = {};
    char err[96] = {};

    if (!disp_snap_capture_png(&png, &png_len, wake_ss, &st, err, sizeof(err))) {
        bool moving = (strstr(err, "moving") != NULL || strstr(err, "Throttle") != NULL);
        return plain_status(req, moving ? "409 Conflict" : "503 Service Unavailable", err);
    }

    char h_ms[24], h_rle[24], h_blk[24];
    snprintf(h_ms,  sizeof(h_ms),  "%lu", (unsigned long)st.total_ms);
    snprintf(h_rle, sizeof(h_rle), "%lu", (unsigned long)st.rle_bytes);
    snprintf(h_blk, sizeof(h_blk), "%u",  (unsigned)st.blocks);

    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, no-store, must-revalidate");
    httpd_resp_set_hdr(req, "X-Snap-Time-Ms", h_ms);
    httpd_resp_set_hdr(req, "X-Snap-RLE-Bytes", h_rle);
    httpd_resp_set_hdr(req, "X-Snap-Blocks", h_blk);

    esp_err_t ret = httpd_resp_send(req, (const char *)png, (ssize_t)png_len);
    disp_snap_free_png(png);
    return ret;
}

static esp_err_t api_snap_sd_post(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    char fname[48] = {};
    DispSnapStats st = {};
    char err[96] = {};
    if (!disp_snap_save_sd(fname, sizeof(fname), true, &st, err, sizeof(err))) {
        char resp[160];
        snprintf(resp, sizeof(resp), "{\"ok\":false,\"err\":\"%s\"}", err);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, resp);
    }
    char resp[192];
    snprintf(resp, sizeof(resp),
             "{\"ok\":true,\"file\":\"%s\",\"bytes\":%lu,\"rle\":%lu,\"ms\":%lu}",
             fname, (unsigned long)st.png_bytes, (unsigned long)st.rle_bytes, (unsigned long)st.total_ms);
    return httpd_resp_sendstr(req, resp);
}

static esp_err_t api_disp_btn_post(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    char body[64] = {};
    int r = httpd_req_recv(req, body, sizeof(body) - 1);
    if (r > 0) body[r] = '\0';

    int id  = form_int(body, "id", -1);
    int lng = form_int(body, "long", 0);
    if (id < 0 || id > 3) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"err\":\"invalid btn id (0..3)\"}");
    }

    char err[96] = {};
    if (!disp_snap_send_btn((uint8_t)id, lng ? EBT_BTN_LONG : EBT_BTN_SHORT, err, sizeof(err))) {
        char resp[160];
        snprintf(resp, sizeof(resp), "{\"ok\":false,\"err\":\"%s\"}", err);
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, resp);
    }
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t api_disp_cmd_post(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    char body[128] = {};
    int r = httpd_req_recv(req, body, sizeof(body) - 1);
    if (r > 0) body[r] = '\0';

    char cmd[72] = {};
    if (!form_get(body, "cmd", cmd, sizeof(cmd)) || !cmd[0]) {
        // Якщо прийшов сирий текст без 'cmd='
        strlcpy(cmd, body, sizeof(cmd));
    }

    char err[96] = {};
    if (!disp_snap_send_cmd(cmd, err, sizeof(err))) {
        char resp[160];
        snprintf(resp, sizeof(resp), "{\"ok\":false,\"err\":\"%s\"}", err);
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, resp);
    }
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t screen_page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req,
        "<style>"
        ".sc-wrap{display:flex;flex-wrap:wrap;gap:14px;align-items:flex-start}"
        ".sc-box{background:#0b0e14;border:2px solid #2b3545;border-radius:14px;padding:8px;text-align:center}"
        "#snap{display:block;width:215px;height:400px;background:#000;border-radius:8px;image-rendering:pixelated;object-fit:contain}"
        ".sc-ctrl{flex:1;min-width:220px}"
        ".bgrid{display:grid;grid-template-columns:repeat(3,1fr);gap:6px;margin:6px 0}"
        ".bgrid button,.pgrid button{margin:0;padding:8px 6px;font-size:13px}"
        ".pgrid{display:grid;grid-template-columns:repeat(2,1fr);gap:6px;margin:6px 0}"
        ".meta{font-size:12px;color:#9aa7bd;margin:6px 0;font-family:monospace}"
        "</style>"
        "<h1>Екран дисплея (CAN -> PNG)</h1>"
        "<div class='sc-wrap'>"
        "<div class='sc-box'>"
        "<img id='snap' alt='Display screenshot'>"
        "<div id='st' class='meta'>Готово</div>"
        "</div>"
        "<div class='sc-ctrl'>"
        "<button class='pri' onclick='grab()'>📸 Зняти скріншот</button>"
        "<button onclick='dlPng()'>💾 Завантажити PNG</button>"
        "<button onclick='saveSd()'>💿 Зберегти на SD</button>"
        "<button id='autoBtn' onclick='toggleAuto()'>🔄 Авто (3с): OFF</button>"
        "<h2>Віртуальні кнопки</h2>"
        "<div class='bgrid'>"
        "<button onclick='btn(2,0)'>➖</button>"
        "<button class='pri' onclick='btn(0,0)'>MODE</button>"
        "<button onclick='btn(1,0)'>➕</button>"
        "<button onclick='btn(2,1)'>Hold ➖</button>"
        "<button onclick='btn(0,1)'>Hold MODE</button>"
        "<button onclick='btn(1,1)'>Hold ➕</button>"
        "</div>"
        "<h2>Швидкий Mock / Екрани</h2>"
        "<div class='pgrid'>"
        "<button onclick='rcmd(\"mock scr 0\")'>Dashboard</button>"
        "<button onclick='rcmd(\"mock scr 1\")'>STATS</button>"
        "<button onclick='rcmd(\"mock scr 2\")'>Settings</button>"
        "<button onclick='rcmd(\"mock scr 5\")'>Calib ADC</button>"
        "<button onclick='rcmd(\"mock spd 32.4\")'>Mock 32 km/h</button>"
        "<button onclick='rcmd(\"mock btpin 482915\")'>Mock BT PIN</button>"
        "<button onclick='rcmd(\"mock btpin 0\")'>Clear PIN</button>"
        "<button onclick='rcmd(\"mock off\")'>Mock OFF</button>"
        "</div>"
        "<div style='display:flex;gap:6px;margin-top:8px'>"
        "<input id='cmdIn' type='text' placeholder='mock spd 28.5' style='flex:1'>"
        "<button style='width:auto;margin:0' onclick='sendCustom()'>Send</button>"
        "</div>"
        "<div id='sysBar' class='meta'>CPU: -- | RAM: --</div>"
        "<a class='btn' href='/api/sys'>JSON ресурсів (/api/sys)</a>"
        "<a class='btn' href='/'>Назад</a>"
        "</div></div>"
        "<script>"
        "let busy=false,autoId=null,lastBlob=null;"
        "const img=document.getElementById('snap'),st=document.getElementById('st');"
        "async function grab(){"
        " if(busy)return;busy=true;st.textContent='Захоплення по CAN...';"
        " try{"
        "  const r=await fetch('/api/snap.png?t='+Date.now());"
        "  if(!r.ok){st.textContent='Помилка: '+await r.text();return;}"
        "  const b=await r.blob();lastBlob=b;"
        "  if(img.dataset.url)URL.revokeObjectURL(img.dataset.url);"
        "  const u=URL.createObjectURL(b);img.dataset.url=u;img.src=u;"
        "  st.textContent=(b.size/1024).toFixed(1)+' KB PNG · '+(r.headers.get('X-Snap-Time-Ms')||'?')+' ms · RLE '+(r.headers.get('X-Snap-RLE-Bytes')||'?')+' B';"
        " }catch(e){st.textContent='Помилка мережі';}"
        " finally{busy=false;pollSys();}"
        "}"
        "function dlPng(){"
        " if(!lastBlob){grab();return;}"
        " const a=document.createElement('a');a.href=img.src;a.download='ebiketerm_screen_'+Date.now()+'.png';a.click();"
        "}"
        "async function saveSd(){"
        " st.textContent='Збереження на SD...';"
        " const r=await fetch('/api/snap/sd',{method:'POST'});const j=await r.json();"
        " st.textContent=j.ok?('SD OK: '+j.file+' ('+j.bytes+' B, '+j.ms+' ms)'):('SD ERR: '+j.err);"
        "}"
        "async function btn(id,lng){"
        " const r=await fetch('/api/disp/btn',{method:'POST',body:'id='+id+'&long='+lng});"
        " const j=await r.json();if(!j.ok){st.textContent='BTN ERR: '+j.err;return;}"
        " setTimeout(grab,280);"
        "}"
        "async function rcmd(c){"
        " const r=await fetch('/api/disp/cmd',{method:'POST',body:'cmd='+encodeURIComponent(c)});"
        " const j=await r.json();if(!j.ok){st.textContent='CMD ERR: '+j.err;return;}"
        " setTimeout(grab,280);"
        "}"
        "function sendCustom(){const v=document.getElementById('cmdIn').value.trim();if(v)rcmd(v);}"
        "function toggleAuto(){"
        " const b=document.getElementById('autoBtn');"
        " if(autoId){clearInterval(autoId);autoId=null;b.textContent='🔄 Авто (3с): OFF';}"
        " else{autoId=setInterval(grab,3000);b.textContent='🔄 Авто (3с): ON';grab();}"
        "}"
        "async function pollSys(){"
        " try{const r=await fetch('/api/sys');const j=await r.json();"
        " document.getElementById('sysBar').textContent='CPU '+j.cpu_pct.toFixed(1)+'% (C0 '+j.cpu0_pct.toFixed(1)+'% / C1 '+j.cpu1_pct.toFixed(1)+'%) · Int '+(j.heap_int/1024).toFixed(0)+' KB · PSRAM '+(j.psram_free/1024).toFixed(0)+' KB · Tasks '+j.task_count;"
        " }catch(e){}"
        "}"
        "grab();"
        "</script></body></html>");
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static void httpd_up(void)
{
    if (s_httpd) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.core_id           = 0;      // HTTP — на CORE 0, подалі від тяги (CORE 1)
    cfg.lru_purge_enable  = true;
    cfg.max_open_sockets  = 7;      // узгоджено з LWIP_MAX_SOCKETS (16)
    cfg.stack_size        = 10240;  // сторінка збирається на стеку (з запасом проти низів 768 Б)
    cfg.recv_wait_timeout = 10;     // 10 сек (достатньо для запитів і не зависає сокет)
    cfg.send_wait_timeout = 10;
    cfg.max_uri_handlers  = 32;     // з запасом під проби, live telemetry, OTA, /screen та /api/sys
    if (httpd_start(&s_httpd, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start не вдався");
        s_httpd = NULL;
        return;
    }
    httpd_uri_t u_root     = { .uri = "/",         .method = HTTP_GET,  .handler = root_get,     .user_ctx = NULL };
    httpd_uri_t u_save     = { .uri = "/save",     .method = HTTP_POST, .handler = save_post,     .user_ctx = NULL };
    httpd_uri_t u_act      = { .uri = "/act",      .method = HTTP_POST, .handler = act_post,      .user_ctx = NULL };
    httpd_uri_t u_logs     = { .uri = "/logs",     .method = HTTP_GET,  .handler = logs_get,      .user_ctx = NULL };
    httpd_uri_t u_dl       = { .uri = "/dl",       .method = HTTP_GET,  .handler = dl_get,        .user_ctx = NULL };
    httpd_uri_t u_api_live = { .uri = "/api/live", .method = HTTP_GET,  .handler = api_live_get,  .user_ctx = NULL };
    httpd_uri_t u_api_gps  = { .uri = "/api/gps",  .method = HTTP_GET,  .handler = api_gps_get,   .user_ctx = NULL };
    httpd_uri_t u_pas      = { .uri = "/pas",           .method = HTTP_GET,  .handler = pas_page_get,       .user_ctx = NULL };
    httpd_uri_t u_api_pas  = { .uri = "/api/pas",       .method = HTTP_GET,  .handler = api_pas_get,        .user_ctx = NULL };
    httpd_uri_t u_pas_csv  = { .uri = "/api/pas.csv",   .method = HTTP_GET,  .handler = api_pas_csv_get,    .user_ctx = NULL };
    httpd_uri_t u_pas_clr  = { .uri = "/api/pas/clear", .method = HTTP_POST, .handler = api_pas_clear_post, .user_ctx = NULL };
    httpd_uri_t u_vesc     = { .uri = "/vesc",          .method = HTTP_GET,  .handler = vesc_page_get,      .user_ctx = NULL };
    httpd_uri_t u_vesc_dmp = { .uri = "/api/vesc/dump.txt", .method = HTTP_GET, .handler = api_vesc_dump_get, .user_ctx = NULL };

    httpd_uri_t u_ota        = { .uri = "/ota",         .method = HTTP_GET,  .handler = ota_get,         .user_ctx = NULL };
    httpd_uri_t u_ota_low    = { .uri = "/ota/lower",   .method = HTTP_POST, .handler = ota_lower_post,   .user_ctx = NULL };
    httpd_uri_t u_ota_disp   = { .uri = "/ota/display", .method = HTTP_POST, .handler = ota_display_post, .user_ctx = NULL };
    httpd_uri_t u_ota_status = { .uri = "/ota/status",  .method = HTTP_GET,  .handler = ota_status_get,  .user_ctx = NULL };

    httpd_uri_t u_api_sys    = { .uri = "/api/sys",      .method = HTTP_GET,  .handler = api_sys_get,       .user_ctx = NULL };
    httpd_uri_t u_screen     = { .uri = "/screen",       .method = HTTP_GET,  .handler = screen_page_get,   .user_ctx = NULL };
    httpd_uri_t u_snap_png   = { .uri = "/api/snap.png", .method = HTTP_GET,  .handler = api_snap_png_get,  .user_ctx = NULL };
    httpd_uri_t u_snap_sd    = { .uri = "/api/snap/sd",  .method = HTTP_POST, .handler = api_snap_sd_post,  .user_ctx = NULL };
    httpd_uri_t u_disp_btn   = { .uri = "/api/disp/btn", .method = HTTP_POST, .handler = api_disp_btn_post, .user_ctx = NULL };
    httpd_uri_t u_disp_cmd   = { .uri = "/api/disp/cmd", .method = HTTP_POST, .handler = api_disp_cmd_post, .user_ctx = NULL };

    // Captive-portal проби телефонів та favicon (щоб не висіли сокети й не було помилок)
    httpd_uri_t u_fav   = { .uri = "/favicon.ico",          .method = HTTP_GET, .handler = favicon_get,        .user_ctx = NULL };
    httpd_uri_t u_c204  = { .uri = "/generate_204",         .method = HTTP_GET, .handler = captive_probe_get,  .user_ctx = NULL };
    httpd_uri_t u_cgen  = { .uri = "/gen_204",              .method = HTTP_GET, .handler = captive_probe_get,  .user_ctx = NULL };
    httpd_uri_t u_apple = { .uri = "/hotspot-detect.html",  .method = HTTP_GET, .handler = captive_probe_get,  .user_ctx = NULL };

    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_root));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_save));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_act));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_logs));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_dl));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_api_live));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_api_gps));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_pas));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_api_pas));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_pas_csv));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_pas_clr));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_vesc));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_vesc_dmp));

    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_ota));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_ota_low));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_ota_disp));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_ota_status));

    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_api_sys));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_screen));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_snap_png));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_snap_sd));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_disp_btn));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_disp_cmd));

    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_fav));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_c204));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_cgen));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_httpd, &u_apple));

    // усе інше (connectivity-check URL телефона) -> редірект на портал
    httpd_register_err_handler(s_httpd, HTTPD_404_NOT_FOUND, captive_redirect);
}

static void httpd_down(void)
{
    if (!s_httpd) return;
    httpd_stop(s_httpd);
    s_httpd = NULL;
}

// ── TCP Debug Console (port 23) для Wi-Fi STA ────────────────────────────────
// Логи з довільних задач (у т.ч. Core 1) не викликають lwIP send() напряму,
// а кладуть байти в неблокуючий StreamBuffer, який вичитує лише telnet_task на Core 0.
static volatile bool         s_telnet_log_stream = false;
static volatile bool         s_telnet_pas_stream = false;
static uint32_t              s_telnet_pas_seq    = 0;
static uint32_t              s_telnet_pas_low_us = 0;
static vprintf_like_t        s_orig_vprintf      = NULL;
static StreamBufferHandle_t  s_telnet_log_buf    = NULL;
static SemaphoreHandle_t     s_telnet_log_mux    = NULL;

static int telnet_vprintf_hook(const char *fmt, va_list args)
{
    if (s_telnet_log_stream && s_telnet_log_buf && s_telnet_log_mux) {
        if (xSemaphoreTake(s_telnet_log_mux, 0) == pdTRUE) {
            static char lbuf[256];
            va_list copy;
            va_copy(copy, args);
            int n = vsnprintf(lbuf, sizeof(lbuf), fmt, copy);
            va_end(copy);
            if (n > 0) {
                if (n >= (int)sizeof(lbuf)) n = (int)sizeof(lbuf) - 1;
                xStreamBufferSend(s_telnet_log_buf, lbuf, (size_t)n, 0);
            }
            xSemaphoreGive(s_telnet_log_mux);
        }
    }
    return s_orig_vprintf ? s_orig_vprintf(fmt, args) : vprintf(fmt, args);
}

static void telnet_send_str(int fd, const char *s)
{
    if (fd >= 0 && s) send(fd, s, strlen(s), 0);
}

static void __attribute__((noinline)) telnet_drain_pas(int fd)
{
    static PasEdge batch[16];
    static char pbuf[160];
    uint32_t next_seq = s_telnet_pas_seq;
    size_t n = PasSensor::instance().readEdgesSince(s_telnet_pas_seq, batch, 16, &next_seq);
    if (n == 0) return;

    uint32_t seq_base = next_seq - (uint32_t)n;
    uint8_t mag = EbikeData::instance().getSettings().pas_magnets;
    if (mag < 4 || mag > 36) mag = 12;

    for (size_t i = 0; i < n; i++) {
        const PasEdge &e = batch[i];
        uint32_t seq = seq_base + (uint32_t)i + 1;
        if (e.level == 1) {
            s_telnet_pas_low_us = e.dt_us;
            snprintf(pbuf, sizeof(pbuf),
                     "[#%04lu] ->1  was LOW  %7lu us (%6.2f ms)\r\n",
                     (unsigned long)seq, (unsigned long)e.dt_us, e.dt_us / 1000.0f);
        } else {
            uint64_t per = (uint64_t)s_telnet_pas_low_us + (uint64_t)e.dt_us;
            float duty = (per > 0) ? (100.0f * (float)s_telnet_pas_low_us / (float)per) : 0.0f;
            float rpm  = (per > 0) ? (60000000.0f / ((float)per * (float)mag)) : 0.0f;
            snprintf(pbuf, sizeof(pbuf),
                     "[#%04lu] ->0  was HIGH %7lu us (%6.2f ms) | T=%7llu us  dutyL=%5.1f%%  %5.1f RPM\r\n",
                     (unsigned long)seq, (unsigned long)e.dt_us, e.dt_us / 1000.0f,
                     (unsigned long long)per, duty, rpm);
        }
        if (send(fd, pbuf, strlen(pbuf), MSG_DONTWAIT) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            break;
        }
    }
    s_telnet_pas_seq = next_seq;
}

static bool telnet_stop_active_streams(void)
{
    bool stopped = false;
    if (s_telnet_log_stream) {
        s_telnet_log_stream = false;
        esp_log_level_set("GPS", ESP_LOG_WARN);
        if (s_telnet_log_buf) xStreamBufferReset(s_telnet_log_buf);
        stopped = true;
    }
    if (s_telnet_pas_stream) {
        s_telnet_pas_stream = false;
        stopped = true;
    }
    return stopped;
}

static void __attribute__((noinline)) telnet_handle_cmd(int fd, const char *cmd)
{
    static char out[768];
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        telnet_send_str(fd,
            "Commands: status | top | snap [sd] | disp <cmd|btn +|-|m|lm> | rtc [get|set YYYY-MM-DD HH:MM:SS|sync] | gps | env | pas [scope|stop|clear|dump] | log on | log off | reboot | quit\r\n"
            "Tip: press Ctrl+C anytime to interrupt live streams (log on / pas scope).\r\n");
    } else if (strcmp(cmd, "rtc") == 0 || strcmp(cmd, "rtc get") == 0) {
        static const char *DOW_EN[] = { "?", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
        RtcTime u = {};
        if (!rtc_read(&u)) {
            telnet_send_str(fd, "RTC: ERROR (DS3231 not responding)\r\n");
        } else {
            int off = EbikeData::instance().effectiveTzOffsetMin(u);
            RtcTime l = u;
            rtc_add_minutes(&l, off);
            const char *du = (u.dow >= 1 && u.dow <= 7) ? DOW_EN[u.dow] : "?";
            const char *dl = (l.dow >= 1 && l.dow <= 7) ? DOW_EN[l.dow] : "?";
            snprintf(out, sizeof(out),
                "RTC UTC:   20%02u-%02u-%02u (%s) %02u:%02u:%02u\r\n"
                "RTC Local: 20%02u-%02u-%02u (%s) %02u:%02u:%02u (TZ %+d min)\r\n",
                u.year, u.month, u.date, du, u.hour, u.min, u.sec,
                l.year, l.month, l.date, dl, l.hour, l.min, l.sec, off);
            telnet_send_str(fd, out);
        }
    } else if (strncmp(cmd, "rtc set ", 8) == 0) {
        int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0;
        if (sscanf(cmd + 8, "%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6 ||
            Y < 2000 || Y > 2099 || M < 1 || M > 12 || D < 1 || D > 31 ||
            h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) {
            telnet_send_str(fd, "Usage: rtc set YYYY-MM-DD HH:MM:SS  (UTC)\r\n");
        } else {
            RtcTime u = {};
            u.year = (uint8_t)(Y - 2000); u.month = (uint8_t)M; u.date = (uint8_t)D;
            u.hour = (uint8_t)h; u.min = (uint8_t)m; u.sec = (uint8_t)s;
            u.dow  = rtc_dow_from_date(Y, M, D);
            if (rtc_set(&u)) {
                snprintf(out, sizeof(out), "RTC set OK (UTC 20%02u-%02u-%02u %02u:%02u:%02u, dow=%u)\r\n",
                         u.year, u.month, u.date, u.hour, u.min, u.sec, (unsigned)u.dow);
                telnet_send_str(fd, out);
            } else {
                telnet_send_str(fd, "RTC set FAILED (I2C error)\r\n");
            }
        }
    } else if (strcmp(cmd, "rtc sync") == 0) {
        RtcTime u = {}; bool fix = false;
        if (!gps_get_datetime(&u, &fix) || !fix) {
            telnet_send_str(fd, "RTC sync: GPS has no fix.\r\n");
        } else if (!rtc_set(&u)) {
            telnet_send_str(fd, "RTC sync: DS3231 write failed.\r\n");
        } else {
            snprintf(out, sizeof(out), "RTC synced from GPS (UTC 20%02u-%02u-%02u %02u:%02u:%02u)\r\n",
                     u.year, u.month, u.date, u.hour, u.min, u.sec);
            telnet_send_str(fd, out);
        }
    } else if (strcmp(cmd, "gps") == 0) {
        GpsDiag gd = {};
        gps_get_diag(&gd);
        double lat = 0.0, lon = 0.0;
        bool fix = false;
        gps_get_location(&lat, &lon, &fix);
        RtcTime utc = {};
        bool have_utc = gps_get_datetime(&utc, NULL);
        snprintf(out, sizeof(out),
            "GPS UART1 (RX=GPIO%d @ %d baud):\r\n"
            "  rx_bytes=%lu  sentences=%lu  rmc=%lu  sats=%u  fix=%s\r\n"
            "  lat=%.6f  lon=%.6f  UTC=%02u:%02u:%02u 20%02u-%02u-%02u\r\n"
            "  last_nmea: %s\r\n",
            GPS_UART_RX, GPS_UART_BAUD,
            (unsigned long)gd.rx_bytes, (unsigned long)gd.sentences,
            (unsigned long)gd.rmc_count, (unsigned)gd.sats,
            fix ? "YES (A)" : "NO (V)",
            lat, lon,
            have_utc ? utc.hour : 0, have_utc ? utc.min : 0, have_utc ? utc.sec : 0,
            have_utc ? utc.year : 0, have_utc ? utc.month : 0, have_utc ? utc.date : 0,
            gd.last_nmea[0] ? gd.last_nmea : "(none)");
        telnet_send_str(fd, out);
    } else if (strcmp(cmd, "status") == 0) {
        EbikeLive live = EbikeData::instance().getLiveData();
        EbikeSettings st = EbikeData::instance().getSettings();
        SysMetrics sys = sys_metrics_get();
        GpsDiag gd = {};
        gps_get_diag(&gd);
        float tr = 0, pr = 0, hr = 0; uint8_t as = 0;
        bool rok = EbikeData::instance().resolveEnvData(&tr, &pr, &hr, &as);
        float lux = EbikeData::instance().getAmbientLux();
        RtcTime ru = {};
        char rtc_s[48] = "ERR";
        if (rtc_read(&ru)) {
            RtcTime rl = ru;
            rtc_add_minutes(&rl, EbikeData::instance().effectiveTzOffsetMin(ru));
            snprintf(rtc_s, sizeof(rtc_s), "20%02u-%02u-%02u %02u:%02u:%02u (UTC %02u:%02u)",
                     rl.year, rl.month, rl.date, rl.hour, rl.min, rl.sec, ru.hour, ru.min);
        }
        snprintf(out, sizeof(out),
            "Build: %s [%s] | Uptime: %lu s | Rst: %s | IP: %u.%u.%u.%u\r\n"
            "RTC: %s\r\n"
            "Batt: %.2f V (%u%%, %uS) | I=%.1f A | P=%.0f W | Spd=%.1f km/h | Mode=%u\r\n"
            "FET=%.1f C | Mot=%.1f C | VESC=%s | Disp=%s (up=%lus, rst=%s, bl=%u%%)\r\n"
            "ENV: %s (%.1f C, %.1f hPa, %.0f%%) | Lux: %.1f lx\r\n"
            "GPS: rx=%lu B, sent=%lu, sats=%u, fix=%s | BT_BTN=%s\r\n"
            "CPU: %.1f%% (C0:%.1f%% C1:%.1f%%, %lu tasks) | Int: %lu KB (min %lu) | PSRAM: %lu KB\r\n"
            "SD: %s (%.1f MB) | CAN err: tx=%lu rx=%lu bus=%lu\r\n",
            EBT_BUILD_STR, ebt_edition_tag(), (unsigned long)sys.uptime_s, ebt_reset_reason_str((uint8_t)esp_reset_reason()),
            s_sta_ip[0], s_sta_ip[1], s_sta_ip[2], s_sta_ip[3],
            rtc_s,
            live.voltage, (unsigned)live.battery_percent, (unsigned)st.battery_cells,
            live.current, live.power, live.speed_kmh, (unsigned)live.current_mode,
            live.temp_mosfet, live.temp_motor,
            vesc_online() ? "ONLINE" : "OFFLINE", screen_online() ? "ONLINE" : "OFFLINE",
            (unsigned long)display_uptime_s(), ebt_reset_reason_str(display_reset_reason()), (unsigned)display_brightness_pct(),
            rok ? "OK" : "NA", tr, pr, hr, lux,
            (unsigned long)gd.rx_bytes, (unsigned long)gd.sentences, (unsigned)gd.sats,
            gd.has_fix ? "YES" : "NO",
            gpio_get_level(PIN_LOWER_BT_EN) == 0 ? "PRESSED(0)" : "IDLE(1)",
            sys.cpu_pct, sys.cpu0_pct, sys.cpu1_pct, (unsigned long)sys.task_count,
            (unsigned long)(sys.heap_int / 1024), (unsigned long)(sys.heap_int_min / 1024),
            (unsigned long)(sys.psram_free / 1024),
            sd_mounted() ? (sd_get_error_code() != SD_ERR_NONE ? sd_get_error_str() : "MOUNTED") : "NO SD CARD",
            sys.sd_free_mb,
            (unsigned long)sys.can_tx_err, (unsigned long)sys.can_rx_err, (unsigned long)sys.can_bus_err);
        telnet_send_str(fd, out);
    } else if (strcmp(cmd, "top") == 0) {
        char *tbuf = (char *)malloc(3072);
        if (tbuf) {
            sys_metrics_format_top_text(tbuf, 3072);
            telnet_send_str(fd, tbuf);
            free(tbuf);
        } else {
            telnet_send_str(fd, "OOM\r\n");
        }
    } else if (strcmp(cmd, "snap") == 0 || strcmp(cmd, "snap sd") == 0) {
        DispSnapStats st = {};
        char err[96] = {};
        if (strcmp(cmd, "snap sd") == 0) {
            char fname[48] = {};
            if (disp_snap_save_sd(fname, sizeof(fname), true, &st, err, sizeof(err))) {
                snprintf(out, sizeof(out), "SNAP SD OK: /sdcard/%s (%lu B PNG, RLE %lu B, %u blks, %lu ms)\r\n",
                         fname, (unsigned long)st.png_bytes, (unsigned long)st.rle_bytes,
                         (unsigned)st.blocks, (unsigned long)st.total_ms);
            } else {
                snprintf(out, sizeof(out), "SNAP SD ERR: %s\r\n", err);
            }
        } else {
            uint8_t *png = NULL;
            size_t png_len = 0;
            if (disp_snap_capture_png(&png, &png_len, true, &st, err, sizeof(err))) {
                disp_snap_free_png(png);
                snprintf(out, sizeof(out), "SNAP OK: %ux%u PNG %lu B (RLE %lu B, %u blks, %u retries, CAN %lu + PNG %lu = %lu ms)\r\n"
                         "Hint: GET http://%u.%u.%u.%u/api/snap.png or 'snap sd'\r\n",
                         (unsigned)st.width, (unsigned)st.height, (unsigned long)st.png_bytes,
                         (unsigned long)st.rle_bytes, (unsigned)st.blocks, (unsigned)st.retries,
                         (unsigned long)st.can_ms, (unsigned long)st.png_ms, (unsigned long)st.total_ms,
                         s_sta_ip[0], s_sta_ip[1], s_sta_ip[2], s_sta_ip[3]);
            } else {
                snprintf(out, sizeof(out), "SNAP ERR: %s\r\n", err);
            }
        }
        telnet_send_str(fd, out);
    } else if (strncmp(cmd, "disp ", 5) == 0) {
        const char *arg = cmd + 5;
        char err[96] = {};
        bool ok = false;
        if (strncmp(arg, "btn ", 4) == 0) {
            const char *b = arg + 4;
            if (strcmp(b, "+") == 0)       ok = disp_snap_send_btn(EBT_BTN_PLUS,  EBT_BTN_SHORT, err, sizeof(err));
            else if (strcmp(b, "-") == 0)  ok = disp_snap_send_btn(EBT_BTN_MINUS, EBT_BTN_SHORT, err, sizeof(err));
            else if (strcmp(b, "m") == 0)  ok = disp_snap_send_btn(EBT_BTN_MODE,  EBT_BTN_SHORT, err, sizeof(err));
            else if (strcmp(b, "lm") == 0) ok = disp_snap_send_btn(EBT_BTN_MODE,  EBT_BTN_LONG,  err, sizeof(err));
            else if (strcmp(b, "l+") == 0) ok = disp_snap_send_btn(EBT_BTN_PLUS,  EBT_BTN_LONG,  err, sizeof(err));
            else if (strcmp(b, "l-") == 0) ok = disp_snap_send_btn(EBT_BTN_MINUS, EBT_BTN_LONG,  err, sizeof(err));
            else snprintf(err, sizeof(err), "usage: disp btn <+|-|m|lm|l+|l->");
        } else {
            ok = disp_snap_send_cmd(arg, err, sizeof(err));
        }
        snprintf(out, sizeof(out), ok ? "DISP OK: '%s'\r\n" : "DISP ERR: %s\r\n", ok ? arg : err);
        telnet_send_str(fd, out);
    } else if (strcmp(cmd, "env") == 0) {
        float tl = 0, pl = 0, hl = 0, td = 0, pd = 0, hd = 0;
        bool lok = bme280_get_data(&tl, &pl, &hl);
        bool dok = EbikeData::instance().getDispEnv(&td, &pd, &hd);
        float lux = EbikeData::instance().getAmbientLux();
        snprintf(out, sizeof(out),
            "ENV mode=%u | Disp: %s (%.1fC %.1fhPa %.0f%%) | Lwr: %s (%.1fC %.1fhPa %.0f%%) | Lux: %.1f\r\n",
            (unsigned)EbikeData::instance().getEnvSource(),
            dok ? "OK" : "NA", td, pd, hd,
            lok ? "OK" : "NA", tl, pl, hl, lux);
        telnet_send_str(fd, out);
    } else if (strcmp(cmd, "pas") == 0) {
        PasDiag d = PasSensor::instance().getDiag();
        snprintf(out, sizeof(out),
            "PAS GPIO%d=%u (%s) | edges=%lu pulses=%lu noise=%lu glitches(<200us)=%lu\r\n"
            "  last LOW=%lu us (%.2f ms) | HIGH=%lu us (%.2f ms) | T=%lu us | dutyL=%.1f%% | %.1f RPM (%u mag)\r\n"
            "  Subcommands: pas scope | pas stop | pas clear | pas dump\r\n",
            PIN_PAS, (unsigned)d.gpio_level, d.active ? "PEDALING" : "idle",
            (unsigned long)d.edge_seq, (unsigned long)d.pulses,
            (unsigned long)d.noise, (unsigned long)d.glitches,
            (unsigned long)d.last_low_us, d.last_low_us / 1000.0f,
            (unsigned long)d.last_high_us, d.last_high_us / 1000.0f,
            (unsigned long)d.last_period_us, d.duty_low_pct, d.cadence_rpm, (unsigned)d.magnets);
        telnet_send_str(fd, out);
    } else if (strcmp(cmd, "pas clear") == 0) {
        PasSensor::instance().clearCapture();
        s_telnet_pas_seq = 0;
        s_telnet_pas_low_us = 0;
        telnet_send_str(fd, "PAS capture buffer cleared.\r\n");
    } else if (strcmp(cmd, "pas scope") == 0) {
        PasDiag d = PasSensor::instance().getDiag();
        s_telnet_pas_seq = d.edge_seq;
        s_telnet_pas_low_us = d.last_low_us;
        s_telnet_pas_stream = true;
        telnet_send_str(fd, "PAS live scope ON (ANYEDGE, 200us glitch filter). Spin pedals! Press Ctrl+C or type 'pas stop' to end.\r\n");
    } else if (strcmp(cmd, "pas stop") == 0) {
        s_telnet_pas_stream = false;
        telnet_send_str(fd, "PAS live scope OFF.\r\n");
    } else if (strcmp(cmd, "pas dump") == 0) {
        static PasEdge dump_buf[64];
        uint32_t total = 0;
        size_t n = PasSensor::instance().getRecentEdges(dump_buf, 64, &total);
        uint32_t start = total - (uint32_t)n;
        telnet_send_str(fd, "seq,ts_us,new_level,prev_state,prev_dur_us\r\n");
        for (size_t i = 0; i < n; i++) {
            snprintf(out, sizeof(out), "%lu,%llu,%u,%s,%lu\r\n",
                     (unsigned long)(start + i + 1),
                     (unsigned long long)dump_buf[i].ts_us,
                     (unsigned)dump_buf[i].level,
                     (dump_buf[i].level == 1) ? "LOW" : "HIGH",
                     (unsigned long)dump_buf[i].dt_us);
            telnet_send_str(fd, out);
        }
        snprintf(out, sizeof(out), "--- %u edges dumped (total=%lu) ---\r\n",
                 (unsigned)n, (unsigned long)total);
        telnet_send_str(fd, out);
    } else if (strcmp(cmd, "log on") == 0) {
        esp_log_level_set("GPS", ESP_LOG_INFO);
        s_telnet_log_stream = true;
        telnet_send_str(fd, "Live log stream ON (GPS=INFO). Press Ctrl+C or type 'log off' to stop.\r\n");
    } else if (strcmp(cmd, "log off") == 0) {
        s_telnet_log_stream = false;
        esp_log_level_set("GPS", ESP_LOG_WARN);
        telnet_send_str(fd, "Live log stream OFF.\r\n");
    } else if (strcmp(cmd, "wled") == 0 || strncmp(cmd, "wled ", 5) == 0) {
        EbikeData &d = EbikeData::instance();
        EbikeSettings st = d.getSettings();
        if (strncmp(cmd, "wled swap ", 10) == 0) {
            st.wled_swap = (atoi(cmd + 10) != 0) ? 1 : 0;
            d.setWledConfig(st.wled1_mode, st.wled1_count, st.wled1_bright,
                            st.wled2_mode, st.wled2_count, st.wled2_bright, st.wled2_zigzag, st.wled_swap);
            d.saveSettings();
            st = d.getSettings();
            ws2812_cfg_t wcfg = {
                .wled1_mode = st.wled1_mode, .wled1_count = st.wled1_count, .wled1_bright = st.wled1_bright,
                .wled2_mode = st.wled2_mode, .wled2_count = st.wled2_count, .wled2_bright = st.wled2_bright,
                .wled2_zigzag = st.wled2_zigzag, .wled_swap = st.wled_swap,
            };
            ws2812_set_config(&wcfg);
        } else if (strncmp(cmd, "wled ", 5) == 0) {
            int ch = 0, m = -1, cnt = -1, br = -1;
            int got = sscanf(cmd + 5, "%d %d %d %d", &ch, &m, &cnt, &br);
            if (got >= 2 && (ch == 1 || ch == 2)) {
                if (ch == 1) {
                    if (m >= 0)   st.wled1_mode   = (uint8_t)m;
                    if (cnt >= 1) st.wled1_count  = (uint8_t)cnt;
                    if (br >= 5)  st.wled1_bright = (uint8_t)br;
                } else {
                    if (m >= 0)   st.wled2_mode   = (uint8_t)m;
                    if (cnt >= 1) st.wled2_count  = (uint8_t)cnt;
                    if (br >= 5)  st.wled2_bright = (uint8_t)br;
                }
                d.setWledConfig(st.wled1_mode, st.wled1_count, st.wled1_bright,
                                st.wled2_mode, st.wled2_count, st.wled2_bright, st.wled2_zigzag, st.wled_swap);
                d.saveSettings();
                st = d.getSettings();
                ws2812_cfg_t wcfg = {
                    .wled1_mode = st.wled1_mode, .wled1_count = st.wled1_count, .wled1_bright = st.wled1_bright,
                    .wled2_mode = st.wled2_mode, .wled2_count = st.wled2_count, .wled2_bright = st.wled2_bright,
                    .wled2_zigzag = st.wled2_zigzag, .wled_swap = st.wled_swap,
                };
                ws2812_set_config(&wcfg);
            }
        }
        static const char *W1N[] = { "OFF", "STATIC", "RAINBOW", "GARLAND", "BREATHE" };
        static const char *W2N[] = { "OFF", "MATRIX_8x8", "SIMPLE_TAIL" };
        snprintf(out, sizeof(out),
            "WLED1 (GPIO%d): mode=%u(%s) leds=%u bright=%u%%\r\n"
            "WLED2 (GPIO%d): mode=%u(%s) leds=%u bright=%u%% zigzag=%u | swap=%u\r\n"
            "Power budget: est ~%u mA / %u mA cap (max bright 50%%)\r\n"
            "Usage: wled <1|2> <mode> [count] [bright%%] | wled swap <0|1>\r\n"
            "  WLED1 modes: 0=off 1=static 2=rainbow 3=garland 4=breathe\r\n"
            "  WLED2 modes: 0=off 1=matrix_8x8(heart/brake/turn) 2=simple_tail\r\n",
            st.wled_swap ? (int)PIN_WLED2 : (int)PIN_WLED1,
            (unsigned)st.wled1_mode, W1N[st.wled1_mode <= 4 ? st.wled1_mode : 0],
            (unsigned)st.wled1_count, (unsigned)st.wled1_bright,
            st.wled_swap ? (int)PIN_WLED1 : (int)PIN_WLED2,
            (unsigned)st.wled2_mode, W2N[st.wled2_mode <= 2 ? st.wled2_mode : 0],
            (unsigned)st.wled2_count, (unsigned)st.wled2_bright, (unsigned)st.wled2_zigzag, (unsigned)st.wled_swap,
            (unsigned)ws2812_get_est_ma(), (unsigned)WS2812_POWER_BUDGET_MA);
        telnet_send_str(fd, out);
    } else if (strcmp(cmd, "reboot") == 0) {
        telnet_send_str(fd, "Saving & rebooting...\r\n");
        EbikeData::instance().saveSettings();
        EbikeData::instance().saveStats();
        sd_log_close();
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    } else if (cmd[0] != '\0') {
        telnet_send_str(fd, "Unknown cmd. Try: help | status | top | snap [sd] | disp <cmd> | rtc | gps | env | pas | log on/off | reboot | quit\r\n");
    }
}

static void telnet_task(void *arg)
{
    int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (srv < 0) { s_telnet_task = NULL; vTaskDelete(NULL); }

    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(23);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(srv, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(srv, 2) < 0) {
        close(srv);
        s_telnet_task = NULL;
        vTaskDelete(NULL);
    }

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ESP_LOGI(TAG, "TCP Debug Console listening on port 23");

    int pending_cli = -1;
    while (s_sta_up) {
        int cli = -1;
        if (pending_cli >= 0) {
            cli = pending_cli;
            pending_cli = -1;
        } else {
            struct sockaddr_in from = {};
            socklen_t flen = sizeof(from);
            cli = accept(srv, (struct sockaddr *)&from, &flen);
            if (cli < 0) continue;
        }

        // TCP keepalive: виявляє "напіввідкритий" (half-open) сокет за ~30 с після обриву Wi-Fi/сну ПК
        int ka_en = 1, ka_idle = 15, ka_intvl = 5, ka_cnt = 3, nodelay = 1;
        setsockopt(cli, SOL_SOCKET,  SO_KEEPALIVE,  &ka_en,    sizeof(ka_en));
        setsockopt(cli, IPPROTO_TCP, TCP_KEEPIDLE,  &ka_idle,  sizeof(ka_idle));
        setsockopt(cli, IPPROTO_TCP, TCP_KEEPINTVL, &ka_intvl, sizeof(ka_intvl));
        setsockopt(cli, IPPROTO_TCP, TCP_KEEPCNT,   &ka_cnt,   sizeof(ka_cnt));
        setsockopt(cli, IPPROTO_TCP, TCP_NODELAY,   &nodelay,  sizeof(nodelay));

        struct timeval cli_tv = { .tv_sec = 0, .tv_usec = 50000 }; // 50 мс страховка
        setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, &cli_tv, sizeof(cli_tv));
        if (!s_telnet_log_mux) s_telnet_log_mux = xSemaphoreCreateMutex();
        if (!s_telnet_log_buf) s_telnet_log_buf = xStreamBufferCreate(4096, 1);
        if (s_telnet_log_buf)  xStreamBufferReset(s_telnet_log_buf);
        s_telnet_log_stream = false;
        s_telnet_pas_stream = false;
        if (!s_orig_vprintf) s_orig_vprintf = esp_log_set_vprintf(telnet_vprintf_hook);

        telnet_send_str(cli,
            "\r\n=== ebiketerm Lower Wi-Fi Debug (port 23) ===\r\n"
            "Commands: status | top | snap [sd] | disp <cmd> | rtc [get|set|sync] | gps | env | pas | log on/off | reboot | quit\r\n"
            "Press Ctrl+C anytime to stop live streams.\r\n> ");

        static char line[128];
        int len = 0;
        int iac_state = 0; // 0=normal, 1=got IAC (0xFF), 2=skip option byte (WILL/WONT/DO/DONT)
        static char drain[256];
        int64_t last_rx_us = esp_timer_get_time();
        const int64_t IDLE_TIMEOUT_US = 600LL * 1000000LL; // 10 хв бездіяльності (коли нема стрімів)

        while (s_sta_up) {
            if (s_telnet_pas_stream) {
                telnet_drain_pas(cli);
            }
            if (s_telnet_log_stream && s_telnet_log_buf) {
                size_t got;
                bool send_err = false;
                while ((got = xStreamBufferReceive(s_telnet_log_buf, drain, sizeof(drain), 0)) > 0) {
                    if (send(cli, drain, got, MSG_DONTWAIT) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                        send_err = true;
                        break;
                    }
                }
                if (send_err) break;
            }

            // Слухаємо ОДНОЧАСНО клієнта (cli) і серверний сокет (srv):
            // якщо прийшло нове підключення, стару (можливо завислу) сесію коректно закриваємо.
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(cli, &rfds);
            FD_SET(srv, &rfds);
            int maxfd = (cli > srv) ? cli : srv;
            struct timeval sel_tv = { .tv_sec = 0, .tv_usec = 50000 }; // 50 мс
            int sr = select(maxfd + 1, &rfds, NULL, NULL, &sel_tv);
            if (sr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (sr == 0) {
                if (!s_telnet_log_stream && !s_telnet_pas_stream &&
                    (esp_timer_get_time() - last_rx_us) > IDLE_TIMEOUT_US) {
                    const char *msg = "\r\nIdle timeout (10m), closing.\r\n";
                    send(cli, msg, strlen(msg), MSG_DONTWAIT);
                    ESP_LOGI(TAG, "Telnet idle timeout — closing session");
                    break;
                }
                continue;
            }
            if (FD_ISSET(srv, &rfds)) {
                struct sockaddr_in nfrom = {};
                socklen_t nflen = sizeof(nfrom);
                int ncli = accept(srv, (struct sockaddr *)&nfrom, &nflen);
                if (ncli >= 0) {
                    const char *msg = "\r\nSession preempted by new connection.\r\n";
                    send(cli, msg, strlen(msg), MSG_DONTWAIT);
                    ESP_LOGI(TAG, "Telnet: new client connected, preempting old session");
                    pending_cli = ncli;
                    break;
                }
            }
            if (!FD_ISSET(cli, &rfds)) continue;

            char rx[64];
            int n = recv(cli, rx, sizeof(rx), 0);
            if (n == 0) break;
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
                break;
            }
            last_rx_us = esp_timer_get_time();
            bool quit = false;
            for (int i = 0; i < n; i++) {
                uint8_t u = (uint8_t)rx[i];
                // Обробка керуючих Telnet IAC послідовностей (RFC 854), вкл. IAC IP (0xFF 0xF4 = Ctrl+C)
                if (iac_state == 1) {
                    if (u == 0xF4) { // IAC IP (Interrupt Process)
                        iac_state = 0;
                        bool had_stream = telnet_stop_active_streams();
                        len = 0;
                        telnet_send_str(cli, had_stream ? "\r\n^C (stopped)\r\n> " : "^C\r\n> ");
                        continue;
                    } else if (u >= 0xFB && u <= 0xFE) { // WILL/WONT/DO/DONT -> пропустити 1 байт опції
                        iac_state = 2;
                        continue;
                    }
                    iac_state = 0;
                    continue;
                } else if (iac_state == 2) {
                    iac_state = 0;
                    continue;
                }
                if (u == 0xFF) { // IAC
                    iac_state = 1;
                    continue;
                }

                // Raw Ctrl+C (ETX, 0x03) — універсальна зупинка безперервних команд або скасування рядка
                if (u == 0x03) {
                    bool had_stream = telnet_stop_active_streams();
                    len = 0;
                    telnet_send_str(cli, had_stream ? "\r\n^C (stopped)\r\n> " : "^C\r\n> ");
                    continue;
                }

                // Backspace / DEL
                if (u == 0x08 || u == 0x7F) {
                    if (len > 0) len--;
                    continue;
                }

                char c = (char)u;
                if (c == '\r' || c == '\n') {
                    if (len > 0) {
                        line[len] = '\0';
                        if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) { quit = true; break; }
                        telnet_handle_cmd(cli, line);
                        telnet_send_str(cli, "> ");
                        len = 0;
                    }
                } else if (c >= 0x20 && c < 0x7F && len < (int)sizeof(line) - 1) {
                    line[len++] = c;
                }
            }
            if (quit) break;
        }

        telnet_stop_active_streams();
        if (s_orig_vprintf) {
            esp_log_set_vprintf(s_orig_vprintf);
            s_orig_vprintf = NULL;
        }
        close(cli);
    }

    if (pending_cli >= 0) close(pending_cli);
    close(srv);
    s_telnet_task = NULL;
    vTaskDelete(NULL);
}

static void wifi_sta_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_sta_up) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_sta_has_ip = false;
        memset(s_sta_ip, 0, sizeof(s_sta_ip));
        if (s_sta_up) {
            ESP_LOGW(TAG, "STA disconnected, retrying...");
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        uint32_t ip = ev->ip_info.ip.addr;
        s_sta_ip[0] = (uint8_t)(ip & 0xFF);
        s_sta_ip[1] = (uint8_t)((ip >> 8) & 0xFF);
        s_sta_ip[2] = (uint8_t)((ip >> 16) & 0xFF);
        s_sta_ip[3] = (uint8_t)((ip >> 24) & 0xFF);
        s_sta_has_ip = true;
        ESP_LOGI(TAG, "Wi-Fi STA connected! IP: %u.%u.%u.%u (HTTP :80, Debug TCP :23)",
                 s_sta_ip[0], s_sta_ip[1], s_sta_ip[2], s_sta_ip[3]);
    }
}

static void wifi_ensure_init(void)
{
    if (s_wifi_init) return;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif_ap = esp_netif_create_default_wifi_ap();
    s_netif_sta = esp_netif_create_default_wifi_sta();

    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));
    s_wifi_init = true;
}

void portal_start(void)
{
    if (s_up) return;
    if (s_sta_up) wifi_sta_stop();

    creds_load();
    wifi_ensure_init();

    wifi_config_t wc = {};
    strlcpy((char *)wc.ap.ssid, s_ssid, sizeof(wc.ap.ssid));
    wc.ap.ssid_len       = strlen((char *)wc.ap.ssid);
    wc.ap.channel        = PORTAL_CHAN;
    wc.ap.max_connection = PORTAL_MAXC;
    if (strlen(s_pass) >= 8) {
        strlcpy((char *)wc.ap.password, s_pass, sizeof(wc.ap.password));
        wc.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        wc.ap.authmode = WIFI_AUTH_OPEN;
    }

    // Радіо зараз стартуватиме — просимо драйв помовчати: PHY-калібрування дає
    // струмові кидки, які наводяться на CAN.
    s_settle_until_us = esp_timer_get_time() + 2000000;   // +2 с

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());

    esp_wifi_set_max_tx_power(34);      // ~8.5 dBm: телефон поруч, наводок менше
    esp_wifi_set_ps(WIFI_PS_NONE);      // без засинань радіо -> без зайвих транзієнтів

    httpd_up();

    // Лог на паузу: поки портал живий, писати нема чого (стоїмо, тяга заблокована),
    // зате всі файли на карті лишаються закритими й цілими — їх можна віддавати.
    sd_log_pause();

    s_up = true;   // ставимо ДО старту dns_task: його цикл крутиться, поки portal_is_up()
    if (!s_dns_task) {
        xTaskCreatePinnedToCore(dns_task, "portal_dns", 3072, NULL, 4, &s_dns_task, 0);
    }

    s_settle_until_us = esp_timer_get_time() + 500000;
    ESP_LOGI(TAG, "AP \"%s\" піднято -> http://192.168.4.1", s_ssid);
}

void portal_stop(void)
{
    if (!s_up) return;

    httpd_down();
    sd_log_resume();          // наступний рядок піде вже в НОВИЙ файл
    s_settle_until_us = esp_timer_get_time() + 1000000;
    esp_wifi_stop();          // стек лишаємо ініціалізованим (швидший повторний старт)
    s_settle_until_us = esp_timer_get_time() + 500000;

    s_up = false;
    ESP_LOGI(TAG, "AP погашено");
}

bool portal_is_up(void) { return s_up; }

bool portal_radio_settling(void) { return esp_timer_get_time() < s_settle_until_us; }

void wifi_sta_start(void)
{
    if (s_sta_up) return;
    if (s_up) portal_stop();

    creds_load();
    if (s_sta_ssid[0] == '\0') {
        ESP_LOGW(TAG, "Wi-Fi STA: SSID не задано! Задай у веб-порталі або CLI: wifi sta set <ssid> <pass>");
        return;
    }

    wifi_ensure_init();

    if (!s_sta_events_reg) {
        ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_sta_event_handler, NULL));
        ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_sta_event_handler, NULL));
        s_sta_events_reg = true;
    }

    wifi_config_t wc = {};
    strlcpy((char *)wc.sta.ssid, s_sta_ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, s_sta_pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = (s_sta_pass[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    s_sta_has_ip = false;
    memset(s_sta_ip, 0, sizeof(s_sta_ip));
    s_sta_up = true;

    s_settle_until_us = esp_timer_get_time() + 2000000;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    // WIFI_PS_MIN_MODEM обов'язковий для коректного співіснування BLE + Wi-Fi (SW Coex)
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);

    httpd_up();
    if (!s_telnet_task) {
        xTaskCreatePinnedToCore(telnet_task, "wifi_dbg", 5120, NULL, 3, &s_telnet_task, 0);
    }

    s_settle_until_us = esp_timer_get_time() + 500000;
    ESP_LOGI(TAG, "Wi-Fi STA підключення до \"%s\"...", s_sta_ssid);
}

void wifi_sta_stop(void)
{
    if (!s_sta_up) return;
    s_sta_up = false;
    s_sta_has_ip = false;
    memset(s_sta_ip, 0, sizeof(s_sta_ip));

    httpd_down();
    s_settle_until_us = esp_timer_get_time() + 1000000;
    esp_wifi_disconnect();
    esp_wifi_stop();
    s_settle_until_us = esp_timer_get_time() + 500000;
    ESP_LOGI(TAG, "Wi-Fi STA вимкнено");
}

bool wifi_sta_is_up(void) { return s_sta_up; }
bool wifi_sta_has_ip(void) { return s_sta_up && s_sta_has_ip; }
void wifi_sta_get_ip(uint8_t out_ip[4]) {
    if (!out_ip) return;
    if (s_sta_up && s_sta_has_ip) memcpy(out_ip, s_sta_ip, 4);
    else memset(out_ip, 0, 4);
}