#include "cli_console.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#include "ebike_data.h"
#include "can_link.h"
#include "speed_sensor.h"
#include "pas_sensor.h"
#include "ws2812.h"
#include "portal.h"
#include "vesc_id.h"
#include "sd_storage.h"
#include "bme280.h"
#include "bmi160.h"
#include "gps.h"
#include "rtc_ds3231.h"
#include "build_info.h"
#include "sys_metrics.h"
#include "disp_snap.h"
#include "ebt_enums.h"
#include "ebt_edition.h"
#include "driver/rtc_io.h"
#include "ble_server.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "driver/twai.h"
#include "linenoise/linenoise.h"

static const char *TAG = "CLI";
static esp_console_repl_t *s_repl = NULL;

// ── Захисний інтерлок: блокування критичних дій під час руху (> 1.0 км/год) ──
static bool check_safety_stationary(const char *op_name)
{
    float live_speed = EbikeData::instance().getLiveData().speed_kmh;
    float hall_speed = SpeedSensor::instance().getSpeedKmh();
    float max_spd = (hall_speed > live_speed) ? hall_speed : live_speed;
    if (max_spd > 1.0f) {
        printf("\n\033[1;31m[SAFETY INTERLOCK REJECT]\033[0m Operation '%s' is prohibited while vehicle is in motion!\n", op_name);
        printf("  Detected speed: %.1f km/h (safety limit: 1.0 km/h)\n", max_spd);
        printf("  Please come to a complete stop first.\n\n");
        return false;
    }
    return true;
}

// ── Команда: status ──────────────────────────────────────────────────────────
static int cmd_status(int argc, char **argv)
{
    EbikeLive live = EbikeData::instance().getLiveData();
    EbikeSettings settings = EbikeData::instance().getSettings();
    EbikeStats stats = EbikeData::instance().getStats();

    uint16_t hw_v = lower_hw_get_ver();
    printf("\n\033[1;36m=== EBIKETERM LOWER TELEMETRY & DIAGNOSTICS ===\033[0m\n");
    printf("Build: %s [%s] | HW: v%u.%u | Uptime: %lld s | Reset: %s\n",
           EBT_BUILD_STR, ebt_edition_tag(), hw_v / 10, hw_v % 10,
           (long long)(esp_timer_get_time() / 1000000ULL),
           ebt_reset_reason_str((uint8_t)esp_reset_reason()));
    printf("--------------------------------------------------\n");

    // Режим та швидкість
    static const char *mode_names[] = { "0 (Neutral)", "1 (Eco)", "2 (City)", "3 (Tour)", "4 (Sport)", "5 (Boost/FW)" };
    const char *cur_mode_str = (live.current_mode <= 5) ? mode_names[live.current_mode] : "Unknown";
    printf("\033[1m[DRIVE]\033[0m Mode: %s | Speed: %.1f km/h (Sensor: %.1f km/h)\n",
           cur_mode_str, live.speed_kmh, SpeedSensor::instance().getSpeedKmh());
    printf("        ERPM: %.0f | RPM: %.0f | Duty: %.1f%% | PAS: %s (%.1f rpm)\n",
           live.erpm, live.rpm, live.duty * 100.0f,
           live.pas_active ? "ACTIVE" : "idle", live.pas_cadence_rpm);

    // Батарея та потужність
    printf("\033[1m[POWER]\033[0m Batt: %.2f V (%d%%, %dS) | Current: %.2f A | Power: %.1f W\n",
           live.voltage, live.battery_percent, settings.battery_cells, live.current, live.power);

    // Температури та довкілля
    static const char *env_mode_names[] = { "Auto", "Display", "Lower", "Mean" };
    static const char *env_badges[]     = { "NA", "[D]", "[L]", "[M]" };
    float tr = 0.0f, pr = 0.0f, hr = 0.0f;
    uint8_t active_src = EBT_ENV_ACTIVE_NONE;
    bool res_ok = EbikeData::instance().resolveEnvData(&tr, &pr, &hr, &active_src);
    float tl = 0.0f, pl = 0.0f, hl = 0.0f;
    bool lwr_ok = bme280_get_data(&tl, &pl, &hl);
    float td = 0.0f, pd = 0.0f, hd = 0.0f;
    bool disp_ok = EbikeData::instance().getDispEnv(&td, &pd, &hd);
    float lux = EbikeData::instance().getAmbientLux();
    uint8_t env_mode = settings.env_source <= 3 ? settings.env_source : 0;

    printf("\033[1m[THERM]\033[0m MOSFET: %.1f C | Motor: %.1f C\n", live.temp_mosfet, live.temp_motor);
    printf("\033[1m[ENV]  \033[0m Mode: %s | Active %s: ", env_mode_names[env_mode], env_badges[active_src <= 3 ? active_src : 0]);
    if (res_ok) printf("%.1f C, %.1f hPa, %.1f%%", tr, pr, hr);
    else        printf("NA");
    printf(" | Lux: ");
    if (lux >= 0.0f) printf("%.1f lx\n", lux);
    else             printf("NA\n");
    printf("        Display: ");
    if (disp_ok) printf("%.1f C, %.1f hPa, %.1f%%", td, pd, hd);
    else         printf("NA");
    printf(" | Lower: ");
    if (lwr_ok)  printf("%.1f C, %.1f hPa, %.1f%%\n", tl, pl, hl);
    else         printf("NA\n");

    // IMU
    bmi160_data_t imu;
    if (bmi160_get_data(&imu)) {
        printf("\033[1m[IMU]  \033[0m Acc: [%+.2f, %+.2f, %+.2f] g | Gyro: [%+.1f, %+.1f, %+.1f] dps\n",
               imu.ax, imu.ay, imu.az, imu.gx, imu.gy, imu.gz);
    } else {
        printf("\033[1m[IMU]  \033[0m BMI160 offline / not detected\n");
    }

    // Одометрія
    printf("\033[1m[ODO]  \033[0m Total ODO: %.2f km | Trip: %.2f km | Energy: %.1f Wh (%.1f Wh/km) | Ride: %u min\n",
           stats.total_odo_km, stats.trip_km, stats.trip_wh,
           (stats.trip_km > 0.05) ? (float)(stats.trip_wh / stats.trip_km) : 0.0f,
           live.trip_min);

    // Світло та індикація
    static const char *turn_str[] = { "OFF", "LEFT", "RIGHT", "HAZARD" };
    int t_act = turn_active();
    const char *turn_desc = (t_act >= 0 && t_act <= 3) ? turn_str[t_act] : "UNK";
    printf("\033[1m[LIGHT]\033[0m Low Beam (default): %s | High Beam: %s | Stop: %s | Turn: %s | RGB: (%d, %d, %d)\n",
           headlight_is_on() ? "ON" : "OFF",
           headlight_high_is_on() ? "ON" : "OFF",
           stoplight_is_on() ? "ON" : "OFF",
           turn_desc,
           settings.ws2812_r, settings.ws2812_g, settings.ws2812_b);

    // GPS & RTC
    double lat = 0, lon = 0;
    bool gps_fix = false;
    bool has_coords = gps_get_location(&lat, &lon, &gps_fix);
    RtcTime gps_utc = {};
    bool has_time = gps_get_datetime(&gps_utc, NULL);

    printf("\033[1m[NAV]  \033[0m GPS Fix: %s", gps_fix ? "\033[32mYES\033[0m" : "\033[33mNO\033[0m");
    if (has_coords && (lat != 0.0 || lon != 0.0)) {
        printf(" (Lat: %.6f, Lon: %.6f)", lat, lon);
    }
    if (has_time) {
        printf(" | GPS UTC: %02d:%02d:%02d", gps_utc.hour, gps_utc.min, gps_utc.sec);
    }

    RtcTime rtc = {};
    bool rtc_ok = rtc_read(&rtc);
    if (rtc_ok) {
        int off = EbikeData::instance().effectiveTzOffsetMin(rtc);
        RtcTime local = rtc;
        rtc_add_minutes(&local, off);
        char tz_buf[20];
        if (off % 60 == 0) {
            snprintf(tz_buf, sizeof(tz_buf), "GMT%+d", off / 60);
        } else {
            snprintf(tz_buf, sizeof(tz_buf), "GMT%+d:%02d", off / 60, abs(off % 60));
        }
        printf(" | RTC: %04d-%02d-%02d %02d:%02d:%02d UTC (Local: %02d:%02d:%02d %s)\n",
               rtc.year + 2000, rtc.month, rtc.date, rtc.hour, rtc.min, rtc.sec,
               local.hour, local.min, local.sec, tz_buf);
    } else {
        printf(" | RTC: (read error / offline)\n");
    }

    // Зв'язок і система
    const vesc_id_t *vid = vesc_id_get();
    printf("\033[1m[COMM] \033[0m VESC: %s", vesc_online() ? "\033[32mONLINE\033[0m" : "\033[31mOFFLINE\033[0m");
    if (vid && vid->valid) {
        printf(" (HW: %s, FW: %d.%02d)", vid->hw_name, vid->fw_major, vid->fw_minor);
    }
    printf(" | Display: %s (up=%lus, rst=%s, bl=%u%%) | Portal AP: %s\n",
           screen_online() ? "\033[32mONLINE\033[0m" : "\033[33mOFFLINE\033[0m",
           (unsigned long)display_uptime_s(), ebt_reset_reason_str(display_reset_reason()), (unsigned)display_brightness_pct(),
           portal_is_up() ? "\033[32mUP\033[0m" : "down");

    // Пам'ять, навантаження та SD
    SysMetrics sys = sys_metrics_get();
    printf("\033[1m[SYS]  \033[0m CPU: %.1f%% (C0: %.1f%% / C1: %.1f%%, %lu tasks) | Int: %lu B (min: %lu B) | PSRAM: %lu B\n",
           sys.cpu_pct, sys.cpu0_pct, sys.cpu1_pct, (unsigned long)sys.task_count,
           (unsigned long)sys.heap_int, (unsigned long)sys.heap_int_min, (unsigned long)sys.psram_free);
    printf("        Heap: %lu B (min: %lu B) | SD: %s (free: %.1f MB) | CAN: tx=%lu rx=%lu bus=%lu missed=%lu\n",
           (unsigned long)sys.heap_free, (unsigned long)sys.heap_min,
           sd_mounted() ? (sd_get_error_code() != SD_ERR_NONE ? sd_get_error_str() : "MOUNTED") : "NO SD CARD",
           sys.sd_free_mb,
           (unsigned long)sys.can_tx_err, (unsigned long)sys.can_rx_err, (unsigned long)sys.can_bus_err, (unsigned long)sys.can_rx_missed);
    printf("--------------------------------------------------\n\n");
    fflush(stdout);
    return 0;
}

// ── Команда: mode <0..5> ─────────────────────────────────────────────────────
static int cmd_mode(int argc, char **argv)
{
    if (argc < 2) {
        uint8_t cur = EbikeData::instance().getMode();
        printf("Current ride mode: %d\nUsage: mode <0..5>\n", cur);
        return 0;
    }
    int m = atoi(argv[1]);
    if (m < 0 || m > 5) {
        printf("Error: invalid mode index %d. Allowed range: 0 (Neutral) to 5 (Boost).\n", m);
        return 1;
    }
    if (!check_safety_stationary("mode")) {
        return 1;
    }
    EbikeData::instance().setMode((uint8_t)m);
    printf("Ride mode changed to %d.\n", m);
    return 0;
}

// ── Команда: light <low|high|off> ───────────────────────────────────────────
static int cmd_light(int argc, char **argv)
{
    if (argc < 2) {
        printf("Headlight: Low=%s, High=%s\nUsage: light <low|high|off>\n",
               headlight_is_on() ? "ON" : "OFF",
               headlight_high_is_on() ? "ON" : "OFF");
        return 0;
    }
    if (strcasecmp(argv[1], "low") == 0) {
        headlight_set(true);
        headlight_high_set(false);
        printf("Headlight: LOW beam ON, high beam OFF\n");
    } else if (strcasecmp(argv[1], "high") == 0) {
        headlight_set(true);
        headlight_high_set(true);
        printf("Headlight: HIGH beam ON (both low & high active)\n");
    } else if (strcasecmp(argv[1], "off") == 0) {
        headlight_high_set(false);
        headlight_set(false);
        printf("Headlight: OFF\n");
    } else {
        printf("Usage: light <low|high|off>\n");
        return 1;
    }
    return 0;
}

// ── Команда: turn <off|l|r|both> ────────────────────────────────────────────
static int cmd_turn(int argc, char **argv)
{
    if (argc < 2) {
        static const char *names[] = { "OFF", "LEFT", "RIGHT", "BOTH/HAZARD" };
        int act = turn_active();
        printf("Turn indicator: %s\nUsage: turn <off|l|r|both>\n",
               (act >= 0 && act <= 3) ? names[act] : "UNK");
        return 0;
    }
    if (strcasecmp(argv[1], "off") == 0 || strcmp(argv[1], "0") == 0) {
        turn_set(0);
        printf("Turn indicators: OFF\n");
    } else if (strcasecmp(argv[1], "l") == 0 || strcasecmp(argv[1], "left") == 0 || strcmp(argv[1], "1") == 0) {
        turn_set(1);
        printf("Turn indicators: LEFT\n");
    } else if (strcasecmp(argv[1], "r") == 0 || strcasecmp(argv[1], "right") == 0 || strcmp(argv[1], "2") == 0) {
        turn_set(2);
        printf("Turn indicators: RIGHT\n");
    } else if (strcasecmp(argv[1], "both") == 0 || strcasecmp(argv[1], "hazard") == 0 || strcmp(argv[1], "3") == 0) {
        turn_set(3);
        printf("Turn indicators: BOTH (HAZARD)\n");
    } else {
        printf("Usage: turn <off|l|r|both>\n");
        return 1;
    }
    return 0;
}

// ── Команда: stop <on|off> ──────────────────────────────────────────────────
static int cmd_stop(int argc, char **argv)
{
    if (argc < 2) {
        printf("Stop light: %s\nUsage: stop <on|off>\n", stoplight_is_on() ? "ON" : "OFF");
        return 0;
    }
    if (strcasecmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) {
        stoplight_set(true);
        printf("Stop light: ON\n");
    } else if (strcasecmp(argv[1], "off") == 0 || strcmp(argv[1], "0") == 0) {
        stoplight_set(false);
        printf("Stop light: OFF\n");
    } else {
        printf("Usage: stop <on|off>\n");
        return 1;
    }
    return 0;
}

// ── Команда: ws2812 [r] [g] [b] ─────────────────────────────────────────────
static int cmd_ws2812(int argc, char **argv)
{
    uint8_t cur_r = 0, cur_g = 0, cur_b = 0;
    EbikeData::instance().getWs2812Color(cur_r, cur_g, cur_b);
    if (argc < 4) {
        printf("WS2812 RGB color: (%d, %d, %d)\nUsage: ws2812 <red: 0..255> <green: 0..255> <blue: 0..255>\n",
               cur_r, cur_g, cur_b);
        return 0;
    }
    int r = atoi(argv[1]);
    int g = atoi(argv[2]);
    int b = atoi(argv[3]);
    if (r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255) {
        printf("Error: RGB components must be within [0..255].\n");
        return 1;
    }
    EbikeData::instance().setWs2812Color((uint8_t)r, (uint8_t)g, (uint8_t)b);
    EbikeData::instance().saveSettings();
    ws2812_set_color((uint8_t)r, (uint8_t)g, (uint8_t)b);
    printf("WS2812 RGB set to (%d, %d, %d) and saved to NVS.\n", r, g, b);
    return 0;
}

// ── Команда: wifi <status|ap <on|off>|sta <on|off|set <ssid> [pass]>> ───────
static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2 || strcasecmp(argv[1], "status") == 0) {
        char sta_ssid[33] = {0};
        wifi_sta_get_ssid(sta_ssid, sizeof(sta_ssid));
        uint8_t ip[4] = {0};
        wifi_sta_get_ip(ip);
        printf("Wi-Fi Captive Portal AP: %s\n", portal_is_up() ? "ACTIVE (192.168.4.1)" : "INACTIVE");
        printf("Wi-Fi Home STA (Dev):    %s", wifi_sta_active() ? (wifi_sta_has_ip() ? "CONNECTED" : "CONNECTING") : "INACTIVE");
        if (sta_ssid[0]) printf(" (SSID: %s)", sta_ssid);
        if (wifi_sta_has_ip()) printf(" | IP: %u.%u.%u.%u (HTTP :80, Debug TCP :23)", ip[0], ip[1], ip[2], ip[3]);
        printf("\n");
        return 0;
    }
    if (strcasecmp(argv[1], "ap") == 0) {
        if (argc >= 3 && strcasecmp(argv[2], "on") == 0) {
            if (wifi_sta_active()) {
                printf("Error: AP Portal is disabled while Wi-Fi STA is active. Run 'wifi sta off' first.\n");
                return 1;
            }
            portal_request_start();
            printf("Starting Wi-Fi SoftAP Captive Portal...\n");
        } else if (argc >= 3 && strcasecmp(argv[2], "off") == 0) {
            portal_request_stop();
            printf("Stopping Wi-Fi SoftAP Captive Portal...\n");
        } else {
            printf("Usage: wifi ap <on|off>\n");
            return 1;
        }
        return 0;
    }
    if (strcasecmp(argv[1], "sta") == 0) {
        if (argc >= 3 && strcasecmp(argv[2], "on") == 0) {
            wifi_sta_request_start();
            printf("Starting Wi-Fi STA (Dev debug mode)...\n");
            return 0;
        } else if (argc >= 3 && strcasecmp(argv[2], "off") == 0) {
            wifi_sta_request_stop();
            printf("Stopping Wi-Fi STA...\n");
            return 0;
        } else if (argc >= 4 && strcasecmp(argv[2], "set") == 0) {
            const char *ssid = argv[3];
            const char *pass = (argc >= 5) ? argv[4] : "";
            wifi_sta_set_creds(ssid, pass);
            printf("Wi-Fi STA credentials saved to NVS (SSID='%s'). Run 'wifi sta on' or toggle in Display Dev Menu.\n", ssid);
            return 0;
        }
        printf("Usage: wifi sta <on|off|set <ssid> [pass]>\n");
        return 1;
    }
    printf("Usage: wifi <status|ap <on|off>|sta <on|off|set <ssid> [pass]>>\n");
    return 1;
}

// ── Команда: gps ────────────────────────────────────────────────────────────
static int cmd_gps(int argc, char **argv)
{
    GpsDiag gd = {};
    gps_get_diag(&gd);
    double lat = 0.0, lon = 0.0;
    bool fix = false;
    gps_get_location(&lat, &lon, &fix);
    RtcTime utc = {};
    bool have_utc = gps_get_datetime(&utc, NULL);
    printf("GPS UART1 (RX=GPIO%d @ %d baud):\n", GPS_UART_RX, GPS_UART_BAUD);
    printf("  rx_bytes=%lu  sentences=%lu  rmc=%lu  sats=%u  fix=%s\n",
           (unsigned long)gd.rx_bytes, (unsigned long)gd.sentences,
           (unsigned long)gd.rmc_count, (unsigned)gd.sats,
           fix ? "YES (A)" : "NO (V)");
    printf("  lat=%.6f  lon=%.6f  UTC=%02u:%02u:%02u 20%02u-%02u-%02u\n",
           lat, lon,
           have_utc ? utc.hour : 0, have_utc ? utc.min : 0, have_utc ? utc.sec : 0,
           have_utc ? utc.year : 0, have_utc ? utc.month : 0, have_utc ? utc.date : 0);
    printf("  last_nmea: %s\n", gd.last_nmea[0] ? gd.last_nmea : "(none)");
    fflush(stdout);
    return 0;
}

// ── Команда: rtc [get | set YYYY-MM-DD HH:MM:SS | sync] ─────────────────────
static int cmd_rtc(int argc, char **argv)
{
    static const char *DOW_EN[] = { "?", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
    if (argc < 2 || strcasecmp(argv[1], "get") == 0) {
        RtcTime u = {};
        if (!rtc_read(&u)) {
            printf("RTC: ERROR (DS3231 not responding)\n");
            return 1;
        }
        int off = EbikeData::instance().effectiveTzOffsetMin(u);
        RtcTime l = u;
        rtc_add_minutes(&l, off);
        const char *du = (u.dow >= 1 && u.dow <= 7) ? DOW_EN[u.dow] : "?";
        const char *dl = (l.dow >= 1 && l.dow <= 7) ? DOW_EN[l.dow] : "?";
        printf("RTC UTC:   20%02u-%02u-%02u (%s) %02u:%02u:%02u\n",
               u.year, u.month, u.date, du, u.hour, u.min, u.sec);
        printf("RTC Local: 20%02u-%02u-%02u (%s) %02u:%02u:%02u (TZ %+d min)\n",
               l.year, l.month, l.date, dl, l.hour, l.min, l.sec, off);
        return 0;
    }
    if (strcasecmp(argv[1], "sync") == 0) {
        RtcTime u = {}; bool fix = false;
        if (!gps_get_datetime(&u, &fix) || !fix) {
            printf("RTC sync: GPS has no fix.\n");
            return 1;
        }
        if (!rtc_set(&u)) {
            printf("RTC sync: DS3231 write failed.\n");
            return 1;
        }
        printf("RTC synced from GPS (UTC 20%02u-%02u-%02u %02u:%02u:%02u)\n",
               u.year, u.month, u.date, u.hour, u.min, u.sec);
        return 0;
    }
    if (strcasecmp(argv[1], "set") == 0 && argc >= 4) {
        int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0;
        if (sscanf(argv[2], "%d-%d-%d", &Y, &M, &D) != 3 ||
            sscanf(argv[3], "%d:%d:%d", &h, &m, &s) != 3 ||
            Y < 2000 || Y > 2099 || M < 1 || M > 12 || D < 1 || D > 31 ||
            h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) {
            printf("Usage: rtc set YYYY-MM-DD HH:MM:SS  (UTC)\n");
            return 1;
        }
        RtcTime u = {};
        u.year = (uint8_t)(Y - 2000); u.month = (uint8_t)M; u.date = (uint8_t)D;
        u.hour = (uint8_t)h; u.min = (uint8_t)m; u.sec = (uint8_t)s;
        u.dow  = rtc_dow_from_date(Y, M, D);
        if (!rtc_set(&u)) {
            printf("RTC set FAILED (I2C error)\n");
            return 1;
        }
        printf("RTC set OK (UTC 20%02u-%02u-%02u %02u:%02u:%02u, dow=%u)\n",
               u.year, u.month, u.date, u.hour, u.min, u.sec, (unsigned)u.dow);
        return 0;
    }
    printf("Usage: rtc [get | set YYYY-MM-DD HH:MM:SS | sync]\n");
    return 1;
}

// ── Команда: vesc <info|mcconf|fw <curr> <duty>> ─────────────────────────────
static int cmd_vesc(int argc, char **argv)
{
    if (argc < 2 || strcasecmp(argv[1], "info") == 0) {
        const vesc_id_t *vid = vesc_id_get();
        printf("VESC Link: %s (last seen: %lld ms ago)\n",
               vesc_online() ? "ONLINE" : "OFFLINE",
               (long long)((esp_timer_get_time() - vesc_last_seen_us()) / 1000LL));
        if (vid && vid->valid) {
            printf("  Hardware: %s\n", vid->hw_name);
            printf("  Firmware: %d.%02d\n", vid->fw_major, vid->fw_minor);
            printf("  UUID:     ");
            for (int i = 0; i < 12; i++) printf("%02X%s", vid->uuid[i], (i == 11) ? "\n" : ":");
        } else {
            printf("  (VESC identity not yet queried or offline)\n");
        }
        return 0;
    }
    if (strcasecmp(argv[1], "mcconf") == 0) {
        const vesc_mcconf_t *mc = vesc_mcconf_get_live();
        if (!mc || !mc->valid) {
            printf("mcconf data not available yet (requesting dump from VESC...)\n");
            vesc_mcconf_request();
            return 0;
        }
        printf("VESC Live MCCONF:\n");
        printf("  Current Max:       %.1f A | Brake: %.1f A\n", mc->current_max, mc->current_min);
        printf("  Battery In Max:    %.1f A | Regen: %.1f A\n", mc->in_current_max, mc->in_current_min);
        printf("  Max ERPM:          %.0f | Min ERPM: %.0f\n", mc->max_erpm, mc->min_erpm);
        printf("  Max Duty:          %.2f\n", mc->max_duty);
        printf("  Field Weakening:   Max %.1f A @ Duty %.2f\n", mc->fw_current_max, mc->fw_duty_start);
        return 0;
    }
    if (strcasecmp(argv[1], "fw") == 0) {
        if (argc < 4) {
            printf("Usage: vesc fw <current_A> <duty_start: 0.5..0.99>\n");
            return 1;
        }
        float fw_curr = atof(argv[2]);
        float fw_duty = atof(argv[3]);
        if (fw_curr < 0.0f || fw_curr > 60.0f || fw_duty < 0.5f || fw_duty > 0.99f) {
            printf("Error: invalid parameters. Current must be [0..60] A, duty [0.5..0.99].\n");
            return 1;
        }
        if (!check_safety_stationary("vesc fw")) return 1;
        vesc_request_field_weakening(fw_curr, fw_duty);
        printf("Field Weakening set request sent: %.1f A @ duty %.2f\n", fw_curr, fw_duty);
        return 0;
    }
    if (strcasecmp(argv[1], "bind") == 0) {
        if (!check_safety_stationary("vesc bind")) return 1;
        printf("Starting VESC bind process...\n");
        bool ok = vesc_id_bind_sync(2500);
        const vesc_id_t *vid = vesc_id_get_stored();
        if (ok && vid && vid->valid) {
            printf("\033[1;32m[OK]\033[0m VESC bound: HW=%s FW=%d.%02d\n", vid->hw_name, vid->fw_major, vid->fw_minor);
            return 0;
        } else {
            printf("\033[1;31m[FAIL]\033[0m VESC bind failed/timeout. Check if VESC is ON and CAN is connected (500 kbps).\n");
            return 1;
        }
    }
    printf("Usage: vesc <info|mcconf|bind|fw <current> <duty>>\n");
    return 1;
}

// ── Команда: bind ───────────────────────────────────────────────────────────
static int cmd_bind(int argc, char **argv)
{
    if (!check_safety_stationary("bind")) return 1;
    printf("Starting VESC bind process...\n");
    bool ok = vesc_id_bind_sync(2500);
    const vesc_id_t *vid = vesc_id_get_stored();
    if (ok && vid && vid->valid) {
        printf("\033[1;32m[OK]\033[0m VESC bound: HW=%s FW=%d.%02d\n", vid->hw_name, vid->fw_major, vid->fw_minor);
        return 0;
    } else {
        printf("\033[1;31m[FAIL]\033[0m VESC bind failed/timeout. Check if VESC is ON and CAN is connected (500 kbps).\n");
        return 1;
    }
}

// ── Команда: sd <status|flush> ───────────────────────────────────────────────
static int cmd_sd(int argc, char **argv)
{
    if (argc < 2 || strcasecmp(argv[1], "status") == 0) {
        printf("SD Storage: %s\n", sd_mounted() ? "MOUNTED" : "NO SD CARD");
        if (sd_get_error_code() != SD_ERR_NONE) {
            printf("SD Error:   %s (code=%d)\n", sd_get_error_str(), (int)sd_get_error_code());
        }
        if (sd_mounted()) {
            printf("Free Space: %.2f MB\n", (float)sd_free_bytes() / (1024.0f * 1024.0f));
            if (sd_bb_is_active()) {
                printf("Blackbox:   RECORDING (%u s left, %lu rows)\n",
                       (unsigned)sd_bb_remaining_s(), (unsigned long)sd_bb_rows());
            }
        }
        return 0;
    }
    if (strcasecmp(argv[1], "flush") == 0) {
        sd_log_flush();
        printf("SD log flushed to card.\n");
        return 0;
    }
    printf("Usage: sd <status|flush>\n");
    return 1;
}

// ── Команда: env [auto|display|lower|mean|0..3] ─────────────────────────────
static int cmd_env(int argc, char **argv)
{
    static const char *names[] = { "auto", "display", "lower", "mean" };
    if (argc >= 2) {
        int v = -1;
        if (strcasecmp(argv[1], "auto") == 0 || strcmp(argv[1], "0") == 0) v = EBT_ENV_SRC_AUTO;
        else if (strcasecmp(argv[1], "display") == 0 || strcasecmp(argv[1], "disp") == 0 || strcmp(argv[1], "1") == 0) v = EBT_ENV_SRC_DISPLAY;
        else if (strcasecmp(argv[1], "lower") == 0 || strcasecmp(argv[1], "lwr") == 0 || strcmp(argv[1], "2") == 0) v = EBT_ENV_SRC_LOWER;
        else if (strcasecmp(argv[1], "mean") == 0 || strcasecmp(argv[1], "avg") == 0 || strcmp(argv[1], "3") == 0) v = EBT_ENV_SRC_MEAN;
        else {
            printf("Usage: env [auto|display|lower|mean|0..3]\n");
            return 1;
        }
        EbikeData::instance().setEnvSource((uint8_t)v);
        EbikeData::instance().saveSettings();
        uint8_t can_pkt[8];
        ebt_settings_wr_t sw = { EBT_SET_ENV_SRC, (uint32_t)v };
        ebt_settings_wr_pack(can_pkt, &sw);
        can_send_std(EBT_ID_SETTINGS_WR, can_pkt);
        ble_server_notify_settings();
        printf("ENV source set to: %s (%d)\n", names[v], v);
    }

    uint8_t cur = EbikeData::instance().getEnvSource();
    if (cur > 3) cur = 0;
    float tr = 0.0f, pr = 0.0f, hr = 0.0f;
    uint8_t active = EBT_ENV_ACTIVE_NONE;
    bool ok = EbikeData::instance().resolveEnvData(&tr, &pr, &hr, &active);
    float tl = 0.0f, pl = 0.0f, hl = 0.0f;
    bool lwr_ok = bme280_get_data(&tl, &pl, &hl);
    float td = 0.0f, pd = 0.0f, hd = 0.0f;
    bool disp_ok = EbikeData::instance().getDispEnv(&td, &pd, &hd);
    float lux = EbikeData::instance().getAmbientLux();
    static const char *badges[] = { "NA", "[D]", "[L]", "[M]" };

    printf("ENV mode: %s (%u)\n", names[cur], (unsigned)cur);
    printf("  Active %s: ", badges[active <= 3 ? active : 0]);
    if (ok) printf("%.1f C, %.1f hPa, %.1f%%\n", tr, pr, hr);
    else    printf("NA\n");
    printf("  Display: ");
    if (disp_ok) printf("%.1f C, %.1f hPa, %.1f%%\n", td, pd, hd);
    else         printf("NA\n");
    printf("  Lower:   ");
    if (lwr_ok)  printf("%.1f C, %.1f hPa, %.1f%%\n", tl, pl, hl);
    else         printf("NA\n");
    printf("  Lux:     ");
    if (lux >= 0.0f) printf("%.1f lx\n", lux);
    else             printf("NA\n");
    fflush(stdout);
    return 0;
}

// ── Команда: reboot ─────────────────────────────────────────────────────────
static int cmd_reboot(int argc, char **argv)
{
    if (!check_safety_stationary("reboot")) {
        return 1;
    }
    printf("Closing SD logs and flushing settings...\n");
    EbikeData::instance().saveSettings();
    EbikeData::instance().saveStats();
    sd_log_close();
    printf("Restarting ebiketerm lower in 200 ms...\n");
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return 0;
}

// ── Реєстрація команд ────────────────────────────────────────────────────────
static void register_commands(void)
{
    esp_console_register_help_command();

    const esp_console_cmd_t cmds[] = {
        {
            .command = "status",
            .help = "Show live telemetry and diagnostic overview",
            .hint = NULL,
            .func = &cmd_status,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "env",
            .help = "Get/set ENV (BME280) source: auto, display, lower, mean",
            .hint = "[auto|display|lower|mean]",
            .func = &cmd_env,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "mode",
            .help = "Get or set ride mode (0=Neutral, 1=Eco, 2=City, 3=Tour, 4=Sport, 5=Boost)",
            .hint = "<0..5>",
            .func = &cmd_mode,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "light",
            .help = "Control headlights (low, high, off)",
            .hint = "<low|high|off>",
            .func = &cmd_light,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "turn",
            .help = "Control turn signals (off, l, r, both)",
            .hint = "<off|l|r|both>",
            .func = &cmd_turn,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "stop",
            .help = "Control brake stop-light output (on, off)",
            .hint = "<on|off>",
            .func = &cmd_stop,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "ws2812",
            .help = "Set RGB color for addressable LED strip (0-255 each)",
            .hint = "[r] [g] [b]",
            .func = &cmd_ws2812,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "wifi",
            .help = "Wi-Fi management (status, ap on/off, sta on/off/set)",
            .hint = "<status|ap on/off|sta on/off/set>",
            .func = &cmd_wifi,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "gps",
            .help = "Show detailed GPS UART1 diagnostics (bytes, NMEA, sats, fix)",
            .hint = NULL,
            .func = &cmd_gps,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "rtc",
            .help = "RTC time/date: rtc [get | set YYYY-MM-DD HH:MM:SS | sync]",
            .hint = "[get|set|sync]",
            .func = &cmd_rtc,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "vesc",
            .help = "VESC diagnostics, binding, and field weakening",
            .hint = "<info|mcconf|bind|fw>",
            .func = &cmd_vesc,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "bind",
            .help = "Bind connected VESC controller (save identity and limits to NVS)",
            .hint = NULL,
            .func = &cmd_bind,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "sd",
            .help = "SD storage diagnostic and buffer flush",
            .hint = "<status|flush>",
            .func = &cmd_sd,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "reboot",
            .help = "Safely reboot the lower controller (prohibited while moving)",
            .hint = NULL,
            .func = &cmd_reboot,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "stream",
            .help = "Toggle live telemetry streaming in console (on/off)",
            .hint = "<on|off>",
            .func = [](int argc, char **argv) -> int {
                static bool streaming = false;
                if (argc >= 2) {
                    if (strcmp(argv[1], "on") == 0) streaming = true;
                    else if (strcmp(argv[1], "off") == 0) streaming = false;
                } else {
                    streaming = !streaming;
                }
                esp_log_level_t lvl = streaming ? ESP_LOG_INFO : ESP_LOG_WARN;
                esp_log_level_set("DRIVE", lvl);
                esp_log_level_set("VESC", lvl);
                esp_log_level_set("CAN", lvl);
                esp_log_level_set("SpeedSensor", lvl);
                esp_log_level_set("PAS", lvl);
                esp_log_level_set("GPS", lvl);
                esp_log_level_set("ENV_SENS", lvl);
                esp_log_level_set("BME280", lvl);
                printf("Live telemetry stream is now %s\n", streaming ? "\033[1;32mENABLED\033[0m" : "\033[1;33mDISABLED\033[0m");
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "version",
            .help = "Print machine-readable firmware build version and tag",
            .hint = NULL,
            .func = [](int argc, char **argv) -> int {
                printf("\nEBIKETERM_VERSION target=lower build_tag=%s build_str=\"%s\" hw=%s idf=%s\n",
                       EBT_BUILD_TAG, EBT_BUILD_STR, EBT_HW_VERSION, esp_get_idf_version());
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "probe",
            .help = "Quiet machine-readable probe for flasher",
            .hint = NULL,
            .func = [](int argc, char **argv) -> int {
                printf("\nEBIKETERM_VERSION target=lower build_tag=%s build_str=\"%s\" hw=%s idf=%s\n",
                       EBT_BUILD_TAG, EBT_BUILD_STR, EBT_HW_VERSION, esp_get_idf_version());
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "reverse",
            .help = "Configure reverse mode (on/off/status)",
            .hint = "<on|off>",
            .func = [](int argc, char **argv) -> int {
                EbikeSettings st = EbikeData::instance().getSettings();
                if (argc >= 2) {
                    if (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) {
                        EbikeData::instance().setReverseConfig(1);
                        printf("Reverse mode: \033[1;32mENABLED\033[0m (speed limit %.1f km/h, torque scale %.0f%%)\n",
                               st.reverse_speed_limit, st.reverse_current_scale * 100.0f);
                    } else if (strcmp(argv[1], "off") == 0 || strcmp(argv[1], "0") == 0) {
                        EbikeData::instance().setReverseConfig(0);
                        printf("Reverse mode: \033[1;33mDISABLED\033[0m\n");
                    }
                } else {
                    printf("Reverse mode is %s (speed limit: %.1f km/h, torque scale: %.0f%%)\nUsage: reverse <on|off>\n",
                           st.reverse_enabled ? "\033[1;32mENABLED\033[0m" : "\033[1;33mDISABLED\033[0m",
                           st.reverse_speed_limit, st.reverse_current_scale * 100.0f);
                }
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "speedo",
            .help = "Get or set speedometer source (1=vesc, 2=sensor, 3=hybrid)",
            .hint = "<1|2|3|vesc|sensor|hybrid>",
            .func = [](int argc, char **argv) -> int {
                if (argc >= 2) {
                    uint8_t m = 1;
                    if (strcasecmp(argv[1], "sensor") == 0 || strcmp(argv[1], "2") == 0) m = 2;
                    else if (strcasecmp(argv[1], "hybrid") == 0 || strcmp(argv[1], "3") == 0) m = 3;
                    else if (strcasecmp(argv[1], "vesc") == 0 || strcmp(argv[1], "1") == 0) m = 1;
                    EbikeData::instance().setSpeedometerMode(m);
                }
                uint8_t cur = EbikeData::instance().getSettings().speedometer_mode;
                const char *desc = (cur == 2) ? "2 (Sensor: GPIO14)" : (cur == 3 ? "3 (Hybrid: VESC+Sensor)" : "1 (VESC: ERPM)");
                printf("Speedometer source: \033[1;36m%s\033[0m\n", desc);
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "pas",
            .help = "PAS sensor status, calibration, or magnet configuration",
            .hint = "[reset | <magnets: 4..36>]",
            .func = [](int argc, char **argv) -> int {
                if (argc >= 2) {
                    if (strcasecmp(argv[1], "reset") == 0) {
                        PasSensor::instance().resetPulses();
                        printf("PAS pulse counter reset to 0.\n");
                    } else {
                        int m = atoi(argv[1]);
                        if (m >= 4 && m <= 36) {
                            EbikeData::instance().setPasMagnets((uint8_t)m);
                            printf("PAS magnets set to \033[1;32m%d\033[0m and saved to NVS.\n", m);
                        } else {
                            printf("Usage: pas [reset | <magnets 4..36>]\n");
                        }
                    }
                }
                uint32_t pulses = PasSensor::instance().getPulseCount();
                float cadence = PasSensor::instance().getCadenceRpm();
                bool active = PasSensor::instance().isActive();
                uint8_t mag = EbikeData::instance().getSettings().pas_magnets;
                printf("PAS Sensor (GPIO%d): pulses=\033[1;36m%lu\033[0m, cadence=\033[1;32m%.1f\033[0m RPM, state=\033[1;33m%s\033[0m, magnets=\033[1;35m%u\033[0m\n",
                       PIN_PAS, (unsigned long)pulses, cadence, active ? "PEDALING" : "STOPPED", (unsigned)mag);
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "wheel",
            .help = "Wheel speed sensor status or reset",
            .hint = "[reset]",
            .func = [](int argc, char **argv) -> int {
                if (argc >= 2 && strcasecmp(argv[1], "reset") == 0) {
                    SpeedSensor::instance().resetPulses();
                    SpeedSensor::instance().resetDistance();
                    printf("Wheel pulse and distance counters reset to 0.\n");
                }
                uint32_t pulses = SpeedSensor::instance().getPulseCount();
                float spd = SpeedSensor::instance().getSpeedKmh();
                float dist = SpeedSensor::instance().getDistanceMeters();
                printf("Wheel Sensor (GPIO%d): pulses=\033[1;36m%lu\033[0m, speed=\033[1;32m%.1f\033[0m km/h, distance=\033[1;33m%.1f\033[0m m\n",
                       PIN_SPEED_SENSOR, (unsigned long)pulses, spd, dist);
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "can",
            .help = "CAN / TWAI diagnostics",
            .hint = NULL,
            .func = [](int argc, char **argv) -> int {
                int tx_p = lower_can_tx_pin();
                int rx_p = lower_can_rx_pin();
                int lvl_tx = gpio_get_level((gpio_num_t)tx_p);
                int lvl_rx = gpio_get_level((gpio_num_t)rx_p);
                uint16_t hw_v = lower_hw_get_ver();
                printf("CAN Pins (HW v%u.%u): TX(GPIO%d)=%d, RX(GPIO%d)=%d\n", hw_v / 10, hw_v % 10, tx_p, lvl_tx, rx_p, lvl_rx);
                twai_status_info_t st;
                esp_err_t err = twai_get_status_info(&st);
                if (err != ESP_OK) {
                    printf("twai_get_status_info error: %s\n", esp_err_to_name(err));
                    return 1;
                }
                const char *st_str = "UNKNOWN";
                switch (st.state) {
                    case TWAI_STATE_STOPPED: st_str = "STOPPED"; break;
                    case TWAI_STATE_RUNNING: st_str = "RUNNING"; break;
                    case TWAI_STATE_BUS_OFF: st_str = "BUS_OFF"; break;
                    case TWAI_STATE_RECOVERING: st_str = "RECOVERING"; break;
                }
                printf("TWAI State: %s (%d)\n", st_str, (int)st.state);
                printf("Msgs: queued_tx=%lu, queued_rx=%lu\n", (unsigned long)st.msgs_to_tx, (unsigned long)st.msgs_to_rx);
                printf("Counters: TEC=%lu, REC=%lu\n", (unsigned long)st.tx_error_counter, (unsigned long)st.rx_error_counter);
                printf("Errors: tx_fail=%lu, rx_miss=%lu, rx_overrun=%lu, arb_lost=%lu, bus_err=%lu\n",
                       (unsigned long)st.tx_failed_count, (unsigned long)st.rx_missed_count,
                       (unsigned long)st.rx_overrun_count, (unsigned long)st.arb_lost_count,
                       (unsigned long)st.bus_error_count);
                if (lvl_rx == 0) {
                    printf("\033[1;31mWARNING: CAN RX pin is LOW (0)! CAN idle state is HIGH (recessive, 3.3V).\n"
                           "If RX is 0, the controller considers the bus permanently busy/dominant and will NEVER transmit!\033[0m\n");
                }
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "hw",
            .help = "Get or set board hardware revision in NVS (e.g. 1.1 for bench, 1.8 for bike PCB)",
            .hint = "[1.1 | 1.8]",
            .func = [](int argc, char **argv) -> int {
                if (argc >= 2) {
                    float f = strtof(argv[1], NULL);
                    int v = (int)(f * 10.0f + 0.5f);
                    if (v < 10 || v > 99) {
                        printf("Invalid hardware version '%s'. Example: hw 1.1 or hw 1.8\n", argv[1]);
                        return 1;
                    }
                    lower_hw_set_ver((uint16_t)v);
                    printf("Saved Lower HW version v%d.%d to NVS -> CAN TX=GPIO%d, RX=GPIO%d (reboot to apply)\n",
                           v / 10, v % 10, lower_can_tx_pin(), lower_can_rx_pin());
                } else {
                    uint16_t v = lower_hw_get_ver();
                    printf("Lower HW version: v%u.%u (CAN TX=GPIO%d, RX=GPIO%d, HORN=GPIO%d)\n",
                           v / 10, v % 10, lower_can_tx_pin(), lower_can_rx_pin(), (int)PIN_HORN);
                }
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "bt",
            .help = "Bluetooth Low Energy керування: bt [clear|unpair|on|off|status]",
            .hint = NULL,
            .func = [](int argc, char **argv) -> int {
                if (argc >= 2) {
                    if (strcmp(argv[1], "clear") == 0 || strcmp(argv[1], "unpair") == 0) {
                        ble_server_clear_bonds();
                        printf("\033[1;32m[BLE] Усі збережені зв'язки (bonds) очищено! Смартфону буде потрібен новий PIN.\033[0m\n");
                    } else if (strcmp(argv[1], "on") == 0) {
                        ble_server_set_enabled(true);
                        printf("[BLE] Увімкнено (Advertising)\n");
                    } else if (strcmp(argv[1], "off") == 0) {
                        ble_server_set_enabled(false);
                        printf("[BLE] Вимкнено\n");
                    } else {
                        printf("Використання: bt [clear|unpair|on|off|status]\n");
                    }
                } else {
                    printf("BLE Enabled: %s | Connected: %s\n",
                           ble_server_is_enabled() ? "YES" : "NO",
                           ble_server_is_connected() ? "YES" : "NO");
                }
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "adc",
            .help = "Read raw ADC inputs (GPIO1 Throttle, GPIO4 Brake) and pull state",
            .hint = "[pull <down|up|none>]",
            .func = [](int argc, char **argv) -> int {
                if (argc >= 3 && strcmp(argv[1], "pull") == 0) {
                    if (strcmp(argv[2], "down") == 0) {
                        gpio_pullup_dis((gpio_num_t)PIN_SPARE1);
                        gpio_pulldown_en((gpio_num_t)PIN_SPARE1);
                        gpio_pullup_dis((gpio_num_t)PIN_SPARE2);
                        gpio_pulldown_en((gpio_num_t)PIN_SPARE2);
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
                        printf("Configured GPIO1 & GPIO4: PULL-DOWN (digital + RTC)\n");
                    } else if (strcmp(argv[2], "up") == 0) {
                        gpio_pulldown_dis((gpio_num_t)PIN_SPARE1);
                        gpio_pullup_en((gpio_num_t)PIN_SPARE1);
                        gpio_pulldown_dis((gpio_num_t)PIN_SPARE2);
                        gpio_pullup_en((gpio_num_t)PIN_SPARE2);
                        if (rtc_gpio_is_valid_gpio((gpio_num_t)PIN_SPARE1)) {
                            rtc_gpio_init((gpio_num_t)PIN_SPARE1);
                            rtc_gpio_pulldown_dis((gpio_num_t)PIN_SPARE1);
                            rtc_gpio_pullup_en((gpio_num_t)PIN_SPARE1);
                        }
                        if (rtc_gpio_is_valid_gpio((gpio_num_t)PIN_SPARE2)) {
                            rtc_gpio_init((gpio_num_t)PIN_SPARE2);
                            rtc_gpio_pulldown_dis((gpio_num_t)PIN_SPARE2);
                            rtc_gpio_pullup_en((gpio_num_t)PIN_SPARE2);
                        }
                        printf("Configured GPIO1 & GPIO4: PULL-UP (digital + RTC)\n");
                    } else if (strcmp(argv[2], "none") == 0) {
                        gpio_pulldown_dis((gpio_num_t)PIN_SPARE1);
                        gpio_pullup_dis((gpio_num_t)PIN_SPARE1);
                        gpio_pulldown_dis((gpio_num_t)PIN_SPARE2);
                        gpio_pullup_dis((gpio_num_t)PIN_SPARE2);
                        if (rtc_gpio_is_valid_gpio((gpio_num_t)PIN_SPARE1)) {
                            rtc_gpio_init((gpio_num_t)PIN_SPARE1);
                            rtc_gpio_pullup_dis((gpio_num_t)PIN_SPARE1);
                            rtc_gpio_pulldown_dis((gpio_num_t)PIN_SPARE1);
                        }
                        if (rtc_gpio_is_valid_gpio((gpio_num_t)PIN_SPARE2)) {
                            rtc_gpio_init((gpio_num_t)PIN_SPARE2);
                            rtc_gpio_pullup_dis((gpio_num_t)PIN_SPARE2);
                            rtc_gpio_pulldown_dis((gpio_num_t)PIN_SPARE2);
                        }
                        printf("Configured GPIO1 & GPIO4: FLOATING (no pulls)\n");
                    }
                }
                int thr = lower_throttle_read_raw();
                int brk = lower_brake_read_raw();
                printf("ADC Inputs:\n");
                printf("  GPIO 1 (Throttle, ADC1_CH0): raw = %4d (%.1f%%)\n", thr, thr * 100.0f / 4095.0f);
                printf("  GPIO 4 (Brake,    ADC1_CH3): raw = %4d (%.1f%%)\n", brk, brk * 100.0f / 4095.0f);
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "top",
            .help = "Детальний звіт CPU (Core0/Core1), RAM/PSRAM та список задач FreeRTOS",
            .hint = NULL,
            .func = [](int argc, char **argv) -> int {
                (void)argc; (void)argv;
                char *buf = (char *)malloc(3072);
                if (!buf) { printf("OOM\n"); return 1; }
                sys_metrics_format_top_text(buf, 3072);
                fputs(buf, stdout);
                free(buf);
                fflush(stdout);
                return 0;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "snap",
            .help = "Зняти скріншот дисплея по CAN (-> PNG): snap [sd]",
            .hint = "[sd]",
            .func = [](int argc, char **argv) -> int {
                DispSnapStats st = {};
                char err[96] = {};
                if (argc >= 2 && strcmp(argv[1], "sd") == 0) {
                    char fname[48] = {};
                    if (disp_snap_save_sd(fname, sizeof(fname), true, &st, err, sizeof(err))) {
                        printf("SNAP SD OK: /sdcard/%s (%lu B PNG, RLE %lu B, %u blks, %lu ms)\n",
                               fname, (unsigned long)st.png_bytes, (unsigned long)st.rle_bytes,
                               (unsigned)st.blocks, (unsigned long)st.total_ms);
                        fflush(stdout);
                        return 0;
                    }
                    printf("SNAP SD ERR: %s\n", err);
                    fflush(stdout);
                    return 1;
                }
                uint8_t *png = NULL;
                size_t png_len = 0;
                if (disp_snap_capture_png(&png, &png_len, true, &st, err, sizeof(err))) {
                    disp_snap_free_png(png);
                    printf("SNAP OK: %ux%u PNG %lu B (RLE %lu B, %u blks, %u retries, CAN %lu + PNG %lu = %lu ms)\n",
                           (unsigned)st.width, (unsigned)st.height, (unsigned long)st.png_bytes,
                           (unsigned long)st.rle_bytes, (unsigned)st.blocks, (unsigned)st.retries,
                           (unsigned long)st.can_ms, (unsigned long)st.png_ms, (unsigned long)st.total_ms);
                    fflush(stdout);
                    return 0;
                }
                printf("SNAP ERR: %s\n", err);
                fflush(stdout);
                return 1;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
        {
            .command = "disp",
            .help = "Дистанційне керування дисплеєм по CAN: disp btn <+|-|m|lm> | disp mock ...",
            .hint = "<btn|mock> ...",
            .func = [](int argc, char **argv) -> int {
                if (argc < 2) {
                    printf("Usage: disp btn <+|-|m|lm|l+|l->  OR  disp mock <args...>\n");
                    return 1;
                }
                char err[96] = {};
                bool ok = false;
                if (strcmp(argv[1], "btn") == 0 && argc >= 3) {
                    const char *b = argv[2];
                    if (strcmp(b, "+") == 0)       ok = disp_snap_send_btn(EBT_BTN_PLUS,  EBT_BTN_SHORT, err, sizeof(err));
                    else if (strcmp(b, "-") == 0)  ok = disp_snap_send_btn(EBT_BTN_MINUS, EBT_BTN_SHORT, err, sizeof(err));
                    else if (strcmp(b, "m") == 0)  ok = disp_snap_send_btn(EBT_BTN_MODE,  EBT_BTN_SHORT, err, sizeof(err));
                    else if (strcmp(b, "lm") == 0) ok = disp_snap_send_btn(EBT_BTN_MODE,  EBT_BTN_LONG,  err, sizeof(err));
                    else if (strcmp(b, "l+") == 0) ok = disp_snap_send_btn(EBT_BTN_PLUS,  EBT_BTN_LONG,  err, sizeof(err));
                    else if (strcmp(b, "l-") == 0) ok = disp_snap_send_btn(EBT_BTN_MINUS, EBT_BTN_LONG,  err, sizeof(err));
                    else snprintf(err, sizeof(err), "unknown btn '%s'", b);
                } else {
                    char cmd[72] = {};
                    size_t pos = 0;
                    for (int i = 1; i < argc && pos + 2 < sizeof(cmd); i++) {
                        pos += (size_t)snprintf(cmd + pos, sizeof(cmd) - pos, "%s%s", (i > 1) ? " " : "", argv[i]);
                    }
                    ok = disp_snap_send_cmd(cmd, err, sizeof(err));
                }
                printf("%s\n", ok ? "DISP OK" : err);
                fflush(stdout);
                return ok ? 0 : 1;
            },
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL,
        },
    };

    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
}

// ── Точка входу: запуск консолі на CORE 0 ────────────────────────────────────
void cli_console_start(void)
{
    register_commands();

    // Приглушуємо спам-логи телеметрії для чистого виводу консолі (вмикаються командою 'stream on')
    esp_log_level_set("DRIVE", ESP_LOG_WARN);
    esp_log_level_set("VESC", ESP_LOG_WARN);
    esp_log_level_set("CAN", ESP_LOG_WARN);
    esp_log_level_set("SpeedSensor", ESP_LOG_WARN);
    esp_log_level_set("PAS", ESP_LOG_WARN);
    esp_log_level_set("GPS", ESP_LOG_WARN);
    esp_log_level_set("ENV_SENS", ESP_LOG_WARN);
    esp_log_level_set("BME280", ESP_LOG_WARN);

    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "\033[1;32mebike>\033[0m ";
    repl_config.max_cmdline_length = 256;
    repl_config.task_stack_size = 4096;
    repl_config.task_priority = 2;
    repl_config.task_core_id = 0; // Заборонено чіпати Core 1 (Core 1 зайнято VESC CAN і drive control)

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t hw_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_usb_serial_jtag(&hw_config, &repl_config, &s_repl);
#else
    esp_console_dev_uart_config_t hw_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_uart(&hw_config, &repl_config, &s_repl);
#endif

    if (err == ESP_OK) {
        // Забезпечуємо роботу як dumb/line-buffered терміналу без вимоги VT100-відповідей (\x1b[6n)
        linenoiseSetDumbMode(1);
        esp_console_start_repl(s_repl);
        printf("\nEBIKETERM_VERSION target=lower build_tag=%s build_str=\"%s\" hw=%s idf=%s\n",
               EBT_BUILD_TAG, EBT_BUILD_STR, EBT_HW_VERSION, esp_get_idf_version());
        fflush(stdout);
        ESP_LOGI(TAG, "CLI interactive console initialized on Core 0");
    } else {
        ESP_LOGE(TAG, "Failed to initialize console REPL: %d", err);
    }
}
