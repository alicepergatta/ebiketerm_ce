#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "config.h"
#include "can_link.h"
#include "controls.h"
#include "screensaver.h"
#include "display_lcd.h"
#include "ui.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "can_ota.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ebt_edition.h"
#include "build_info.h"
#include "ws2812.h"
#include "veml7700.h"
#include <stdlib.h>

#include "esp_system.h"

#include "dev_mock.h"
#include "screenshot.h"

static const char *TAG = "MAIN";
static uint16_t s_disp_hw_ver = 0; // 0 = не зчитано; 11 = HW 1.1 (стенд), 18 = HW 1.8 (нова плата, дефолт)

uint16_t disp_hw_get_ver(void) {
    if (s_disp_hw_ver == 0) {
        s_disp_hw_ver = 18; // дефолт для нових плат на велосипеді (v1.8)
        nvs_handle_t h;
        if (nvs_open("ebt_hw", NVS_READONLY, &h) == ESP_OK) {
            uint16_t v = 18;
            if (nvs_get_u16(h, "ver", &v) == ESP_OK && v >= 10 && v <= 99) {
                s_disp_hw_ver = v;
            }
            nvs_close(h);
        }
    }
    return s_disp_hw_ver;
}

void disp_hw_set_ver(uint16_t ver) {
    s_disp_hw_ver = ver;
    nvs_handle_t h;
    if (nvs_open("ebt_hw", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, "ver", ver);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGW(TAG, "Display HW version saved to NVS: %u.%u (reboot to apply pin changes)", ver / 10, ver % 10);
}

int disp_i2c_sda_pin(void) {
    return (disp_hw_get_ver() == 11) ? DISP_I2C_SDA_HW11 : DISP_I2C_SDA;
}

int disp_i2c_scl_pin(void) {
    return (disp_hw_get_ver() == 11) ? DISP_I2C_SCL_HW11 : DISP_I2C_SCL;
}

int disp_pwr_hold_pin(void) {
    return (disp_hw_get_ver() == 11) ? DISP_PWR_HOLD_HW11 : DISP_PWR_HOLD;
}

static bool s_ign_latch_state = false;
static int  s_ign_latch_cfg_pin = -1;

void disp_ign_latch_set(bool enable) {
    int pin = disp_pwr_hold_pin();
    if (pin >= 0) {
        // Спершу виставляємо рівень у вихідний регістр, і лише раз конфігуруємо GPIO (без провалу LOW)
        gpio_set_level((gpio_num_t)pin, enable ? 1 : 0);
        if (s_ign_latch_cfg_pin != pin) {
            gpio_config_t io = {};
            io.pin_bit_mask = (1ULL << pin);
            io.mode = GPIO_MODE_OUTPUT;
            io.pull_up_en = GPIO_PULLUP_DISABLE;
            io.pull_down_en = GPIO_PULLDOWN_DISABLE;
            gpio_config(&io);
            gpio_set_level((gpio_num_t)pin, enable ? 1 : 0);
            s_ign_latch_cfg_pin = pin;
        }
        s_ign_latch_state = enable;
        ESP_LOGI(TAG, "IGN_LATCH (GPIO %d) -> %s", pin,
                 enable ? "HOLD (1 / opto active -> IGN_EN_DISP to GND)" : "RELEASE (0 / opto off)");
    }
}

bool disp_ign_latch_get(void) {
    return s_ign_latch_state;
}

static void display_serial_rx_task(void *arg)
{
    char line[128];
    while (1) {
        if (fgets(line, sizeof(line), stdin) != NULL) {
            char *p = line;
            while (*p && (unsigned char)*p <= 0x20) p++;
            if (!*p) continue;
            char *end = p + strlen(p) - 1;
            while (end >= p && (unsigned char)*end <= 0x20) *end-- = '\0';

            if (dev_mock_handle_cmd(p)) {
                // Оброблено у dev_mock (або help)
            } else if (strncmp(p, "snap", 4) == 0 || strncmp(p, "screenshot", 10) == 0) {
                screenshot_capture();
            } else if (strncmp(p, "probe", 5) == 0 || strncmp(p, "version", 7) == 0 || strncmp(p, "ver", 3) == 0 || strncmp(p, "status", 6) == 0) {
                uint16_t hv = disp_hw_get_ver();
                printf("\nEBIKETERM_VERSION target=display build_tag=%s build_str=\"%s\" hw=v%u.%u\n", EBT_BUILD_TAG, EBT_BUILD_STR, hv / 10, hv % 10);
                fflush(stdout);
            } else if (strncmp(p, "hw", 2) == 0 && (p[2] == '\0' || p[2] == ' ')) {
                p += 2;
                while (*p && (unsigned char)*p <= 0x20) p++;
                if (*p != '\0') {
                    float f = strtof(p, NULL);
                    int v = (int)(f * 10.0f + 0.5f);
                    if (v >= 10 && v <= 99) {
                        disp_hw_set_ver((uint16_t)v);
                        printf("Saved Display HW version v%d.%d to NVS -> SDA=%d, SCL=%d, PWR_HOLD=%d (reboot to apply)\n",
                               v / 10, v % 10, disp_i2c_sda_pin(), disp_i2c_scl_pin(), disp_pwr_hold_pin());
                    } else {
                        printf("Невірна версія '%s'. Приклад: hw 1.1 або hw 1.8\n", p);
                    }
                } else {
                    uint16_t v = disp_hw_get_ver();
                    printf("Display HW version: v%u.%u (SDA=GPIO%d, SCL=GPIO%d, PWR_HOLD=GPIO%d)\n",
                           v / 10, v % 10, disp_i2c_sda_pin(), disp_i2c_scl_pin(), disp_pwr_hold_pin());
                }
                fflush(stdout);
            } else if (strncmp(p, "scan", 4) == 0 || strncmp(p, "i2c", 3) == 0) {
                veml7700_scan_i2c();
            } else if (strncmp(p, "pull", 4) == 0) {
                p += 4;
                while (*p && (unsigned char)*p <= 0x20) p++;
                int pin = (*p != '\0') ? atoi(p) : -1;
                if (pin == disp_pwr_hold_pin()) {
                    printf("ВІДМОВА: GPIO %d — пін самопідхвату живлення (IGN_LATCH)!\n", pin);
                    fflush(stdout);
                    continue;
                }
                if (pin != 1 && pin != 4 && pin != 5 && pin != 16 && pin != 17) {
                    printf("Дозволені піни для тесту pull: 1, 4, 5, 16, 17 (вказано: '%s')\n", p);
                    fflush(stdout);
                    continue;
                }
                printf("Примусово тягнемо GPIO %d в 0V (LOW) на 5 секунд для перевірки мультиметром...\n", pin);
                fflush(stdout);
                gpio_set_direction((gpio_num_t)pin, GPIO_MODE_OUTPUT);
                gpio_set_level((gpio_num_t)pin, 0);
                vTaskDelay(pdMS_TO_TICKS(5000));
                gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
                gpio_set_pull_mode((gpio_num_t)pin, GPIO_PULLUP_ONLY);
                printf("GPIO %d повернено у стан INPUT з PULLUP.\n", pin);
                fflush(stdout);
            } else if (strncmp(p, "veml", 4) == 0 || strncmp(p, "lux", 3) == 0) {
                float lux = 0;
                uint16_t als = 0, white = 0;
                if (veml7700_get_lux(&lux)) {
                    veml7700_get_raw(&als, &white);
                    printf("VEML7700: Lux=%.1f, ALS=%u, White=%u\n", lux, als, white);
                } else {
                    printf("VEML7700: NA (status=%d)\n", (int)veml7700_is_available());
                }
                fflush(stdout);
            } else if (strncmp(p, "bme", 3) == 0 || strncmp(p, "env", 3) == 0) {
                p += 3;
                while (*p && (unsigned char)*p <= 0x20) p++;
                if (*p) {
                    int es = -1;
                    if (strncmp(p, "auto", 4) == 0 || strcmp(p, "0") == 0) es = 0;
                    else if (strncmp(p, "disp", 4) == 0 || strcmp(p, "1") == 0) es = 1;
                    else if (strncmp(p, "lower", 5) == 0 || strncmp(p, "lwr", 3) == 0 || strcmp(p, "2") == 0) es = 2;
                    else if (strncmp(p, "mean", 4) == 0 || strncmp(p, "avg", 3) == 0 || strcmp(p, "3") == 0) es = 3;
                    if (es >= 0) {
                        ui_set_env_src(es);
                        printf("ENV_SRC: встановлено в %d\n", es);
                    }
                }
                static const char *env_nm[] = { "Auto", "Display", "Lower", "Mean" };
                int cur = ui_get_env_src();
                if (cur < 0 || cur > 3) cur = 0;
                float t = 0.0f, pr = 0.0f, h = 0.0f, lux = 0.0f;
                printf("ENV_SRC: %s (%d)\n", env_nm[cur], cur);
                if (disp_bme280_get_data(&t, &pr, &h)) {
                    printf("Display %s: %.1f C, %.1f hPa, %.1f %%RH\n", disp_bme280_chip_name(), t, pr, h);
                } else {
                    printf("Display BME280: NA\n");
                }
                if (veml7700_get_lux(&lux)) {
                    printf("Display VEML7700: %.1f lx\n", lux);
                } else {
                    printf("Display VEML7700: NA\n");
                }
                fflush(stdout);
            } else if (strcmp(p, "adc") == 0) {
                int tr = throttle_read_raw();
                int br = brake_read_raw();
                uint16_t tpm = throttle_permille();
                uint16_t bpm = brake_permille();
                CtrlCalib cc = controls_get_calib();
                auto adc_st = [](int r) {
                    if (r < 150)  return "DISCONNECTED/LOW";
                    if (r > 3950) return "FAULT/HIGH";
                    return "OK";
                };
                printf("DISPLAY ADC (with internal pull-down):\n");
                printf("  GPIO3 Throttle: raw=%4d (%s) | out=%4u/1000 (%u%%) | cal=[%d..%d, db=%d]\n",
                       tr, adc_st(tr), (unsigned)tpm, (unsigned)(tpm / 10),
                       cc.thr_min, cc.thr_max, cc.thr_deadband);
                printf("  GPIO2 Brake:    raw=%4d (%s) | out=%4u/1000 (%u%%) | cal=[%d..%d, db=%d]\n",
                       br, adc_st(br), (unsigned)bpm, (unsigned)(bpm / 10),
                       cc.brk_min, cc.brk_max, cc.brk_deadband);
                fflush(stdout);
            } else if (strncmp(p, "calib", 5) == 0) {
                p += 5;
                while (*p && (unsigned char)*p <= 0x20) p++;
                CtrlCalib cc = controls_get_calib();
                bool changed = false;
                if (strncmp(p, "thr", 3) == 0 || strncmp(p, "brk", 3) == 0) {
                    bool is_thr = (strncmp(p, "thr", 3) == 0);
                    p += 3;
                    while (*p && (unsigned char)*p <= 0x20) p++;
                    if (strncmp(p, "min", 3) == 0) {
                        int v = is_thr ? throttle_read_raw() : brake_read_raw();
                        if (is_thr) cc.thr_min = v; else cc.brk_min = v;
                        changed = true;
                        printf("CALIB %s min captured = %d\n", is_thr ? "THR" : "BRK", v);
                    } else if (strncmp(p, "max", 3) == 0) {
                        int v = is_thr ? throttle_read_raw() : brake_read_raw();
                        if (is_thr) cc.thr_max = v; else cc.brk_max = v;
                        changed = true;
                        printf("CALIB %s max captured = %d\n", is_thr ? "THR" : "BRK", v);
                    } else if (strncmp(p, "db", 2) == 0) {
                        int v = atoi(p + 2);
                        if (v >= 0 && v <= 1000) {
                            if (is_thr) cc.thr_deadband = v; else cc.brk_deadband = v;
                            changed = true;
                            printf("CALIB %s deadband = %d\n", is_thr ? "THR" : "BRK", v);
                        }
                    } else {
                        int mn = 0, mx = 0, db = is_thr ? cc.thr_deadband : cc.brk_deadband;
                        int n = sscanf(p, "%d %d %d", &mn, &mx, &db);
                        if (n >= 2 && mn >= 0 && mx <= 4095 && mx > mn && db >= 0 && db <= 1000) {
                            if (is_thr) { cc.thr_min = mn; cc.thr_max = mx; cc.thr_deadband = db; }
                            else        { cc.brk_min = mn; cc.brk_max = mx; cc.brk_deadband = db; }
                            changed = true;
                            printf("CALIB %s set = [%d..%d, db=%d]\n", is_thr ? "THR" : "BRK", mn, mx, db);
                        } else {
                            printf("Usage: calib <thr|brk> <min> <max> [db] | calib <thr|brk> <min|max|db <val>>\n");
                        }
                    }
                    if (changed) {
                        ui_set_disp_calib(cc);
                        printf("Saved to NVS!\n");
                    }
                }
                int tr = throttle_read_raw(), br = brake_read_raw();
                printf("CALIB: THR=[%d..%d, db=%d] (raw=%d, %u%%) | BRK=[%d..%d, db=%d] (raw=%d, %u%%)\n",
                       cc.thr_min, cc.thr_max, cc.thr_deadband, tr, (unsigned)(throttle_permille() / 10),
                       cc.brk_min, cc.brk_max, cc.brk_deadband, br, (unsigned)(brake_permille() / 10));
                fflush(stdout);
            } else if (strncmp(p, "bright", 6) == 0) {
                p += 6;
                while (*p && (unsigned char)*p <= 0x20) p++;
                if (*p == '\0') {
                    float lux = 0;
                    veml7700_get_lux(&lux);
                    int b = ui_get_brightness();
                    printf("BRIGHTNESS: setting=%d (%s), current=%u%%, duty=%u/255, auto=%s, sensor=%.1f lx\n",
                           b, (b == 0) ? "Auto" : "manual",
                           backlight_get(),
                           (unsigned int)backlight_get_duty(),
                           backlight_get_auto() ? "ON" : "OFF",
                           lux);
                } else if (strncmp(p, "auto", 4) == 0) {
                    ui_set_brightness(0);
                    printf("BRIGHTNESS: встановлено в Auto\n");
                } else {
                    int val = atoi(p);
                    int choice = (val > 10) ? ((val + 5) / 10) : val;
                    if (choice < 0) choice = 0;
                    if (choice > 10) choice = 10;
                    ui_set_brightness(choice);
                    printf("BRIGHTNESS: вибір %d (%s, %d%%)\n",
                           choice, (choice == 0) ? "Auto" : "manual", choice * 10);
                }
                fflush(stdout);
            } else if (strncmp(p, "speedo", 6) == 0) {
                p += 6;
                while (*p && (unsigned char)*p <= 0x20) p++;
                if (!*p) {
                    int s = ui_get_speed_src();
                    const char *desc = (s == 1) ? "Sensor (GPIO14)" : (s == 2 ? "Hybrid (VESC+Sensor)" : "VESC (ERPM)");
                    printf("SPEEDOMETER: setting=%d (%s)\n", s, desc);
                } else if (strncmp(p, "sensor", 6) == 0 || strcmp(p, "2") == 0) {
                    ui_set_speed_src(1);
                    printf("SPEEDOMETER: встановлено в Sensor (GPIO14)\n");
                } else if (strncmp(p, "hybrid", 6) == 0 || strcmp(p, "3") == 0) {
                    ui_set_speed_src(2);
                    printf("SPEEDOMETER: встановлено в Hybrid (VESC+Sensor)\n");
                } else if (strncmp(p, "vesc", 4) == 0 || strcmp(p, "1") == 0 || strcmp(p, "0") == 0) {
                    ui_set_speed_src(0);
                    printf("SPEEDOMETER: встановлено в VESC (ERPM)\n");
                }
                fflush(stdout);
            } else if (strncmp(p, "latch", 5) == 0 || strncmp(p, "ign", 3) == 0) {
                p += (strncmp(p, "latch", 5) == 0) ? 5 : 3;
                while (*p && (unsigned char)*p <= 0x20) p++;
                if (strcmp(p, "on") == 0 || strcmp(p, "1") == 0 || strcmp(p, "hold") == 0) {
                    disp_ign_latch_set(true);
                    printf("[IGN] IGN_LATCH (GPIO %d) -> HIGH (Оптопара замикає IGN_EN_DISP на GND, живлення утримується)\n", disp_pwr_hold_pin());
                } else if (strcmp(p, "off") == 0 || strcmp(p, "0") == 0 || strcmp(p, "release") == 0) {
                    disp_ign_latch_set(false);
                    printf("[IGN] IGN_LATCH (GPIO %d) -> LOW (Оптопара розімкнена)\n", disp_pwr_hold_pin());
                } else {
                    printf("[IGN] IGN_LATCH: pin=GPIO %d, state=%s (%s)\n",
                           disp_pwr_hold_pin(),
                           disp_ign_latch_get() ? "HOLD (HIGH)" : "RELEASE (LOW)",
                           disp_ign_latch_get() ? "Оптопара активна, лінію замкнено на GND" : "Оптопара вимкнена");
                }
                fflush(stdout);
            } else if (strncmp(p, "flash_lower", 11) == 0 || strncmp(p, "lower_flash", 11) == 0) {
                disp_ign_latch_set(true);
                controls_tx_pause(true);
                screen_hb_pause(true);
                ui_show_lower_flash_screen();
                printf("\n=======================================================\n");
                printf("  РЕЖИМ ПРОШИВКИ LOWER (IGN_LATCH HELD HIGH)\n");
                printf("  GPIO %d = HIGH (оптопара замикає IGN_EN_DISP на GND)\n", disp_pwr_hold_pin());
                printf("  5В шина утримується примусово!\n");
                printf("  Можна безпечно прошивати Lower через USB (esptool) або OTA.\n");
                printf("  Для повернення до дашборду введіть 'resume' або 'exit'.\n");
                printf("=======================================================\n");
                fflush(stdout);
            } else if (strcmp(p, "resume") == 0 || strcmp(p, "exit") == 0) {
                controls_tx_pause(false);
                screen_hb_pause(false);
                ui_hide_ota_screen();
                printf("[IGN] Вихід з режиму прошивки Lower. Дашборд відновлено, IGN_LATCH залишається активним.\n");
                fflush(stdout);
            } else if (strcmp(p, "ota_test") == 0) {
                lv_mem_monitor_t mon = {};
                if (lvgl_port_lock(200)) { lv_mem_monitor(&mon); lvgl_port_unlock(); }
                printf("[OTA_TEST] Start | Heap=%lu B | LVGL free=%lu/%lu B (%u%% used, frag=%u%%)\n",
                       (unsigned long)esp_get_free_heap_size(),
                       (unsigned long)mon.free_size, (unsigned long)mon.total_size,
                       (unsigned)mon.used_pct, (unsigned)mon.frag_pct);
                fflush(stdout);
                twai_message_t m = {};
                m.identifier = EBT_ID_OTA_CMD;
                m.data_length_code = 8;
                ebt_ota_cmd_msg_t c = {};
                // 1. Lower OTA ENTER_MODE (FLASH LOWER)
                c.cmd = EBT_OTA_CMD_ENTER_MODE; c.arg_u32 = 1337280;
                ebt_ota_cmd_pack(m.data, &c);
                can_ota_rx_frame(m);
                vTaskDelay(pdMS_TO_TICKS(250));
                // 2. Display OTA ENTER_MODE (OTA MODE READY)
                c.cmd = EBT_OTA_CMD_ENTER_MODE; c.arg_u32 = 0;
                ebt_ota_cmd_pack(m.data, &c);
                can_ota_rx_frame(m);
                vTaskDelay(pdMS_TO_TICKS(250));
                // 3. Display OTA START (esp_ota_begin sequential)
                c.cmd = EBT_OTA_CMD_START; c.arg_u32 = 811840;
                ebt_ota_cmd_pack(m.data, &c);
                can_ota_rx_frame(m);
                vTaskDelay(pdMS_TO_TICKS(250));
                // 4. Clean EXIT_MODE (esp_ota_abort + restore dashboard)
                c.cmd = EBT_OTA_CMD_EXIT_MODE; c.arg_u32 = 0;
                ebt_ota_cmd_pack(m.data, &c);
                can_ota_rx_frame(m);
                vTaskDelay(pdMS_TO_TICKS(200));
                // 5. Lower updated screen (scr_lower_reboot) + restore
                c.cmd = EBT_OTA_CMD_LOWER_UPDATED; c.arg_u32 = 0;
                ebt_ota_cmd_pack(m.data, &c);
                can_ota_rx_frame(m);
                vTaskDelay(pdMS_TO_TICKS(200));
                c.cmd = EBT_OTA_CMD_EXIT_MODE; c.arg_u32 = 0;
                ebt_ota_cmd_pack(m.data, &c);
                can_ota_rx_frame(m);
                vTaskDelay(pdMS_TO_TICKS(200));
                if (lvgl_port_lock(200)) { lv_mem_monitor(&mon); lvgl_port_unlock(); }
                printf("[OTA_TEST] PASS! Heap=%lu B | LVGL free=%lu/%lu B (%u%% used)\n",
                       (unsigned long)esp_get_free_heap_size(),
                       (unsigned long)mon.free_size, (unsigned long)mon.total_size, (unsigned)mon.used_pct);
                fflush(stdout);
            } else if (strncmp(p, "reboot", 6) == 0 || strncmp(p, "restart", 7) == 0) {
                printf("Перезавантаження дисплея...\n");
                fflush(stdout);
                vTaskDelay(pdMS_TO_TICKS(100));
                esp_restart();
            } else {
                printf("Невідома команда '%s'. Введіть 'help' для списку команд.\n", p);
                fflush(stdout);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

extern "C" void app_main(void)
{
    // --- NVS (ініціалізуємо першим, щоб зчитати hw_ver для піна самопідхвату) ---
    esp_err_t nv = nvs_flash_init();
    if (nv == ESP_ERR_NVS_NO_FREE_PAGES || nv == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    // САМОПІДХВАТ ЖИВЛЕННЯ (IGN_LATCH: GPIO1 керує оптопарою -> IGN_EN_DISP на GND)
    disp_ign_latch_set(true);

    ebt_edition_init();
    can_ota_init();
    can_ota_boot_check();
    uint16_t hv = disp_hw_get_ver();
    printf("\nEBIKETERM_VERSION target=display edition=%s build_tag=%s build_str=\"%s\" hw=v%u.%u\n",
           ebt_edition_tag(), EBT_BUILD_TAG, EBT_BUILD_STR, hv / 10, hv % 10);
    fflush(stdout);
    xTaskCreate(display_serial_rx_task, "disp_rx", 6144, NULL, 1, NULL);
    ESP_LOGI(TAG, "display boot %s [%s] (HW v%u.%u: SDA=%d SCL=%d IGN_LATCH=%d)",
             EBT_BUILD_STR, ebt_edition_tag(), hv / 10, hv % 10, disp_i2c_sda_pin(), disp_i2c_scl_pin(), disp_pwr_hold_pin());

    // --- Дисплей + LVGL + UI (ініціалізуємо ДО CAN/controls, щоб не було assert(lvgl_mux) і некаліброваного газу!) ---
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    lcd_init(&panel, &io);
    backlight_init();              // підсвітка через LEDC
    screensaver_set_timeout(60);   // 60 с автогасіння підсвітки

    // --- WS2812 RGB LED ---
    ws2812_init();
    ws2812_set_color(255, 255, 255);

    // --- АЦП та кнопки (тільки ініціалізація периферії, без запуску задач) ---
    controls_adc_init();
    buttons_init();

    // --- LVGL ---
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority     = 8;
    port_cfg.task_stack        = 6144; // запас під NVS/модалки/OTA UI
    port_cfg.task_max_sleep_ms = 10;   // цикл LVGL ~100 Гц
    port_cfg.timer_period_ms   = 5;
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    lvgl_port_display_cfg_t dcfg = {};
    dcfg.io_handle         = io;
    dcfg.panel_handle      = panel;
    dcfg.buffer_size       = DISP_LCD_HRES * 80;
    dcfg.double_buffer     = true;
    dcfg.hres              = DISP_LCD_HRES;
    dcfg.vres              = DISP_LCD_VRES;
    dcfg.monochrome        = false;
    dcfg.rotation.swap_xy  = false;
    dcfg.rotation.mirror_x = false;
    dcfg.rotation.mirror_y = false;
    dcfg.flags.buff_dma    = true;
    lv_disp_t *disp = lvgl_port_add_disp(&dcfg);

    lvgl_port_lock(0);
    ui_init(disp);                 // завантажує NVS налаштування/калібрування + будує дашборд
    lvgl_port_unlock();

    // --- Тепер, коли LVGL, UI і калібрування готові, стартуємо CAN, I2C, кнопки та TX ---
    can_link_start();
    veml7700_start();
    buttons_start();               // детектор кнопок -> BTN_EVENT
    controls_tx_start();           // передача керування по CAN
}
