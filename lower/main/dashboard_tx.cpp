#include "dashboard_tx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/twai.h"
#include "driver/gpio.h"
#include "config.h"
#include "esp_log.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ebt_enums.h"   // EBT_IND_*
#include "ebike_data.h"
#include "rtc_ds3231.h"
#include "esp_timer.h"
#include "can_link.h"   // vesc_online()
#include "vesc_id.h"    // vesc_fw_is_active()
#include "bme280.h"
#include "speed_sensor.h"
#include "pas_sensor.h"
#include "portal.h"
#include "gps.h"
#include "sd_storage.h"

static esp_err_t send_std(uint16_t id, const uint8_t d[8])
{
    twai_message_t m = {};
    m.identifier = id; m.extd = 0; m.data_length_code = 8;
    for (int i = 0; i < 8; i++) m.data[i] = d[i];
    return twai_transmit(&m, pdMS_TO_TICKS(10));
}

static volatile bool s_tx_paused = false;

void dashboard_tx_pause(bool pause)
{
    s_tx_paused = pause;
}

static void tx_task(void *arg)
{
    uint8_t hb = 0;
    int tick = 0;   // 0..19, повний цикл = 1 с при базі 50 мс
    while (true) {
        if (s_tx_paused) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        EbikeLive live = EbikeData::instance().getLiveData();
        uint8_t buf[8];

        // ── 20 Гц: PRIMARY + MOTOR ──────────────────────────────────────────
        ebt_dash_primary_t p = {};
        p.speed_kmh = live.speed_kmh;
        p.motor_current_a = live.current;
        float pw_clamped = fminf(32767.0f, fmaxf(-32768.0f, live.power));
        p.power_w = (int16_t)lroundf(pw_clamped);
        p.ride_mode = live.current_mode;
        ebt_dash_primary_pack(buf, &p);
        esp_err_t e = send_std(EBT_ID_DASH_PRIMARY, buf);

        ebt_dash_motor_t mo = {};
        mo.erpm = (int32_t)live.erpm;
        mo.duty = live.duty;
        ebt_dash_motor_pack(buf, &mo);
        send_std(EBT_ID_DASH_MOTOR, buf);

        // 20 Гц: телеметрія локального АЦП для екрана калібрування на дисплеї
        ebt_calib_tele_t ct = {};
        ct.thr_raw = (uint16_t)lower_throttle_read_raw();
        ct.brk_raw = (uint16_t)lower_brake_read_raw();
        ct.thr_pm  = lower_throttle_permille();
        ct.brk_pm  = lower_brake_permille();
        ebt_calib_tele_pack(buf, &ct);
        send_std(EBT_ID_CALIB_TELE, buf);

        // ── 10 Гц: LOWER_HB + INDIC + PULSE_TELE ───────────────────────────
        if (tick % 2 == 0) {
            ebt_lower_hb_t h = {};
            h.counter = hb++; h.proto_ver = EBT_PROTO_VERSION;
            ebt_lower_hb_pack(buf, &h);
            send_std(EBT_ID_LOWER_HB, buf);

            ebt_dash_indic_t in = {};
            uint8_t ind = 0;
            if (headlight_is_on()) ind |= EBT_IND_HEAD;
            if (headlight_high_is_on()) ind |= EBT_IND_HIGH;
            if (stoplight_is_on()) ind |= EBT_IND_BRAKE;
            if (horn_is_on()) ind |= EBT_IND_HORN;
            const int turn = turn_active();
            if (turn == 1 || turn == 3) ind |= EBT_IND_TURN_L;
            if (turn == 2 || turn == 3) ind |= EBT_IND_TURN_R;
            if (vesc_fw_is_active()) ind |= EBT_IND_FWEAK;
            if (live.pas_active) ind |= EBT_IND_PAS;
            in.ind = ind;
            in.pas_level = live.pas_active ? 1 : 0;
            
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
            in.fault_code = fault;
            in.link = (vesc_online() ? EBT_LINK_VESC_OK : 0)
                    | (portal_active() ? EBT_LINK_PORTAL_ON : 0)
                    | (EbikeData::instance().getSettings().reverse_enabled ? EBT_LINK_REVERSE_ENABLED : 0)
                    | (wifi_sta_active() ? EBT_LINK_WIFI_STA_ON : 0)
                    | (wifi_sta_has_ip() ? EBT_LINK_WIFI_STA_IP : 0)
                    | (gpio_get_level(PIN_LOWER_BT_EN) == 0 ? EBT_LINK_BT_BTN : 0)
                    | (wifi_sta_keep_enabled() ? EBT_LINK_WIFI_STA_KEEP : 0)
                    | (can_get_vesc_bt() ? EBT_LINK_VESC_BT_ON : 0);
            in.bb_active = sd_bb_is_active() ? 1 : 0;
            in.bb_rem_s  = sd_bb_remaining_s();
            ebt_dash_indic_pack(buf, &in);
            send_std(EBT_ID_DASH_INDIC, buf);

            ebt_pulse_tele_t pt = {};
            pt.wheel_pulses = (uint16_t)(SpeedSensor::instance().getPulseCount() & 0xFFFF);
            pt.pas_pulses = (uint16_t)(PasSensor::instance().getPulseCount() & 0xFFFF);
            pt.pas_cadence_x10 = (uint16_t)(live.pas_cadence_rpm * 10.0f);
            pt.pas_active = live.pas_active ? 1 : 0;
            pt.pas_magnets = EbikeData::instance().getSettings().pas_magnets;
            ebt_pulse_tele_pack(buf, &pt);
            send_std(EBT_ID_PULSE_TELE, buf);
        }

        // ── 5 Гц: BATTERY ───────────────────────────────────────────────────
        if (tick % 4 == 0) {
            ebt_dash_batt_t b = {};
            b.voltage_v    = live.voltage;
            b.soc_pct      = live.battery_percent;
            b.current_in_a = live.current;
            float wh_c = fminf(65535.0f, fmaxf(0.0f, live.total_wh));
            b.wh_used      = (uint16_t)wh_c;
            ebt_dash_batt_pack(buf, &b);
            send_std(EBT_ID_DASH_BATTERY, buf);
        }

        // ── 2 Гц: TEMPS ─────────────────────────────────────────────────────
        if (tick % 10 == 0) {
            ebt_dash_temps_t t = {};
            t.t_fet = live.temp_mosfet; t.t_mot = live.temp_motor;
            float t_amb = 0.0f, press_hpa = 0.0f, hum_pct = 0.0f;
            uint8_t active_src = EBT_ENV_ACTIVE_NONE;
            if (EbikeData::instance().resolveEnvData(&t_amb, &press_hpa, &hum_pct, &active_src)) {
                t.t_amb = t_amb;
                t.humidity = (uint8_t)fminf(100.0f, fmaxf(0.0f, hum_pct));
            }
            ebt_dash_temps_pack(buf, &t);
            send_std(EBT_ID_DASH_TEMPS, buf);
        }

        // ── 1 Гц: TRIP + TIME + ENV + логи ───────────────────────────────────
        if (tick == 0) {
            ebt_dash_env_t env = {};
            float t_amb = 0.0f, press_hpa = 0.0f, hum_pct = 0.0f;
            uint8_t active_src = EBT_ENV_ACTIVE_NONE;
            if (EbikeData::instance().resolveEnvData(&t_amb, &press_hpa, &hum_pct, &active_src)) {
                env.t_amb = t_amb;
                env.press_hpa = press_hpa;
                env.humidity = (uint8_t)fminf(100.0f, fmaxf(0.0f, hum_pct));
                env.flags = EBT_ENV_FLAG_VALID | EBT_ENV_ACTIVE_SET(active_src);
            } else {
                env.flags = 0;
            }
            ebt_dash_env_pack(buf, &env);
            send_std(EBT_ID_DASH_ENV, buf);

            // 1 Гц: IP та стан домашнього Wi-Fi STA (0x10B)
            ebt_wifi_ip_t wip = {};
            if (wifi_sta_has_ip()) {
                wifi_sta_get_ip(wip.ip);
                wip.state = 2;
            } else if (wifi_sta_active()) {
                wip.state = 1;
            } else {
                wip.state = 0;
            }
            ebt_wifi_ip_pack(buf, &wip);
            send_std(EBT_ID_WIFI_IP, buf);
            RtcTime now = {};
            bool have_time = rtc_get_cached(&now);

            static bool s_vesc_was_online = false;
            bool vesc_on = (esp_timer_get_time() - vesc_last_seen_us()) < 5000000;  // 5 с
            if (vesc_on != s_vesc_was_online) {
                s_vesc_was_online = vesc_on;
                if (vesc_on) ESP_LOGI("VESC", "online");
                else         ESP_LOGW("VESC", "offline >5s");
            }
            if (vesc_on) {
                // Час тут СИРИЙ з RTC (UTC) — навмисно: при діагностиці видно, що
                // реально лежить у мікросхемі. Локальний час — на дашборді.
                ESP_LOGI("VESC", "%02d:%02d:%02dZ  V=%.1f I=%.1f ERPM=%.0f spd=%.1f Tf=%.0f Tm=%.0f Wh=%.1f bat=%d%%",
                    have_time ? now.hour : 0, have_time ? now.min : 0, have_time ? now.sec : 0,
                    live.voltage, live.current, live.erpm, live.speed_kmh,
                    live.temp_mosfet, live.temp_motor, live.total_wh, live.battery_percent);
            }
            twai_status_info_t st; twai_get_status_info(&st);
            ESP_LOGI("CAN", "tx=%s state=%d TEC=%d txfail=%d buserr=%d",
                esp_err_to_name(e), (int)st.state, (int)st.tx_error_counter,
                (int)st.tx_failed_count, (int)st.bus_error_count);

            ebt_dash_trip_t tr = {};
            float odo_m_f   = fmaxf(0.0f, live.odo_km * 1000.0f);
            float trip_dm_f = fminf(65535.0f, fmaxf(0.0f, live.trip_km * 100.0f));
            tr.odo_m    = (uint32_t)odo_m_f;                    // метри
            tr.trip_dm  = (uint16_t)trip_dm_f;                  // десятки метрів (×10 м)
            tr.trip_min = live.trip_min;                        // час У РУСІ (стоянки не рахуються)
            ebt_dash_trip_pack(buf, &tr);
            send_std(EBT_ID_DASH_TRIP, buf);

            GpsDiag gdiag = {};
            gps_get_diag(&gdiag);
            uint8_t gps_st = EBT_GPS_STATE_NA;
            if (gdiag.has_fix)            gps_st = EBT_GPS_STATE_OK;
            else if (gdiag.sentences > 0) gps_st = EBT_GPS_STATE_NO_FIX;
            uint8_t gps_fl = EBT_GPS_FLAGS_MAKE(gps_st, gdiag.sats);

            ebt_dash_time_t tm = {};
            if (have_time) {
                // RTC тримає UTC. Локальний час = UTC + зсув поясу (+DST, режим
                // off/auto/on). Нормалізацію (перенос доби/місяця/року + dow)
                // робить rtc_add_minutes — вона ж використовується для GPS.
                RtcTime local = now;
                rtc_add_minutes(&local, EbikeData::instance().effectiveTzOffsetMin(now));
                tm.hour  = local.hour;
                tm.min   = local.min;
                tm.sec   = local.sec;
                tm.date  = local.date;
                tm.month = local.month;
                tm.year  = local.year;
                tm.dow   = local.dow;
            }
            tm.gps_flags = gps_fl;
            ebt_dash_time_pack(buf, &tm);
            send_std(EBT_ID_DASH_TIME, buf);
        }

        if (++tick >= 20) tick = 0;
        vTaskDelay(pdMS_TO_TICKS(50));   // 20 Гц база
    }
}

// CORE 1: телеметрія — частина CAN-стеку, тримаємо подалі від WiFi (core 0).
void dashboard_tx_start(void) { xTaskCreatePinnedToCore(tx_task, "dash_tx", 4096, NULL, 8, NULL, 1); }