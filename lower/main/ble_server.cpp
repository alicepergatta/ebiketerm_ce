#include "ble_server.h"
#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "config.h"
#include "ebike_data.h"
#include "can_link.h"
#include "bme280.h"
#include "sys_metrics.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ws2812.h"
#include "vesc_id.h"
#include "sd_storage.h"
#include "rtc_ds3231.h"
#include "gps.h"
#include "portal.h"
#include "freertos/queue.h"

static const char *TAG = "BLE_SVR";
static const char *DEVICE_NAME = "ebiketerm";

static uint8_t s_own_addr_type = 0;
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_connected = false;
static volatile bool s_telemetry_subscribed = false;
static uint16_t s_telemetry_handle = 0;
static uint16_t s_auth_handle = 0;
static uint16_t s_settings_handle = 0;
static uint16_t s_logs_handle = 0;
static uint16_t s_telemetry_seq = 0;

static const ble_uuid16_t s_svc_uuid = BLE_UUID16_INIT(EBT_BLE_SVC_UUID);
static const ble_uuid16_t s_tele_chr_uuid = BLE_UUID16_INIT(EBT_BLE_CHR_TELEMETRY);
static const ble_uuid16_t s_ctrl_chr_uuid = BLE_UUID16_INIT(EBT_BLE_CHR_CONTROL);
static const ble_uuid16_t s_auth_chr_uuid = BLE_UUID16_INIT(EBT_BLE_CHR_AUTH);
static const ble_uuid16_t s_settings_chr_uuid = BLE_UUID16_INIT(EBT_BLE_CHR_SETTINGS);
static const ble_uuid16_t s_logs_chr_uuid = BLE_UUID16_INIT(EBT_BLE_CHR_LOGS);

// --- Pairing & Authorization State ---
#define MAX_PAIRED_DEVICES 4

struct PairedDevice {
    uint8_t mac[6];
    uint64_t token;
};

static PairedDevice s_paired_devs[MAX_PAIRED_DEVICES];
static int s_paired_count = 0;

static volatile bool s_bt_enabled = true; // default true for current dev mode
static volatile bool s_client_authorized = false;
static uint8_t s_current_peer_mac[6] = {0};

// Temporary 5-min blacklist (from Display "Ignore 5 min")
static uint8_t s_blacklisted_mac[6] = {0};
static int64_t s_blacklist_until_us = 0;

// Pending PIN verification
static volatile bool s_pairing_active = false;
static uint32_t s_pending_pin = 0;
static int64_t s_pin_expire_us = 0;
static char s_connecting_dev_name[24] = "Phone";

static void ble_advertise(void);
static int ble_gap_event(struct ble_gap_event *event, void *arg);

static void nvs_load_bt_config(void)
{
    nvs_handle_t h;
    if (nvs_open("ebt_bt", NVS_READONLY, &h) == ESP_OK) {
        uint8_t en = 1;
        if (nvs_get_u8(h, "enabled", &en) == ESP_OK) {
            s_bt_enabled = (en != 0);
        }
        size_t sz = sizeof(s_paired_devs);
        if (nvs_get_blob(h, "bonds", s_paired_devs, &sz) == ESP_OK) {
            s_paired_count = (int)(sz / sizeof(PairedDevice));
            ESP_LOGI(TAG, "Loaded %d paired BLE devices from NVS", s_paired_count);
        }
        nvs_close(h);
    }
}

static void nvs_save_bt_config(void)
{
    nvs_handle_t h;
    if (nvs_open("ebt_bt", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "enabled", s_bt_enabled ? 1 : 0);
        nvs_set_blob(h, "bonds", s_paired_devs, s_paired_count * sizeof(PairedDevice));
        nvs_commit(h);
        nvs_close(h);
    }
}

bool ble_server_is_connected(void)
{
    return s_connected;
}

bool ble_server_is_enabled(void)
{
    return s_bt_enabled;
}

void ble_server_set_enabled(bool en)
{
    if (s_bt_enabled == en) return;
    s_bt_enabled = en;
    nvs_save_bt_config();
    ESP_LOGI(TAG, "BLE state set to: %s", en ? "ENABLED" : "DISABLED");

    if (en) {
        ble_advertise();
    } else {
        if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
            ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        ble_gap_adv_stop();
    }

    // Broadcast status to display via CAN
    ebt_bt_status_t st = { (uint8_t)(en ? 0 : 4), (uint8_t)(s_connected ? 1 : 0), 0 };
    uint8_t b[8];
    ebt_bt_status_pack(b, &st);
    can_send_std(EBT_ID_BT_STATUS, b);

    // Також реплікуємо ключ налаштування на дисплей, щоб меню дисплея синхронізувалося
    ebt_settings_wr_t sw = { (uint8_t)EBT_SET_LOWER_BT, (uint32_t)(en ? 1 : 0) };
    ebt_settings_wr_pack(b, &sw);
    can_send_std(EBT_ID_SETTINGS_WR, b);
}

static void send_auth_notify(const uint8_t *data, uint16_t len);

void ble_server_handle_pair_resp(uint8_t action)
{
    ESP_LOGI(TAG, "CAN Pair Response received: action=%d", action);
    if (action == 0) { // Dismiss / Cancel pairing from Display
        ESP_LOGI(TAG, "Display: Pairing cancelled by user");
        s_pairing_active = false;
        if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE && !s_client_authorized) {
            uint8_t rsp = EBT_BLE_AUTH_RSP_PIN_FAIL;
            send_auth_notify(&rsp, 1);
            ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        ebt_bt_status_t st = { 3, 0, 0 }; // Rejected/cancelled
        uint8_t b[8];
        ebt_bt_status_pack(b, &st);
        can_send_std(EBT_ID_BT_STATUS, b);
    } else if (action == 1) { // Ignore 5 min
        ESP_LOGW(TAG, "Display: Blacklisting MAC for 5 minutes");
        memcpy(s_blacklisted_mac, s_current_peer_mac, 6);
        s_blacklist_until_us = esp_timer_get_time() + 300000000LL; // 300s
        s_pairing_active = false;

        if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
            uint8_t rsp = EBT_BLE_AUTH_RSP_BLACKLIST;
            struct os_mbuf *om = ble_hs_mbuf_from_flat(&rsp, 1);
            if (om && s_auth_handle) ble_gatts_notify_custom(s_conn_handle, s_auth_handle, om);
            ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
    } else if (action == 2) { // Disable BT
        ESP_LOGW(TAG, "Display: Disabling BT RF");
        s_pairing_active = false;
        ble_server_set_enabled(false);
    }
}

static void pack_telemetry(BleTelemetryPacket *p)
{
    memset(p, 0, sizeof(*p));
    p->magic = 0xEB;
    p->version = 4;
    p->seq = ++s_telemetry_seq;

    EbikeLive live = EbikeData::instance().getLiveData();
    p->speed_kmh = live.speed_kmh;
    p->voltage_v = live.voltage;
    p->current_a = live.current;
    p->power_w = (int16_t)lroundf(fminf(32767.0f, fmaxf(-32768.0f, live.power)));
    p->erpm = (int32_t)live.erpm;
    p->duty = live.duty;

    p->temp_mosfet_c = live.temp_mosfet;
    p->temp_motor_c = live.temp_motor;

    float t_amb = 0.0f, press = 0.0f, hum = 0.0f;
    uint8_t active_src = EBT_ENV_ACTIVE_NONE;
    bool env_ok = EbikeData::instance().resolveEnvData(&t_amb, &press, &hum, &active_src);
    if (env_ok) {
        p->temp_ambient_c = t_amb;
        p->pressure_hpa = press;
        p->humidity_pct = (uint8_t)fminf(100.0f, fmaxf(0.0f, hum));
    } else {
        p->temp_ambient_c = -999.0f; // Ознака відсутності сенсора
        p->pressure_hpa = 0.0f;
        p->humidity_pct = 0;
    }

    // Dual-ENV (v3): окремі значення Lower та Display
    p->env_src_active = active_src;
    uint8_t avail_mask = 0;
    float tl = 0.0f, pl = 0.0f, hl = 0.0f;
    if (bme280_get_data(&tl, &pl, &hl)) {
        avail_mask |= (1 << 0);
        p->temp_lwr_x10  = (int16_t)lroundf(tl * 10.0f);
        p->press_lwr_x10 = (uint16_t)lroundf(fmaxf(0.0f, pl * 10.0f));
        p->hum_lwr_pct   = (uint8_t)fminf(100.0f, fmaxf(0.0f, hl));
    }
    float td = 0.0f, pd = 0.0f, hd = 0.0f;
    if (EbikeData::instance().getDispEnv(&td, &pd, &hd)) {
        avail_mask |= (1 << 1);
        p->temp_disp_x10  = (int16_t)lroundf(td * 10.0f);
        p->press_disp_x10 = (uint16_t)lroundf(fmaxf(0.0f, pd * 10.0f));
        p->hum_disp_pct   = (uint8_t)fminf(100.0f, fmaxf(0.0f, hd));
    }
    p->env_avail_mask = avail_mask;

    float lux = EbikeData::instance().getAmbientLux();
    bool lux_ok = (lux >= 0.0f);
    p->ambient_lux = lux_ok ? lux : -1.0f;

    p->battery_pct = live.battery_percent;
    p->ride_mode = live.current_mode;

    uint8_t fault = 0;
    if (!vesc_online()) {
        fault = 100; // VESC OFFLINE
    } else if (live.speed_fault) {
        fault = 101; // SPEED SENSOR FAULT
    } else if (live.temp_mosfet > 85.0f) {
        fault = 5;   // OVERTEMP FET
    } else if (live.temp_motor > 85.0f) {
        fault = 6;   // OVERTEMP MOT
    } else if (!sd_mounted()) {
        fault = 102; // NO SD CARD
    } else if (sd_get_error_code() != SD_ERR_NONE) {
        fault = 103; // SD ERR
    }
    p->fault_code = fault;

    uint8_t flags = 0;
    if (headlight_is_on())      flags |= (1 << 0);
    if (headlight_high_is_on()) flags |= (1 << 1);
    if (stoplight_is_on())      flags |= (1 << 2);
    int turn = turn_active();
    if (turn == 1 || turn == 3) flags |= (1 << 3); // L
    if (turn == 2 || turn == 3) flags |= (1 << 4); // R
    if (horn_is_on())           flags |= (1 << 5); // Horn
    if (live.pas_active)        flags |= (1 << 6);
    if (vesc_online())          flags |= (1 << 7);
    p->flags = flags;

    // Extended flags2 for Companion App
    uint8_t flags2 = 0;
    if (vesc_fw_is_active())    flags2 |= (1 << 0);
    if (portal_active())        flags2 |= (1 << 1);
    if (can_get_vesc_bt())      flags2 |= (1 << 2);
    if (env_ok)                 flags2 |= (1 << 3);
    if (lux_ok)                 flags2 |= (1 << 4);
    p->flags2 = flags2;

    p->trip_km = live.trip_km;
    p->odo_km = live.odo_km;
    p->trip_min = live.trip_min;
    p->trip_sec = (uint16_t)(EbikeData::instance().getTripSec() & 0xFFFF);

    p->thr_raw = (uint16_t)lower_throttle_read_raw();
    p->brk_raw = (uint16_t)lower_brake_read_raw();
    p->thr_pct = (uint8_t)(lower_throttle_permille() / 10);
    p->brk_pct = (uint8_t)(lower_brake_permille() / 10);

    SysMetrics sm = sys_metrics_get();
    p->cpu_pct = (uint8_t)fminf(100.0f, fmaxf(0.0f, sm.cpu_pct));
    p->heap_free_kb = (uint16_t)(sm.heap_free / 1024);
    p->can_bus_err = (uint16_t)(sm.can_bus_err & 0xFFFF);

    // Extended v4: RTC з неблокуючого кешу Core 0 (нуль I2C у BLE-задачі)
    RtcTime u = {};
    if (rtc_get_cached(&u)) {
        rtc_add_minutes(&u, EbikeData::instance().effectiveTzOffsetMin(u));
        p->rtc_hour  = u.hour;
        p->rtc_min   = u.min;
        p->rtc_sec   = u.sec;
        p->rtc_date  = u.date;
        p->rtc_month = u.month;
        p->rtc_year  = u.year;
        p->rtc_dow   = u.dow;
    }

    GpsDiag gd = {};
    gps_get_diag(&gd);
    uint8_t gps_st = EBT_GPS_STATE_NA;
    if (gd.has_fix)            gps_st = EBT_GPS_STATE_OK;
    else if (gd.sentences > 0) gps_st = EBT_GPS_STATE_NO_FIX;
    p->gps_flags = EBT_GPS_FLAGS_MAKE(gps_st, gd.sats);

    uint8_t wfl = 0;
    if (wifi_sta_active()) wfl |= 0x01;
    if (wifi_sta_has_ip()) {
        wfl |= 0x02;
        wifi_sta_get_ip(p->wifi_sta_ip);
    }
    p->wifi_sta_flags = wfl;
    p->bt_btn_pressed = (gpio_get_level(PIN_LOWER_BT_EN) == 0) ? 1 : 0;
}

static void handle_control_command(const uint8_t *data, uint16_t len)
{
    if (!s_client_authorized) {
        ESP_LOGW(TAG, "Ignoring control cmd: Client NOT authorized!");
        return;
    }
    if (len < 1) return;
    uint8_t cmd = data[0];
    uint8_t arg1 = (len > 1) ? data[1] : 0;
    ESP_LOGI(TAG, "BLE Control CMD=0x%02X arg1=%d len=%d", cmd, arg1, len);

    switch (cmd) {
    case 1: // SET RIDE MODE
        if (arg1 <= 6) {
            if (vesc_fw_is_active()) {
                vesc_request_field_weakening(0.0f, 0.94f);
            }
            EbikeData::instance().setMode((RideMode)arg1);
            ESP_LOGI(TAG, "BLE -> Ride Mode: %d", arg1);
        }
        break;
    case 2: // SET / TOGGLE LIGHT
        if (arg1 == 2) {
            headlight_set(!headlight_is_on());
        } else {
            headlight_set(arg1 != 0);
        }
        ESP_LOGI(TAG, "BLE -> Headlight: %s", headlight_is_on() ? "ON" : "OFF");
        break;
    case 3: // SET / TOGGLE HAZARD
        if (arg1 == 2) {
            turn_set(turn_active() == 3 ? 0 : 3);
        } else {
            turn_set(arg1 ? 3 : 0);
        }
        ESP_LOGI(TAG, "BLE -> Hazard: %s", turn_active() == 3 ? "ON" : "OFF");
        break;
    case 4: // SET TURN SIGNAL (0=off, 1=L, 2=R, 3=both)
        turn_set(arg1);
        ESP_LOGI(TAG, "BLE -> Turn: %d", arg1);
        break;
    case 5: // HORN (0=off, 1=on, 2=toggle)
        if (arg1 == 2) horn_set(!horn_is_on());
        else horn_set(arg1 != 0);
        ESP_LOGI(TAG, "BLE -> Horn: %s", horn_is_on() ? "ON" : "OFF");
        break;
    case 6: // RESET TRIP
        EbikeData::instance().resetTrip();
        ESP_LOGI(TAG, "BLE -> Reset Trip");
        break;
    case 7: // POWEROFF
        ESP_LOGW(TAG, "BLE -> Poweroff triggered from Android Companion App!");
        lower_shutdown();
        break;
    case 8: // TOGGLE / SET FIELD WEAKENING (0=off, 1=on, 2=toggle)
        {
            RideModeConfig mode = EbikeData::instance().getActiveMode();
            if (mode.fw_current <= 0.0f) {
                ESP_LOGW(TAG, "BLE FW_TOGGLE: не підтримується у поточному режимі (fw_current=%.1f)", mode.fw_current);
                break;
            }
            bool is_active = vesc_fw_is_active();
            bool target_on = (arg1 == 2) ? !is_active : (arg1 != 0);
            if (target_on) {
                ESP_LOGI(TAG, "BLE FW -> ON (%.1f A @ %.2f duty)", mode.fw_current, mode.fw_duty_start);
                vesc_request_field_weakening(mode.fw_current, mode.fw_duty_start);
            } else {
                ESP_LOGI(TAG, "BLE FW -> OFF (0 A)");
                vesc_request_field_weakening(0.0f, mode.fw_duty_start);
            }
        }
        break;
    default:
        ESP_LOGW(TAG, "Unknown BLE command: %d", cmd);
        break;
    }
}

static void pack_settings(BleSettingsPacket *p)
{
    memset(p, 0, sizeof(BleSettingsPacket));
    p->magic = 0xEB;
    p->version = 1;
    p->thr_src = (uint8_t)can_get_thr_src();
    p->speed_src = EbikeData::instance().getSettings().speedometer_mode;
    p->vesc_bt = can_get_vesc_bt() ? 1 : 0;
    p->lower_bt = ble_server_is_enabled() ? 1 : 0;
    p->portal = portal_active() ? 1 : 0;
    p->autolight = can_get_autolight() ? 1 : 0;
    p->auto_thr_fallback = can_get_auto_thr_fallback() ? 1 : 0;

    const EbikeSettings &st = EbikeData::instance().getSettings();
    p->pas_magnets = st.pas_magnets;
    p->wheel_diam_mm = st.wheel_diam_mm;
    p->motor_poles = st.motor_poles;
    p->thr_min = st.lower_thr_min;
    p->thr_max = st.lower_thr_max;
    p->thr_deadband = st.lower_thr_deadband;
    p->brk_min = st.lower_brk_min;
    p->brk_max = st.lower_brk_max;
    p->brk_deadband = st.lower_brk_deadband;
    p->calib_active = can_get_calib_inhibit() ? 1 : 0;
    p->horn_active = horn_is_on() ? 1 : 0;
    p->env_src = st.env_source;
    p->wifi_sta = wifi_sta_active() ? 1 : 0;
    p->reverse_enabled = st.reverse_enabled ? 1 : 0;
    p->wifi_sta_keep = wifi_sta_keep_enabled() ? 1 : 0;
}

void ble_server_notify_settings(void)
{
    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE && s_settings_handle && s_client_authorized) {
        BleSettingsPacket pkt;
        pack_settings(&pkt);
        struct os_mbuf *om = ble_hs_mbuf_from_flat(&pkt, sizeof(pkt));
        if (om) {
            ble_gatts_notify_custom(s_conn_handle, s_settings_handle, om);
        }
    }
}

static void handle_settings_command(const uint8_t *data, uint16_t len)
{
    if (!s_client_authorized) {
        ESP_LOGW(TAG, "Ignoring settings cmd: Client NOT authorized!");
        return;
    }
    if (len < 5) return; // key(1) + val(4 LE)
    uint8_t key = data[0];
    uint32_t val = 0;
    memcpy(&val, &data[1], 4);
    ESP_LOGI(TAG, "BLE Settings Write: key=%d val=%lu", key, (unsigned long)val);

    switch (key) {
    case EBT_SET_THR_SRC:
        can_set_thr_src((int)val);
        break;
    case EBT_SET_AUTO_THR_FALLBACK:
        can_set_auto_thr_fallback(val != 0);
        break;
    case EBT_SET_VESC_BT:
        can_set_vesc_bt(val != 0);
        break;
    case EBT_SET_PORTAL: {
        bool want = (val != 0);
        float spd = EbikeData::instance().getLiveData().speed_kmh;
        if (want && wifi_sta_active()) {
            ESP_LOGW(TAG, "Cannot start captive portal while Wi-Fi STA is active");
        } else if (want && spd > 1.0f) {
            ESP_LOGW(TAG, "Cannot start captive portal while moving (%.1f km/h)", spd);
        } else {
            if (want) portal_request_start();
            else portal_request_stop();
        }
        break;
    }
    case EBT_SET_AUTOLIGHT:
        can_set_autolight(val != 0);
        break;
    case EBT_SET_BRAKE_SIG:
        can_set_brake_sig_force(val != 0);
        break;
    case EBT_SET_TURN:
        turn_set(val);
        break;
    case EBT_SET_SPEED_SRC:
        if (val >= 1 && val <= 3) {
            EbikeData::instance().setSpeedometerMode((uint8_t)val);
            EbikeData::instance().saveSettings();
        }
        break;
    case EBT_SET_PAS_PULSES_PER_REV:
        if (val >= 4 && val <= 36) {
            EbikeData::instance().setPasMagnets((uint8_t)val);
            EbikeData::instance().saveSettings();
        }
        break;
    case EBT_SET_LOWER_THR_MIN:
    case EBT_SET_LOWER_THR_MAX:
    case EBT_SET_LOWER_THR_DB:
    case EBT_SET_LOWER_BRK_MIN:
    case EBT_SET_LOWER_BRK_MAX:
    case EBT_SET_LOWER_BRK_DB:
        EbikeData::instance().setLowerCalibParam(key, val);
        break;
    case EBT_SET_LOWER_CALIB_SAVE:
        EbikeData::instance().saveCalibToNvs();
        break;
    case EBT_SET_CALIB_ACTIVE:
        can_set_calib_inhibit(val != 0);
        break;
    case EBT_SET_LOWER_BT:
        ble_server_set_enabled(val != 0);
        break;
    case EBT_SET_WHEEL_DIAM_MM:
        if (val >= 200 && val <= 1000) {
            EbikeData::instance().setWheelDiameter((uint16_t)val);
            EbikeData::instance().saveSettings();
        }
        break;
    case EBT_SET_MOTOR_POLES:
        if (val >= 2 && val <= 200) {
            EbikeData::instance().setMotorPoles((uint8_t)val);
            EbikeData::instance().saveSettings();
        }
        break;
    case EBT_SET_ENV_SRC:
        if (val <= EBT_ENV_SRC_MEAN) {
            EbikeData::instance().setEnvSource((uint8_t)val);
            EbikeData::instance().saveSettings();
        }
        break;
    case EBT_SET_WIFI_STA:
        if (val != 0) wifi_sta_request_start();
        else          wifi_sta_request_stop();
        break;
    case EBT_SET_WIFI_STA_KEEP:
        wifi_sta_set_keep(val != 0);
        break;
    case EBT_SET_REVERSE_EN: {
        EbikeSettings cur = EbikeData::instance().getSettings();
        EbikeData::instance().setReverseConfig(val != 0 ? 1 : 0, cur.reverse_speed_limit, cur.reverse_current_scale);
        break;
    }
    case EBT_SET_RTC_EPOCH: {
        // Unix UTC seconds (>= 2020-01-01) -> DS3231 UTC
        if (val >= 1577836800UL) {
            const uint32_t Y2K_EPOCH = 946684800UL; // 2000-01-01 00:00:00 UTC
            uint32_t since_2000 = val - Y2K_EPOCH;
            RtcTime u = { 0, 0, (uint8_t)(since_2000 % 60UL), 1, 1, 0, 6 };
            rtc_add_minutes(&u, (int)(since_2000 / 60UL));
            if (rtc_set(&u)) {
                ESP_LOGI(TAG, "RTC synced from BLE phone (UTC 20%02u-%02u-%02u %02u:%02u:%02u)",
                         u.year, u.month, u.date, u.hour, u.min, u.sec);
            }
        }
        break;
    }
    default:
        ESP_LOGW(TAG, "Unknown setting key: %d", key);
        break;
    }

    // Реплікуємо на дисплей по CAN ЛИШЕ спільні UI-налаштування (НЕ CALIB_ACTIVE / ADC / RTC / геометрію —
    // інакше Display controls_tx_task через 2 мс скидає CALIB_ACTIVE=0 і знімає блокування мотора!)
    if (key == EBT_SET_THR_SRC || key == EBT_SET_PORTAL || key == EBT_SET_VESC_BT ||
        key == EBT_SET_LOWER_BT || key == EBT_SET_AUTOLIGHT || key == EBT_SET_SPEED_SRC ||
        key == EBT_SET_BRAKE_SIG || key == EBT_SET_TURN || key == EBT_SET_ENV_SRC) {
        uint8_t can_pkt[8];
        ebt_settings_wr_t sw = { key, (uint32_t)val };
        ebt_settings_wr_pack(can_pkt, &sw);
        can_send_std(EBT_ID_SETTINGS_WR, can_pkt);
    }

    ble_server_notify_settings();
}

static void send_auth_notify(const uint8_t *data, uint16_t len)
{
    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE && s_auth_handle) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
        if (om) {
            ble_gatts_notify_custom(s_conn_handle, s_auth_handle, om);
        }
    }
}

static void send_logs_notify(const uint8_t *data, uint16_t len)
{
    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE && s_logs_handle) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
        if (om) {
            ble_gatts_notify_custom(s_conn_handle, s_logs_handle, om);
        }
    }
}

struct BleLogRequest {
    uint8_t cmd;
    char filename[32];
};
static QueueHandle_t s_log_queue = NULL;

static void ble_log_worker_task(void *param)
{
    BleLogRequest req;
    while (true) {
        if (xQueueReceive(s_log_queue, &req, portMAX_DELAY) == pdTRUE) {
            if (!s_client_authorized) {
                uint8_t err_pkt[2] = { EBT_BLE_LOG_RSP_ERR, 0x03 }; // unauthorized
                send_logs_notify(err_pkt, sizeof(err_pkt));
                continue;
            }

            if (req.cmd == EBT_BLE_LOG_CMD_LIST_REQ) {
                static char names[50][24];
                static uint32_t sizes[50];
                int count = sd_list_logs(names, sizes, 50);
                ESP_LOGI(TAG, "BLE Log list requested. Found %d logs on SD card", count);

                for (int i = 0; i < count; i++) {
                    uint8_t pkt[1 + 1 + 1 + 4 + 24] = {0};
                    pkt[0] = EBT_BLE_LOG_RSP_FILE;
                    pkt[1] = (uint8_t)i;
                    pkt[2] = (uint8_t)count;
                    memcpy(&pkt[3], &sizes[i], 4);
                    size_t nlen = strlen(names[i]);
                    if (nlen > 23) nlen = 23;
                    memcpy(&pkt[7], names[i], nlen);
                    pkt[7 + nlen] = '\0';

                    send_logs_notify(pkt, 7 + nlen + 1);
                    vTaskDelay(pdMS_TO_TICKS(15));
                }

                uint8_t end_pkt[2] = { EBT_BLE_LOG_RSP_LIST_END, (uint8_t)count };
                send_logs_notify(end_pkt, sizeof(end_pkt));
            } else if (req.cmd == EBT_BLE_LOG_CMD_SUMMARY_REQ) {
                ESP_LOGI(TAG, "BLE Log summary requested for '%s'", req.filename);
                BleRideLogSummary summary;
                bool ok = sd_get_log_summary(req.filename, &summary);
                if (ok) {
                    uint8_t rsp[1 + sizeof(BleRideLogSummary)];
                    rsp[0] = EBT_BLE_LOG_RSP_SUMMARY;
                    memcpy(&rsp[1], &summary, sizeof(summary));
                    send_logs_notify(rsp, sizeof(rsp));
                    ESP_LOGI(TAG, "Sent summary for '%s' (samples=%lu, dist=%.2fkm, energy=%.1fWh)",
                             summary.filename, (unsigned long)summary.sample_count,
                             summary.distance_m / 1000.0f, summary.energy_dwh / 10.0f);
                } else {
                    ESP_LOGW(TAG, "Failed to get summary for '%s'", req.filename);
                    uint8_t err_pkt[2] = { EBT_BLE_LOG_RSP_ERR, 0x01 };
                    send_logs_notify(err_pkt, sizeof(err_pkt));
                }
            }
        }
    }
}

static void approve_current_pairing(void)
{
    if (!s_pairing_active) return;
    ESP_LOGI(TAG, "Pairing approved! Creating bond token.");
    s_pairing_active = false;
    s_client_authorized = true;

    uint64_t new_token = ((uint64_t)esp_random() << 32) | esp_random();
    if (new_token == 0) new_token = 1;

    // Save bond
    int slot = s_paired_count;
    if (slot >= MAX_PAIRED_DEVICES) slot = 0; // replace oldest
    else s_paired_count++;

    memcpy(s_paired_devs[slot].mac, s_current_peer_mac, 6);
    s_paired_devs[slot].token = new_token;
    nvs_save_bt_config();

    // Reply to phone: AUTH_OK + token
    uint8_t rsp[9];
    rsp[0] = EBT_BLE_AUTH_RSP_OK;
    memcpy(&rsp[1], &new_token, 8);
    send_auth_notify(rsp, sizeof(rsp));

    // Notify display via CAN
    ebt_bt_status_t st = { 2, 1, 0 }; // Paired success
    uint8_t b[8];
    ebt_bt_status_pack(b, &st);
    can_send_std(EBT_ID_BT_STATUS, b);

    // Скидаємо PIN на дисплеї, щоб модальне вікно миттєво знялося
    ebt_bt_pair_req_t req = { 0, 0, 0 };
    ebt_bt_pair_req_pack(b, &req);
    can_send_std(EBT_ID_BT_PAIR_REQ, b);

    // Одразу шлемо актуальні налаштування байка новому авторизованому клієнту
    ble_server_notify_settings();
}

static void handle_auth_command(const uint8_t *data, uint16_t len)
{
    if (len < 1) return;
    uint8_t cmd = data[0];

    if (cmd == EBT_BLE_AUTH_CMD_HELLO) {
        // Format: [0x01, name_len (1B), name_bytes (name_len), token (8B LE)]
        if (len < 2) return;
        uint8_t raw_name_len = data[1];
        if (len < (uint16_t)(2 + raw_name_len)) return;
        uint8_t copy_len = (raw_name_len > 20) ? 20 : raw_name_len;

        memset(s_connecting_dev_name, 0, sizeof(s_connecting_dev_name));
        memcpy(s_connecting_dev_name, &data[2], copy_len);

        uint64_t client_token = 0;
        if (len >= (uint16_t)(2 + raw_name_len + 8)) {
            memcpy(&client_token, &data[2 + raw_name_len], 8);
        }

        ESP_LOGI(TAG, "BLE Auth HELLO from '%s' (token=0x%llX)", s_connecting_dev_name, (unsigned long long)client_token);

        // Check if blacklisted
        if (memcmp(s_current_peer_mac, s_blacklisted_mac, 6) == 0 && esp_timer_get_time() < s_blacklist_until_us) {
            ESP_LOGW(TAG, "Client is temporarily blacklisted! Rejecting.");
            uint8_t rsp = EBT_BLE_AUTH_RSP_BLACKLIST;
            send_auth_notify(&rsp, 1);
            ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return;
        }

        // Check stored bond token
        if (client_token != 0) {
            for (int i = 0; i < s_paired_count; i++) {
                if (s_paired_devs[i].token == client_token) {
                    ESP_LOGI(TAG, "Client authorized via existing bond token!");
                    s_client_authorized = true;
                    uint8_t rsp[9];
                    rsp[0] = EBT_BLE_AUTH_RSP_OK;
                    memcpy(&rsp[1], &client_token, 8);
                    send_auth_notify(rsp, sizeof(rsp));

                    ebt_bt_status_t st = { 2, 1, 0 }; // Paired
                    uint8_t b[8];
                    ebt_bt_status_pack(b, &st);
                    can_send_std(EBT_ID_BT_STATUS, b);

                    // Одразу шлемо актуальні налаштування байка після входу по токену
                    ble_server_notify_settings();
                    return;
                }
            }
        }

        // Need new pairing!
        // Safety check: SPEED MUST BE 0!
        float speed = EbikeData::instance().getLiveData().speed_kmh;
        if (speed > 0.5f) {
            ESP_LOGW(TAG, "Pairing rejected: Bike is moving (%.1f km/h)!", speed);
            uint8_t rsp = EBT_BLE_AUTH_RSP_REJ_MOVING;
            send_auth_notify(&rsp, 1);
            ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return;
        }

        // Generate 6-digit random PIN
        s_pending_pin = 100000 + (esp_random() % 900000);
        s_pin_expire_us = esp_timer_get_time() + 60000000LL; // 60 seconds
        s_pairing_active = true;

        ESP_LOGI(TAG, "Generated Pairing PIN: %lu (valid for 60s)", (unsigned long)s_pending_pin);

        // Tell phone: PIN required (60s timeout)
        uint8_t rsp[2] = { EBT_BLE_AUTH_RSP_PIN_REQ, 60 };
        send_auth_notify(rsp, sizeof(rsp));

        // Tell Display via CAN: PIN request + Device name
        ebt_bt_pair_req_t req;
        req.pin = s_pending_pin;
        req.timeout_s = 60;
        req.flags = 0;
        uint8_t can_buf[8];
        ebt_bt_pair_req_pack(can_buf, &req);
        can_send_std(EBT_ID_BT_PAIR_REQ, can_buf);

        ebt_bt_dev_name_t dn;
        memset(&dn, 0, sizeof(dn));
        memcpy(dn.name, s_connecting_dev_name, sizeof(dn.name));
        ebt_bt_dev_name_pack(can_buf, &dn);
        can_send_std(EBT_ID_BT_DEV_NAME, can_buf);

        ebt_bt_status_t st = { 1, 0, 0 }; // Pairing active (not yet authorized -> client_count=0)
        ebt_bt_status_pack(can_buf, &st);
        can_send_std(EBT_ID_BT_STATUS, can_buf);
    }
    else if (cmd == EBT_BLE_AUTH_CMD_SUBMIT_PIN) {
        if (len < 5) return;
        uint32_t submitted_pin = 0;
        memcpy(&submitted_pin, &data[1], 4);

        int64_t now = esp_timer_get_time();
        if (s_pairing_active && now < s_pin_expire_us && submitted_pin == s_pending_pin) {
            ESP_LOGI(TAG, "PIN verified successfully!");
            approve_current_pairing();
        } else {
            ESP_LOGW(TAG, "PIN check FAILED (submitted: %lu, expected: %lu, active: %d)",
                     (unsigned long)submitted_pin, (unsigned long)s_pending_pin, s_pairing_active);
            s_pairing_active = false;
            uint8_t rsp = EBT_BLE_AUTH_RSP_PIN_FAIL;
            send_auth_notify(&rsp, 1);
            ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);

            ebt_bt_status_t st = { 3, 0, 0 }; // Failed
            uint8_t b[8];
            ebt_bt_status_pack(b, &st);
            can_send_std(EBT_ID_BT_STATUS, b);
        }
    }
    else if (cmd == EBT_BLE_AUTH_CMD_UNPAIR) {
        if (!s_client_authorized) {
            ESP_LOGW(TAG, "Ignoring UNPAIR request from unauthorized client!");
            return;
        }
        ESP_LOGI(TAG, "Client requested UNPAIR: clearing saved bonds");
        s_paired_count = 0;
        memset(s_paired_devs, 0, sizeof(s_paired_devs));
        nvs_save_bt_config();
        s_client_authorized = false;
        ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static int gatt_svr_chr_access(uint16_t conn_handle, uint16_t attr_handle,
                               struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    const ble_uuid_t *uuid = ctxt->chr->uuid;

    if (ble_uuid_cmp(uuid, &s_tele_chr_uuid.u) == 0) {
        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            BleTelemetryPacket pkt;
            if (s_client_authorized) {
                pack_telemetry(&pkt);
            } else {
                memset(&pkt, 0, sizeof(pkt));
            }
            int rc = os_mbuf_append(ctxt->om, &pkt, sizeof(pkt));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
    } else if (ble_uuid_cmp(uuid, &s_ctrl_chr_uuid.u) == 0) {
        if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
            uint8_t buf[32];
            uint16_t out_len = 0;
            int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &out_len);
            if (rc != 0) {
                return BLE_ATT_ERR_UNLIKELY;
            }
            handle_control_command(buf, out_len);
            return 0;
        }
    } else if (ble_uuid_cmp(uuid, &s_auth_chr_uuid.u) == 0) {
        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            uint8_t status = s_client_authorized ? 1 : 0;
            int rc = os_mbuf_append(ctxt->om, &status, 1);
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        } else if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
            uint8_t buf[64];
            uint16_t out_len = 0;
            int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &out_len);
            if (rc != 0) {
                return BLE_ATT_ERR_UNLIKELY;
            }
            handle_auth_command(buf, out_len);
            return 0;
        }
    } else if (ble_uuid_cmp(uuid, &s_settings_chr_uuid.u) == 0) {
        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            BleSettingsPacket pkt;
            if (s_client_authorized) {
                pack_settings(&pkt);
            } else {
                memset(&pkt, 0, sizeof(pkt));
            }
            int rc = os_mbuf_append(ctxt->om, &pkt, sizeof(pkt));
            return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        } else if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
            uint8_t buf[32];
            uint16_t out_len = 0;
            int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &out_len);
            if (rc != 0) {
                return BLE_ATT_ERR_UNLIKELY;
            }
            handle_settings_command(buf, out_len);
            return 0;
        }
    } else if (ble_uuid_cmp(uuid, &s_logs_chr_uuid.u) == 0) {
        if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
            uint8_t buf[64];
            uint16_t out_len = 0;
            int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &out_len);
            if (rc != 0 || out_len < 1) {
                return BLE_ATT_ERR_UNLIKELY;
            }
            uint8_t cmd = buf[0];
            BleLogRequest req = {};
            req.cmd = cmd;
            if (cmd == EBT_BLE_LOG_CMD_SUMMARY_REQ && out_len > 1) {
                size_t flen = out_len - 1;
                if (flen > 31) flen = 31;
                memcpy(req.filename, &buf[1], flen);
                req.filename[flen] = '\0';
            }
            if (s_log_queue) {
                xQueueSend(s_log_queue, &req, 0);
            }
            return 0;
        }
    }

    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                // TELEMETRY: NOTIFY + READ
                .uuid = &s_tele_chr_uuid.u,
                .access_cb = gatt_svr_chr_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_telemetry_handle,
            },
            {
                // CONTROL: WRITE + WRITE_NO_RSP
                .uuid = &s_ctrl_chr_uuid.u,
                .access_cb = gatt_svr_chr_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                // AUTH: READ + WRITE + NOTIFY
                .uuid = &s_auth_chr_uuid.u,
                .access_cb = gatt_svr_chr_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_auth_handle,
            },
            {
                // SETTINGS: READ + WRITE + NOTIFY
                .uuid = &s_settings_chr_uuid.u,
                .access_cb = gatt_svr_chr_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_settings_handle,
            },
            {
                // LOGS: WRITE + WRITE_NO_RSP + NOTIFY
                .uuid = &s_logs_chr_uuid.u,
                .access_cb = gatt_svr_chr_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_logs_handle,
            },
            {} // terminator
        },
    },
    {} // terminator
};

static void ble_advertise(void)
{
    if (!s_bt_enabled) return;

    if (ble_gap_adv_active()) {
        ble_gap_adv_stop();
    }

    struct ble_gap_adv_params adv_params;
    struct ble_hs_adv_fields fields;
    int rc;

    memset(&fields, 0, sizeof(fields));

    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

    fields.name = (uint8_t *)DEVICE_NAME;
    fields.name_len = strlen(DEVICE_NAME);
    fields.name_is_complete = 1;

    fields.uuids16 = (ble_uuid16_t[]) { s_svc_uuid };
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "Error setting adv fields: rc=%d", rc);
        return;
    }

    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = BLE_GAP_ADV_FAST_INTERVAL1_MIN;
    adv_params.itvl_max = BLE_GAP_ADV_FAST_INTERVAL1_MAX;

    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, ble_gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "Error starting advertising: rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "Advertising as '%s' (UUID 0x%04X)...", DEVICE_NAME, EBT_BLE_SVC_UUID);
    }
}

static int ble_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        ESP_LOGI(TAG, "BLE connection %s; status=%d handle=%d",
                 event->connect.status == 0 ? "ESTABLISHED" : "FAILED",
                 event->connect.status, event->connect.conn_handle);
        if (event->connect.status == 0) {
            s_conn_handle = event->connect.conn_handle;
            s_connected = true;
            s_client_authorized = false; // requires auth handshake!

            // Retrieve peer MAC address
            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
                memcpy(s_current_peer_mac, desc.peer_ota_addr.val, 6);
                ESP_LOGI(TAG, "Peer MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                         s_current_peer_mac[5], s_current_peer_mac[4], s_current_peer_mac[3],
                         s_current_peer_mac[2], s_current_peer_mac[1], s_current_peer_mac[0]);
            }

            // Connection parameters update: supervision timeout 2.0s (200 * 10ms)
            // Low latency connection interval (15ms - 25ms) for rock-solid 10 Hz telemetry streaming
            struct ble_gap_upd_params params = {
                .itvl_min = 12, // 15 ms
                .itvl_max = 20, // 25 ms
                .latency = 0,
                .supervision_timeout = 200, // 2000 ms
                .min_ce_len = 0,
                .max_ce_len = 0,
            };
            ble_gap_update_params(event->connect.conn_handle, &params);
        } else {
            ble_advertise();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE disconnected; reason=%d", event->disconnect.reason);
        horn_set(false); // SAFETY: гудок ніколи не залипне при обриві BLE!
        s_connected = false;
        s_client_authorized = false;
        s_pairing_active = false;
        s_telemetry_subscribed = false;
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;

        // Broadcast to CAN
        {
            ebt_bt_status_t st = { 0, 0, 0 };
            uint8_t b[8];
            ebt_bt_status_pack(b, &st);
            can_send_std(EBT_ID_BT_STATUS, b);
        }

        ble_advertise();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "BLE subscribe event; attr_handle=%d cur_notify=%d",
                 event->subscribe.attr_handle, event->subscribe.cur_notify);
        if (event->subscribe.attr_handle == s_telemetry_handle) {
            s_telemetry_subscribed = event->subscribe.cur_notify;
            ESP_LOGI(TAG, "Telemetry notify %s", s_telemetry_subscribed ? "ENABLED" : "DISABLED");
        }
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        ble_advertise();
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "BLE MTU updated: handle=%d mtu=%d",
                 event->mtu.conn_handle, event->mtu.value);
        return 0;

    default:
        return 0;
    }
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);

    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    assert(rc == 0);

    ESP_LOGI(TAG, "NimBLE host synced, starting advertising");
    ble_advertise();
}

static void on_reset(int reason)
{
    ESP_LOGE(TAG, "NimBLE host reset; reason=%d", reason);
}

void ble_server_clear_bonds(void)
{
    ESP_LOGI(TAG, "Clearing all saved BLE bonds from NVS");
    s_paired_count = 0;
    memset(s_paired_devs, 0, sizeof(s_paired_devs));
    nvs_save_bt_config();
    s_client_authorized = false;
    if (s_connected && s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    ebt_bt_status_t st = { 0, 0, 0 };
    uint8_t b[8];
    ebt_bt_status_pack(b, &st);
    can_send_std(EBT_ID_BT_STATUS, b);
}

static void ble_telemetry_task(void *arg)
{
    BleTelemetryPacket pkt = {};
    static int64_t last_pair_broadcast_us = 0;
    static int64_t last_status_us = 0;

    while (true) {
        int64_t now_us = esp_timer_get_time();

        // 1. Постійний broadcast поточного статусу BT (state, client_count, activity) кожні 500мс
        if (now_us - last_status_us >= 500000LL) {
            last_status_us = now_us;
            uint8_t st_val = 0;
            if (!s_bt_enabled) st_val = 4;
            else if (s_pairing_active) st_val = 1;
            else if (s_connected && s_client_authorized) st_val = 2;
            else st_val = 0; // ready / advertising

            uint8_t act = (s_connected && s_client_authorized && s_telemetry_subscribed) ? 1 : 0;
            uint8_t auth_cnt = (s_connected && s_client_authorized) ? 1 : 0;
            ebt_bt_status_t st = { st_val, auth_cnt, act };
            uint8_t b[8];
            ebt_bt_status_pack(b, &st);
            can_send_std(EBT_ID_BT_STATUS, b);

            // Watchdog: якщо BT увімкнено, а реклама зупинилася і немає з'єднання — перезапускаємо рекламу
            if (s_bt_enabled && !s_connected && !ble_gap_adv_active()) {
                ESP_LOGI(TAG, "Watchdog: restarting BLE advertising");
                ble_advertise();
            }
        }

        // 2. Поки триває процес сполучення — періодично (раз на 1 с) нагадуємо дисплею по CAN про PIN і час
        if (s_pairing_active) {
            if (now_us - last_pair_broadcast_us >= 1000000LL) {
                last_pair_broadcast_us = now_us;
                int rem_s = (int)((s_pin_expire_us - now_us) / 1000000LL);
                if (rem_s > 0) {
                    ebt_bt_pair_req_t req = { s_pending_pin, (uint8_t)rem_s, 0 };
                    uint8_t can_buf[8];
                    ebt_bt_pair_req_pack(can_buf, &req);
                    can_send_std(EBT_ID_BT_PAIR_REQ, can_buf);

                    ebt_bt_dev_name_t dn = {};
                    memcpy(dn.name, s_connecting_dev_name, sizeof(dn.name));
                    ebt_bt_dev_name_pack(can_buf, &dn);
                    can_send_std(EBT_ID_BT_DEV_NAME, can_buf);
                } else {
                    ESP_LOGW(TAG, "Pairing PIN expired after 60s timeout");
                    s_pairing_active = false;
                    ebt_bt_status_t st = { 3, 0, 0 }; // Failed / expired
                    uint8_t b[8];
                    ebt_bt_status_pack(b, &st);
                    can_send_std(EBT_ID_BT_STATUS, b);
                }
            }
        }

        if (s_connected && s_client_authorized && s_telemetry_subscribed && s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
            pack_telemetry(&pkt);
            struct os_mbuf *om = ble_hs_mbuf_from_flat(&pkt, sizeof(pkt));
            if (om) {
                int rc = ble_gatts_notify_custom(s_conn_handle, s_telemetry_handle, om);
                if (rc != 0) {
                    ESP_LOGD(TAG, "notify_custom rc=%d", rc);
                }
            }
        }

        // 3. Onboard RGB LED (GPIO 48) status indication
        static int s_led_cnt = 0;
        if (++s_led_cnt >= 2) { // 10 Hz update
            s_led_cnt = 0;
            static bool s_blink = false;
            s_blink = !s_blink;
            if (!s_bt_enabled) {
                ws2812_clear_board();
            } else if (pkt.fault_code != 0) {
                ws2812_set_board_rgb(50, 0, 0); // Fault: Red
            } else if (s_pairing_active) {
                if (s_blink) ws2812_set_board_rgb(45, 35, 0); // Pairing: Yellow blink
                else ws2812_clear_board();
            } else if (s_client_authorized) {
                ws2812_set_board_rgb(0, 35, 8); // Connected: Solid Green
            } else {
                ws2812_set_board_rgb(0, 15, 25); // Standby / Advertising: Soft Cyan
            }
        }

        vTaskDelay(pdMS_TO_TICKS(50)); // 20 Hz telemetry stream (twice as responsive for dashboard)
    }
}

static void ble_hw_button_task(void *arg)
{
    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << PIN_LOWER_BT_EN);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&io);

    int hold_ms = 0;
    bool approved_this_hold = false;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (gpio_get_level(PIN_LOWER_BT_EN) == 0) { // Active-LOW button / Hall sensor
            hold_ms += 50;
            if (s_pairing_active && hold_ms == 500) {
                // Short hold (0.5s) while pairing is active confirms pairing without display!
                ESP_LOGW(TAG, "Hardware button (GPIO2) pressed during pairing -> APPROVING DEVICE!");
                approve_current_pairing();
                approved_this_hold = true;
            } else if (!approved_this_hold && hold_ms == 3000) { // exactly reached 3.0s
                ESP_LOGW(TAG, "Hardware button (LOWER_BT_EN / GPIO2) held 3s -> toggling BT!");
                ble_server_set_enabled(!s_bt_enabled);
            } else if (!approved_this_hold && hold_ms == 8000) { // held 8s -> CLEAR BONDS
                ESP_LOGW(TAG, "Hardware button held 8s -> CLEARING ALL SAVED BLE BONDS!");
                ble_server_clear_bonds();
            }
        } else {
            hold_ms = 0;
            approved_this_hold = false;
        }
    }
}

static void ble_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE Host Task running on Core %d", xPortGetCoreID());
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_server_start(void)
{
    ESP_LOGI(TAG, "Starting BLE GATT Server on Core 0...");

    nvs_load_bt_config();

    esp_err_t ret = nimble_port_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init nimble port: %d", ret);
        return;
    }

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_svc_gap_device_name_set failed: %d", rc);
    }

    rc = ble_gatts_count_cfg(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed: %d", rc);
        return;
    }

    rc = ble_gatts_add_svcs(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed: %d", rc);
        return;
    }

    // Host task on Core 0
    nimble_port_freertos_init(ble_host_task);

    // Telemetry sender task pinned to Core 0 with priority 3
    xTaskCreatePinnedToCore(ble_telemetry_task, "ble_tele", 4096, NULL, 3, NULL, 0);

    // Hardware button monitor task (GPIO 2) — 4096 B stack needed for NVS write + NimBLE + ESP_LOG
    xTaskCreatePinnedToCore(ble_hw_button_task, "ble_btn", 4096, NULL, 2, NULL, 0);

    // Log sync worker queue & task on Core 0
    s_log_queue = xQueueCreate(8, sizeof(BleLogRequest));
    xTaskCreatePinnedToCore(ble_log_worker_task, "ble_logs", 5120, NULL, 2, NULL, 0);

    ESP_LOGI(TAG, "BLE Server initialized successfully (Enabled=%d).", s_bt_enabled);
}
