#include "can_link.h"
#include "can_ota.h"
#include "screenshot.h"
#include "config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "screensaver.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/twai.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "build_info.h"
#include "ui.h"

static const char *TAG = "CAN";
static portMUX_TYPE s_rx_mux = portMUX_INITIALIZER_UNLOCKED;
static DisplayRxData s_rx = {};
static volatile int64_t s_last_hb_us = 0;
static const int64_t LINK_TIMEOUT_US = 500000;   // таймаут лінка з нижньою платою (0.5 с)

const DisplayRxData& display_rx(void) { return s_rx; }

DisplayRxData display_rx_copy(void) {
    DisplayRxData copy;
    taskENTER_CRITICAL(&s_rx_mux);
    copy = s_rx;
    taskEXIT_CRITICAL(&s_rx_mux);
    return copy;
}

void can_send_display_version(void) {
    ebt_board_ver_t v;
    v.build_num = EBT_BUILD_NUMBER;
#ifdef EBT_BUILD_YEAR
    v.year      = EBT_BUILD_YEAR;
    v.month     = EBT_BUILD_MONTH;
    v.day       = EBT_BUILD_DAY;
    v.hour      = EBT_BUILD_HOUR;
    v.min       = EBT_BUILD_MIN;
#else
    v.year      = 2026;
    v.month     = 10;
    v.day       = 15;
    v.hour      = 0;
    v.min       = 0;
#endif
    uint8_t buf[8];
    ebt_board_ver_pack(buf, &v);
    can_send_std(EBT_ID_SCREEN_VER, buf);
}

// true, якщо останній LOWER_HB свіжіший за LINK_TIMEOUT_US.
// Рахує стан НА ВИМОГУ (за віком останнього heartbeat), тому не залежить
// від того, що ще їздить шиною — навіть коли VESC безперервно молотить
// extended-кадрами, втрата нижньої плати визначиться за ~0.5 с.
bool can_link_lower_online(void) {
    return (esp_timer_get_time() - s_last_hb_us) < LINK_TIMEOUT_US;
}


static void process_frame(const twai_message_t &msg)
{
    if (msg.extd) return;   // кадри VESC (29-bit) екрану не цікаві

    if (msg.identifier == EBT_ID_OTA_CMD || msg.identifier == EBT_ID_OTA_DATA) {
        can_ota_rx_frame(msg);
        return;
    }

    if (msg.identifier == EBT_ID_SNAP_CMD) {
        screenshot_can_rx_frame(msg.data);
        return;
    }

    switch (msg.identifier) {
            case EBT_ID_DASH_PRIMARY: {
                ebt_dash_primary_t p; ebt_dash_primary_unpack(msg.data,&p);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.speed_kmh=p.speed_kmh; s_rx.motor_current_a=p.motor_current_a;
                s_rx.power_w=p.power_w; s_rx.ride_mode=p.ride_mode;
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_DASH_BATTERY: {
                ebt_dash_batt_t b; ebt_dash_batt_unpack(msg.data,&b);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.voltage_v=b.voltage_v; s_rx.soc_pct=b.soc_pct;
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_DASH_TIME: {
                ebt_dash_time_t tm; ebt_dash_time_unpack(msg.data,&tm);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.hour=tm.hour; s_rx.min=tm.min; s_rx.sec=tm.sec;
                s_rx.date=tm.date; s_rx.month=tm.month; s_rx.year=tm.year; s_rx.dow=tm.dow;
                s_rx.gps_state = EBT_GPS_STATE_GET(tm.gps_flags);
                s_rx.gps_sats  = EBT_GPS_SATS_GET(tm.gps_flags);
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_DASH_TEMPS: {
                ebt_dash_temps_t t; ebt_dash_temps_unpack(msg.data,&t);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.t_fet=t.t_fet; s_rx.t_mot=t.t_mot;
                // Якщо 0x108 ще жодного разу не приходив (стара прошивка низу) — фолбек на 0x102
                if (!s_rx.env_frame_seen && t.t_amb > -50.0f && (t.t_amb != 0.0f || t.humidity != 0)) {
                    s_rx.t_amb = t.t_amb;
                    s_rx.humidity = t.humidity;
                    s_rx.env_valid = true;
                }
                taskEXIT_CRITICAL(&s_rx_mux);
                static int64_t last=0; int64_t now=esp_timer_get_time();
                if (now-last>1000000) { last=now;
                    ESP_LOGD("DASH","Tf=%.0f Tm=%.0f odo=%lum trip=%u(x10m) vesc=%d",
                        s_rx.t_fet, s_rx.t_mot, (unsigned long)s_rx.odo_m,
                        (unsigned)s_rx.trip_dm, s_rx.vesc_online);
                }
                break; }
            case EBT_ID_DASH_ENV: {
                ebt_dash_env_t env; ebt_dash_env_unpack(msg.data, &env);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.env_frame_seen = true;
                s_rx.t_amb = env.t_amb;
                s_rx.press_hpa = env.press_hpa;
                s_rx.humidity = env.humidity;
                if (env.flags != 0) {
                    s_rx.env_valid = (env.flags & EBT_ENV_FLAG_VALID) != 0;
                    s_rx.env_src_active = EBT_ENV_ACTIVE_GET(env.flags);
                } else {
                    // Зворотна сумісність або явний NA (flags == 0 && всі поля 0)
                    bool legacy_ok = (env.press_hpa > 300.0f || env.t_amb != 0.0f || env.humidity != 0);
                    s_rx.env_valid = legacy_ok;
                    s_rx.env_src_active = legacy_ok ? EBT_ENV_ACTIVE_LWR : EBT_ENV_ACTIVE_NONE;
                }
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_DASH_INDIC: {
                ebt_dash_indic_t in; ebt_dash_indic_unpack(msg.data,&in);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.ind_flags=in.ind; s_rx.fault_code=in.fault_code;
                s_rx.vesc_online    = (in.link & EBT_LINK_VESC_OK) != 0;
                s_rx.portal_on      = (in.link & EBT_LINK_PORTAL_ON) != 0;
                s_rx.wifi_sta_on    = (in.link & EBT_LINK_WIFI_STA_ON) != 0;
                s_rx.wifi_sta_ip_ok = (in.link & EBT_LINK_WIFI_STA_IP) != 0;
                s_rx.bt_btn_pressed = (in.link & EBT_LINK_BT_BTN) != 0;
                s_rx.wifi_sta_keep  = (in.link & EBT_LINK_WIFI_STA_KEEP) != 0;
                s_rx.vesc_bt_on     = (in.link & EBT_LINK_VESC_BT_ON) != 0;
                s_rx.bb_active      = (in.bb_active != 0);
                s_rx.bb_rem_s       = in.bb_rem_s;
                s_rx.indic_seen     = true;
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_WIFI_IP: {
                ebt_wifi_ip_t wip; ebt_wifi_ip_unpack(msg.data, &wip);
                taskENTER_CRITICAL(&s_rx_mux);
                memcpy(s_rx.wifi_ip, wip.ip, 4);
                s_rx.wifi_sta_ip_ok = (wip.state == 2);
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_LOWER_VER: {
                ebt_board_ver_t v;
                ebt_board_ver_unpack(msg.data, &v);
                char tmp_ver[32];
                snprintf(tmp_ver, sizeof(tmp_ver), "b%u (%04u-%02u-%02u %02u:%02u)",
                         v.build_num, v.year, v.month, v.day, v.hour, v.min);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.lower_ver_valid = true;
                s_rx.lower_build_num = v.build_num;
                memcpy(s_rx.lower_build_str, tmp_ver, sizeof(s_rx.lower_build_str));
                taskEXIT_CRITICAL(&s_rx_mux);
                ESP_LOGI("VERSION", "Lower FW version: %s", tmp_ver);
                break;
            }
            case EBT_ID_CALIB_TELE: {
                ebt_calib_tele_t ct;
                ebt_calib_tele_unpack(msg.data, &ct);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.lower_thr_raw = ct.thr_raw;
                s_rx.lower_brk_raw = ct.brk_raw;
                s_rx.lower_thr_pm  = ct.thr_pm;
                s_rx.lower_brk_pm  = ct.brk_pm;
                taskEXIT_CRITICAL(&s_rx_mux);
                break;
            }
            case EBT_ID_PULSE_TELE: {
                ebt_pulse_tele_t pt;
                ebt_pulse_tele_unpack(msg.data, &pt);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.wheel_pulses    = pt.wheel_pulses;
                s_rx.pas_pulses      = pt.pas_pulses;
                s_rx.pas_cadence_rpm = pt.pas_cadence_x10 / 10.0f;
                s_rx.pas_magnets     = pt.pas_magnets;
                taskEXIT_CRITICAL(&s_rx_mux);
                break;
            }
            case EBT_ID_LOWER_HB: {
                bool was_offline = !can_link_lower_online();
                s_last_hb_us = esp_timer_get_time();
                if (was_offline) {
                    ESP_LOGI("VERSION", "Lower came online, sending Display build version (b%u)...", EBT_BUILD_NUMBER);
                    can_send_display_version();
                }
                break;
            }
            case EBT_ID_DASH_TRIP: {
                ebt_dash_trip_t tr; ebt_dash_trip_unpack(msg.data,&tr);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.odo_m=tr.odo_m; s_rx.trip_dm=tr.trip_dm; s_rx.trip_min=tr.trip_min;
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_DASH_MOTOR: {
                ebt_dash_motor_t mo; ebt_dash_motor_unpack(msg.data,&mo);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.erpm=mo.erpm;
                s_rx.duty=mo.duty;
                taskEXIT_CRITICAL(&s_rx_mux);
                break; }
            case EBT_ID_BT_PAIR_REQ: {
                ebt_bt_pair_req_t req;
                ebt_bt_pair_req_unpack(msg.data, &req);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.bt_pair_pin = req.pin;
                s_rx.bt_pair_timeout_s = req.timeout_s;
                if (req.pin > 0) {
                    s_rx.bt_status = 1; // pairing тільки коли pin > 0 (pin=0 — скидання модалки)
                    s_rx.bt_pair_req_new = true;
                }
                taskEXIT_CRITICAL(&s_rx_mux);
                break;
            }
            case EBT_ID_BT_DEV_NAME: {
                ebt_bt_dev_name_t dn;
                ebt_bt_dev_name_unpack(msg.data, &dn);
                taskENTER_CRITICAL(&s_rx_mux);
                memcpy(s_rx.bt_dev_name, dn.name, sizeof(dn.name));
                s_rx.bt_dev_name[sizeof(dn.name)] = '\0';
                taskEXIT_CRITICAL(&s_rx_mux);
                break;
            }
            case EBT_ID_BT_STATUS: {
                ebt_bt_status_t st;
                ebt_bt_status_unpack(msg.data, &st);
                taskENTER_CRITICAL(&s_rx_mux);
                s_rx.bt_status = st.state;
                s_rx.bt_client_count = st.client_count;
                s_rx.bt_activity = st.activity;
                if (st.state == 2 || (st.state != 1 && st.client_count > 0)) {
                    s_rx.bt_pair_pin = 0;
                }
                s_rx.bt_status_new = true;
                s_rx.bt_status_seen = true;
                taskEXIT_CRITICAL(&s_rx_mux);
                break;
            }
            case EBT_ID_USER_CMD: {
                ebt_user_cmd_msg_t uc;
                ebt_user_cmd_unpack(msg.data, &uc);
                if (uc.cmd_id == EBT_CMD_POWEROFF) {
                    ui_start_poweroff();
                }
                break;
            }
            case EBT_ID_SETTINGS_WR: {
                ebt_settings_wr_t sw;
                ebt_settings_wr_unpack(msg.data, &sw);
                ui_handle_remote_setting(sw.key, sw.val);
                break;
            }
            default: break;
        }
}

// rx_task — блокуюче чекає кадр, потім СПОРОЖНЮЄ всю чергу за одне пробудження.
// Так на потоці VESC-кадрів rx_task будить планувальник рідше й менше тисне рендер.
static void rx_task(void *arg)
{
    twai_message_t msg;
    while (true) {
        if (twai_receive(&msg, pdMS_TO_TICKS(100)) != ESP_OK) {
            continue;   // нема кадру — стан лінка рахує can_link_lower_online()
        }
        process_frame(msg);
        while (twai_receive(&msg, 0) == ESP_OK) process_frame(msg);   // дрейн черги
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// can_health_task — стежить за станом TWAI і піднімає шину після bus-off.
// Драйвер сам із bus-off НЕ виходить, тому це робимо вручну:
//   BUS_OFF      -> twai_initiate_recovery() (контролер іде в RECOVERING)
//   BUS_RECOVERED-> twai_start()             (повертаємось у RUNNING)
// ─────────────────────────────────────────────────────────────────────────────
static void can_health_task(void *arg)
{
    while (true) {
        uint32_t alerts = 0;
        // Блокуюче очікування алертів; таймаут 1 с — щоб таск періодично «дихав».
        if (twai_read_alerts(&alerts, pdMS_TO_TICKS(1000)) != ESP_OK) {
            continue;
        }

        if (alerts & TWAI_ALERT_ERR_PASS) {
            ESP_LOGW(TAG, "CAN: error-passive (помилки ростуть)");
        }
        if (alerts & TWAI_ALERT_RX_QUEUE_FULL) {
            ESP_LOGW(TAG, "CAN: RX-черга переповнена");
        }
        if (alerts & TWAI_ALERT_BUS_OFF) {
            ESP_LOGW(TAG, "CAN: BUS-OFF -> ініціюю відновлення");
            twai_initiate_recovery();   // BUS_OFF -> RECOVERING
        }
        if (alerts & TWAI_ALERT_BUS_RECOVERED) {
            ESP_LOGW(TAG, "CAN: відновлено -> twai_start()");
            twai_start();               // STOPPED -> RUNNING
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// screen_hb_task — heartbeat екрана: 5 Гц шле SCREEN_HB (0x20E), щоб нижня
// плата знала, що екран живий. Дзеркало LOWER_HB у зворотний бік.
// ─────────────────────────────────────────────────────────────────────────────
static volatile bool s_screen_hb_paused = false;

void screen_hb_pause(bool pause)
{
    s_screen_hb_paused = pause;
}

static void screen_hb_task(void *arg)
{
    uint8_t counter = 0;
    uint32_t ticks = 0;
    const uint8_t rst = (uint8_t)esp_reset_reason();
    while (true) {
        if (s_screen_hb_paused) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        ebt_screen_hb_t hb = {};
        hb.counter      = counter++;
        hb.uptime_s     = (uint32_t)(esp_timer_get_time() / 1000000ULL);
        hb.state        = 0;
        hb.brightness   = backlight_get();
        hb.reset_reason = rst;
        uint8_t buf[8];
        ebt_screen_hb_pack(buf, &hb);
        can_send_std(EBT_ID_SCREEN_HB, buf);

        ticks++;
        if (ticks % 10 == 0 && can_link_lower_online() && !s_rx.lower_ver_valid) {
            can_send_display_version();
        }

        vTaskDelay(pdMS_TO_TICKS(200));   // 5 Гц
    }
}

void can_link_start(void)
{
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
        (gpio_num_t)DISP_CAN_TX, (gpio_num_t)DISP_CAN_RX, TWAI_MODE_NORMAL);
    g.rx_queue_len = 128;  // запас на повний блок OTA (74 кадри) без переповнення під час запису flash
    g.tx_queue_len = 16;
    twai_timing_config_t  t = TWAI_TIMING_CONFIG_500KBITS();
    twai_filter_config_t  f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    ESP_ERROR_CHECK(twai_driver_install(&g, &t, &f));
    ESP_ERROR_CHECK(twai_start());
    ESP_LOGI(TAG, "TWAI up @500k  TX=%d RX=%d", DISP_CAN_TX, DISP_CAN_RX);
    // Вмикаємо алерти про проблеми шини (можна і після старту драйвера).
    twai_reconfigure_alerts(
    TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED |
    TWAI_ALERT_ERR_PASS | TWAI_ALERT_RX_QUEUE_FULL, NULL);
    xTaskCreate(can_health_task, "can_health", 3072, NULL, 10, NULL);
    xTaskCreate(rx_task, "can_rx", 6144, NULL, 10, NULL);
    xTaskCreate(screen_hb_task, "scr_hb", 3072, NULL, 5, NULL);
}

void can_send_std(uint16_t id, const uint8_t d[8]) {
    twai_message_t m = {};
    m.identifier = id; m.extd = 0; m.data_length_code = 8;
    for (int i=0;i<8;i++) m.data[i]=d[i];
    twai_transmit(&m, pdMS_TO_TICKS(10));
}

void can_send_bt_pair_resp(uint8_t action) {
    ebt_bt_pair_resp_t resp;
    resp.action = action;
    uint8_t buf[8];
    ebt_bt_pair_resp_pack(buf, &resp);
    can_send_std(EBT_ID_BT_PAIR_RESP, buf);
}
