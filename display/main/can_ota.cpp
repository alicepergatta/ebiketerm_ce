#include "can_ota.h"
#include "can_link.h"
#include "controls.h"
#include "config.h"
#include "ui.h"
#include "screensaver.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include <string.h>

static const char *TAG = "CAN_OTA";

static volatile bool        s_active                = false;
static volatile bool        s_ota_mode_waiting      = false;
static volatile bool        s_ota_saw_offline       = false;
static volatile bool        s_lower_reboot_watching = false;
static volatile int64_t     s_ota_enter_us          = 0;
static volatile int64_t     s_lower_reboot_start_us = 0;
static volatile int         s_pending_ui_req        = 0; // 0=none, 1=ota_ready, 2=lower_flash, 3=lower_updated, 4=hide
static volatile bool        s_ota_ui_dirty          = false;
static volatile int         s_ota_ui_pct            = 0;
static char                 s_ota_ui_msg[32]        = "";
static esp_ota_handle_t     s_ota_handle            = 0;
static const esp_partition_t *s_update_part         = NULL;
static uint32_t             s_total_size            = 0;
static uint32_t             s_bytes_written         = 0;
static uint8_t              s_block_buf[EBT_OTA_BLOCK_SIZE];
static size_t               s_block_len             = 0;

static void ota_post_progress(int pct, const char *msg) {
    s_ota_ui_pct = pct;
    if (msg) {
        strncpy(s_ota_ui_msg, msg, sizeof(s_ota_ui_msg) - 1);
        s_ota_ui_msg[sizeof(s_ota_ui_msg) - 1] = '\0';
    }
    s_ota_ui_dirty = true;
}

bool can_ota_ui_tick(void) {
    bool ota_busy = (s_active || s_ota_mode_waiting || s_lower_reboot_watching);
    if (ota_busy || s_pending_ui_req != 0 || s_ota_ui_dirty) {
        screensaver_wake(); // не даємо скрінсейверу гасити екран під час OTA!
    }

    int req = s_pending_ui_req;
    if (req != 0) {
        s_pending_ui_req = 0;
        if (req == 1)      ui_show_ota_screen(0, "OTA MODE READY");
        else if (req == 2) ui_show_lower_flash_screen();
        else if (req == 3) ui_show_lower_reboot_screen();
        else if (req == 4) ui_hide_ota_screen();
    }

    if (s_ota_ui_dirty) {
        s_ota_ui_dirty = false;
        ui_show_ota_screen(s_ota_ui_pct, s_ota_ui_msg);
    }

    int64_t now = esp_timer_get_time();

    if (s_ota_mode_waiting && !s_active && !s_lower_reboot_watching) {
        bool online = can_link_lower_online();
        if (!online) {
            s_ota_saw_offline = true;
        }
        int64_t elapsed = now - s_ota_enter_us;
        // Виходимо на дашборд:
        // 1) коли Lower сходив в офлайн (ребутнувся) і повернувся онлайн;
        // 2) АБО безумовно по таймауту 20 с (навіть якщо Lower досі офлайн — щоб ніколи не зависнути на FLASH LOWER).
        if ((online && s_ota_saw_offline) || elapsed > 20000000LL) {
            ESP_LOGW(TAG, "OTA READY/FLASH auto-exit (online=%d saw_offline=%d elapsed=%lldms) -> restoring Dashboard",
                     (int)online, (int)s_ota_saw_offline, (long long)(elapsed / 1000));
            s_ota_mode_waiting = false;
            controls_tx_pause(false);
            screen_hb_pause(false);
            ui_hide_ota_screen();
        }
    }

    if (s_lower_reboot_watching) {
        bool online = can_link_lower_online();
        if (!online) {
            s_ota_saw_offline = true;
        }
        int64_t elapsed = now - s_lower_reboot_start_us;
        if ((elapsed > 2500000LL && online) || elapsed > 20000000LL) {
            ESP_LOGI(TAG, "Lower reboot complete (online=%d elapsed=%lldms) -> restoring Dashboard",
                     (int)online, (long long)(elapsed / 1000));
            s_lower_reboot_watching = false;
            s_ota_mode_waiting = false;
            controls_tx_pause(false);
            screen_hb_pause(false);
            ui_hide_ota_screen();
        }
    }

    return (s_active || s_ota_mode_waiting || s_lower_reboot_watching);
}

static int s_last_ui_pct = -1;

void can_ota_init(void) {
    s_active = false;
    s_ota_handle = 0;
    s_update_part = NULL;
    s_bytes_written = 0;
    s_block_len = 0;
    s_last_ui_pct = -1;
    memset(s_block_buf, 0, sizeof(s_block_buf));
    controls_tx_pause(false);
    screen_hb_pause(false);
}

void can_ota_boot_check(void) {
    esp_ota_img_states_t ota_state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running) return;

    ESP_LOGI(TAG, "Running partition: %s @ 0x%08lx", running->label, running->address);
    if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGI(TAG, "Перший успішний запуск оновлення! Підтверджуємо валідність прошивки.");
            esp_ota_mark_app_valid_cancel_rollback();
        }
    }
}

bool can_ota_is_active(void) {
    return (s_active || s_ota_mode_waiting || s_lower_reboot_watching);
}

static void send_ack(uint8_t status, uint16_t block_idx, uint8_t pct, uint32_t info) {
    ebt_ota_ack_msg_t ack;
    ack.status       = status;
    ack.block_idx    = block_idx;
    ack.progress_pct = pct;
    ack.info         = info;

    uint8_t buf[8];
    ebt_ota_ack_pack(buf, &ack);
    can_send_std(EBT_ID_OTA_ACK, buf);
}

void can_ota_rx_frame(const twai_message_t &msg) {
    if (msg.identifier == EBT_ID_OTA_DATA) {
        if (!s_active) return;
        if (msg.data_length_code < 2) return;

        uint8_t chunk_idx = msg.data[0];
        int chunk_len = msg.data_length_code - 1;
        size_t off = chunk_idx * EBT_OTA_CHUNK_DATA_SIZE;

        if (off + chunk_len <= sizeof(s_block_buf)) {
            memcpy(s_block_buf + off, msg.data + 1, chunk_len);
            if (off + chunk_len > s_block_len) {
                s_block_len = off + chunk_len;
            }
        }
        return;
    }

    if (msg.identifier != EBT_ID_OTA_CMD) return;

    ebt_ota_cmd_msg_t cmd;
    ebt_ota_cmd_unpack(msg.data, &cmd);

    switch (cmd.cmd) {
        case EBT_OTA_CMD_ENTER_MODE: {
            ESP_LOGI(TAG, ">>> Отримано EBT_OTA_CMD_ENTER_MODE (arg=%lu) <<<", (unsigned long)cmd.arg_u32);
            controls_tx_pause(true);
            screen_hb_pause(true);
            disp_ign_latch_set(true); // Забезпечуємо утримання лінії живлення (IGN_LATCH)
            s_last_ui_pct = -1;
            s_ota_mode_waiting = true;
            s_ota_saw_offline = false;
            s_ota_enter_us = esp_timer_get_time();
            // arg_u32 > 0 => Lower OTA ("FLASH LOWER"), arg_u32 == 0 => Display OTA ("OTA MODE READY")
            s_pending_ui_req = (cmd.arg_u32 > 0) ? 2 : 1;
            send_ack(EBT_OTA_ACK_MODE_ENTERED, 0, 0, 0);
            break;
        }

        case EBT_OTA_CMD_EXIT_MODE: {
            ESP_LOGI(TAG, ">>> Отримано EBT_OTA_CMD_EXIT_MODE: вихід з режиму OTA <<<");
            if (s_active && s_ota_handle) {
                esp_ota_abort(s_ota_handle);
                s_ota_handle = 0;
            }
            s_active = false;
            s_ota_mode_waiting = false;
            s_lower_reboot_watching = false;
            controls_tx_pause(false);
            screen_hb_pause(false);
            s_pending_ui_req = 4;
            send_ack(EBT_OTA_ACK_READY, 0, 0, 0);
            break;
        }

        case EBT_OTA_CMD_START: {
            s_ota_mode_waiting = false;
            s_total_size = cmd.arg_u32;
            s_bytes_written = 0;
            s_block_len = 0;
            s_last_ui_pct = -1;
            memset(s_block_buf, 0, sizeof(s_block_buf));

            s_update_part = esp_ota_get_next_update_partition(NULL);
            if (!s_update_part) {
                ESP_LOGE(TAG, "Не знайдено розділ для OTA!");
                send_ack(EBT_OTA_ACK_ERROR, 0, 0, 1);
                return;
            }

            ESP_LOGI(TAG, "OTA START: розмір %lu Б, цільовий розділ %s. Підготовка flash (sequential)...",
                     (unsigned long)s_total_size, s_update_part->label);
            ota_post_progress(0, "Preparing flash...");
            // Даємо lvgl_task (prio 8) час розбудити підсвітку й відмалювати екран OTA до початку запису
            vTaskDelay(pdMS_TO_TICKS(50));

            // OTA_WITH_SEQUENTIAL_WRITES стирає флеш поступово по секторах під час esp_ota_write
            // замість блокуючого стирання 800+ КБ за раз (яке перевищувало 10s TWDT і викликало PANIC!)
            esp_err_t err = esp_ota_begin(s_update_part, OTA_WITH_SEQUENTIAL_WRITES, &s_ota_handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
                send_ack(EBT_OTA_ACK_ERROR, 0, 0, (uint32_t)err);
                s_active = false;
                s_ota_mode_waiting = false;
                controls_tx_pause(false);
                screen_hb_pause(false);
                s_pending_ui_req = 4;
                return;
            }

            s_active = true;
            ESP_LOGI(TAG, "Flash готовий до запису, шлемо ACK_READY");
            send_ack(EBT_OTA_ACK_READY, 0, 0, 0);
            break;
        }

        case EBT_OTA_CMD_BLOCK_COMMIT: {
            if (!s_active) {
                send_ack(EBT_OTA_ACK_ERROR, 0, 0, 2);
                return;
            }

            uint16_t block_idx = cmd.arg_u16_a;
            uint16_t block_len = cmd.arg_u16_b;
            uint16_t expected_crc = (uint16_t)cmd.arg_u32;

            if (block_len > sizeof(s_block_buf)) block_len = sizeof(s_block_buf);

            uint16_t calc_crc = ebt_crc16(s_block_buf, block_len);
            if (calc_crc != expected_crc) {
                ESP_LOGW(TAG, "Блок %u CRC mismatch! Очік=0x%04X обч=0x%04X", block_idx, expected_crc, calc_crc);
                uint8_t pct = s_total_size ? (uint8_t)((s_bytes_written * 100ULL) / s_total_size) : 0;
                send_ack(EBT_OTA_ACK_BLOCK_NACK, block_idx, pct, 0);
                s_block_len = 0;
                return;
            }

            esp_err_t err = esp_ota_write(s_ota_handle, s_block_buf, block_len);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_write failed @ block %u: %s", block_idx, esp_err_to_name(err));
                send_ack(EBT_OTA_ACK_ERROR, block_idx, 0, (uint32_t)err);
                s_active = false;
                controls_tx_pause(false);
                screen_hb_pause(false);
                ota_post_progress(0, "Error: Flash write");
                return;
            }

            s_bytes_written += block_len;
            uint8_t pct = s_total_size ? (uint8_t)((s_bytes_written * 100ULL) / s_total_size) : 0;
            if (pct > 100) pct = 100;

            if (block_idx % 10 == 0 || pct == 100) {
                ESP_LOGI(TAG, "[DISPLAY OTA] Блок %u | Записано: %lu/%lu Б (%u%%)",
                         block_idx, (unsigned long)s_bytes_written, (unsigned long)s_total_size, pct);
            }

            // Оновлюємо UI лише при зміні відсотка (через прапорець у lvgl_task — без міжпоточних локів!)
            if (pct != s_last_ui_pct || pct == 100) {
                s_last_ui_pct = pct;
                ota_post_progress(pct, "Writing flash...");
                // 40 мс > 33 мс (період ui_tick_cb) -> LVGL на одноядерному C6 гарантовано перемалює кожен %!
                vTaskDelay(pdMS_TO_TICKS(40));
            }
            send_ack(EBT_OTA_ACK_BLOCK_OK, block_idx, pct, s_bytes_written);

            s_block_len = 0;
            memset(s_block_buf, 0, sizeof(s_block_buf));
            break;
        }

        case EBT_OTA_CMD_END: {
            if (!s_active) return;

            ESP_LOGI(TAG, "OTA END: перевірка цілісності...");
            ota_post_progress(100, "Verifying...");
            vTaskDelay(pdMS_TO_TICKS(45));

            esp_err_t err = esp_ota_end(s_ota_handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_end failed (валідація образу не пройшла): %s", esp_err_to_name(err));
                ota_post_progress(0, "Error: Bad image");
                send_ack(EBT_OTA_ACK_ERROR, 0, 0, (uint32_t)err);
                s_active = false;
                controls_tx_pause(false);
                screen_hb_pause(false);
                return;
            }

            err = esp_ota_set_boot_partition(s_update_part);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
                ota_post_progress(0, "Error: Boot partition");
                send_ack(EBT_OTA_ACK_ERROR, 0, 0, (uint32_t)err);
                s_active = false;
                controls_tx_pause(false);
                screen_hb_pause(false);
                return;
            }

            ESP_LOGI(TAG, "OTA успішно завершено! Перезавантаження через 0.6 сек...");
            ota_post_progress(100, "Success! Rebooting...");
            send_ack(EBT_OTA_ACK_COMPLETE, 0, 100, 0);

            // Залишаємо s_active=true до самого esp_restart(), щоб дашборд не ліз поверх "Success! Rebooting..."
            vTaskDelay(pdMS_TO_TICKS(600));
            esp_restart();
            break;
        }

        case EBT_OTA_CMD_ABORT: {
            if (s_active && s_ota_handle) {
                esp_ota_abort(s_ota_handle);
                s_ota_handle = 0;
            }
            s_active = false;
            s_ota_mode_waiting = false;
            s_lower_reboot_watching = false;
            controls_tx_pause(false);
            screen_hb_pause(false);
            ESP_LOGW(TAG, "OTA скасовано, шину та UI відновлено");
            s_pending_ui_req = 4;
            break;
        }

        case EBT_OTA_CMD_LOWER_UPDATED: {
            ESP_LOGI(TAG, ">>> Отримано EBT_OTA_CMD_LOWER_UPDATED: Lower оновлено, утримуємо живлення і чекаємо ребуту <<<");
            s_ota_mode_waiting = false;
            controls_tx_pause(true);
            screen_hb_pause(true);
            disp_ign_latch_set(true);
            if (!s_lower_reboot_watching) {
                s_lower_reboot_watching = true;
                s_ota_saw_offline = false;
                s_lower_reboot_start_us = esp_timer_get_time();
                s_pending_ui_req = 3;
            }
            break;
        }

        default:
            break;
    }
}
