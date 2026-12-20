#include "ota_mgr.h"
#include "can_link.h"
#include "dashboard_tx.h"
#include "sd_storage.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "OTA_MGR";

// ── Boot / Rollback ──────────────────────────────────────────────────────────
void ota_mgr_boot_check(void) {
    esp_ota_img_states_t ota_state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running) return;

    ESP_LOGI(TAG, "Running partition: %s @ 0x%08lx", running->label, running->address);
    if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGI(TAG, "Перший успішний запуск Lower! Підтверджуємо валідність прошивки.");
            esp_ota_mark_app_valid_cancel_rollback();
        }
    }
}

// ── Оновлення Lower (ESP32-S3) ───────────────────────────────────────────────
static esp_ota_handle_t       s_lower_handle = 0;
static const esp_partition_t *s_lower_part   = NULL;

static void send_cmd(uint8_t cmd, uint32_t arg32, uint16_t arg16_a, uint16_t arg16_b);

static void restart_task(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

esp_err_t ota_mgr_lower_begin(size_t total_size) {
    s_lower_part = esp_ota_get_next_update_partition(NULL);
    if (!s_lower_part) {
        ESP_LOGE(TAG, "Не знайдено пасивного розділу для Lower OTA!");
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "Lower OTA begin: розмір %u Б, розділ %s", (unsigned)total_size, s_lower_part->label);
    // Безпека: зупиняємо тягу, телеметрію та SD-лог перед записом у SPI flash
    can_drive_pause(true);
    dashboard_tx_pause(true);
    sd_log_pause();
    // Сповіщаємо дисплей про початок оновлення Lower для утримання IGN_LATCH
    send_cmd(EBT_OTA_CMD_ENTER_MODE, (uint32_t)total_size, 0, 0);
    // OTA_WITH_SEQUENTIAL_WRITES стирає флеш поступово по секторах замість блокуючого стирання 3 МБ за раз
    esp_err_t err = esp_ota_begin(s_lower_part, OTA_WITH_SEQUENTIAL_WRITES, &s_lower_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        send_cmd(EBT_OTA_CMD_ABORT, 0, 0, 0);
        dashboard_tx_pause(false);
        can_drive_pause(false);
    }
    return err;
}

esp_err_t ota_mgr_lower_write(const void *data, size_t len) {
    if (!s_lower_handle) return ESP_ERR_INVALID_STATE;
    return esp_ota_write(s_lower_handle, data, len);
}

esp_err_t ota_mgr_lower_finish(void) {
    if (!s_lower_handle || !s_lower_part) return ESP_ERR_INVALID_STATE;
    esp_err_t err = esp_ota_end(s_lower_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Lower esp_ota_end failed: %s", esp_err_to_name(err));
        s_lower_handle = 0;
        send_cmd(EBT_OTA_CMD_ABORT, 0, 0, 0);
        dashboard_tx_pause(false);
        can_drive_pause(false);
        return err;
    }
    err = esp_ota_set_boot_partition(s_lower_part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Lower esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        s_lower_handle = 0;
        send_cmd(EBT_OTA_CMD_ABORT, 0, 0, 0);
        dashboard_tx_pause(false);
        can_drive_pause(false);
        return err;
    }
    s_lower_handle = 0;
    ESP_LOGI(TAG, "Lower OTA успішно записано! Повідомляємо дисплей про перезавантаження...");
    for (int i = 0; i < 3; i++) {
        send_cmd(EBT_OTA_CMD_LOWER_UPDATED, 0, 0, 0);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    ESP_LOGI(TAG, "Перезавантаження Lower через 1.5 сек...");
    if (xTaskCreate(restart_task, "lower_reboot", 3072, NULL, 5, NULL) != pdPASS) {
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    return ESP_OK;
}

void ota_mgr_lower_abort(void) {
    if (s_lower_handle) {
        esp_ota_abort(s_lower_handle);
        s_lower_handle = 0;
        ESP_LOGW(TAG, "Lower OTA скасовано.");
        send_cmd(EBT_OTA_CMD_ABORT, 0, 0, 0);
    }
    dashboard_tx_pause(false);
    can_drive_pause(false);
}

// ── Оновлення Display по CAN ──────────────────────────────────────────────────
static ota_disp_state_t    s_disp_state    = OTA_DISP_IDLE;
static int                 s_disp_progress = 0;
static char                s_disp_status[128] = "Готовий до оновлення";
static QueueHandle_t       s_ack_queue     = NULL;
static StreamBufferHandle_t s_stream_buf   = NULL;
static TaskHandle_t        s_sender_task   = NULL;

static char                s_file_path[128] = "";
static size_t              s_expected_size = 0;
static bool                s_use_file      = false;
static volatile bool       s_stream_ended  = false;
static volatile bool       s_abort_req     = false;

static void ota_disp_cleanup_resources(void) {
    if (s_use_file && strcmp(s_file_path, "/sdcard/update_display.bin") == 0) {
        remove(s_file_path);
    }
    if (s_stream_buf) {
        vStreamBufferDelete(s_stream_buf);
        s_stream_buf = NULL;
    }
}

ota_disp_state_t ota_mgr_display_get_state(void) {
    return s_disp_state;
}

int ota_mgr_display_get_progress(void) {
    return s_disp_progress;
}

const char* ota_mgr_display_get_status_str(void) {
    return s_disp_status;
}

void ota_mgr_display_rx_ack(const twai_message_t &msg) {
    if (msg.identifier != EBT_ID_OTA_ACK) return;
    ebt_ota_ack_msg_t ack;
    ebt_ota_ack_unpack(msg.data, &ack);
    if (s_ack_queue) {
        xQueueSend(s_ack_queue, &ack, 0);
    }
}

static void send_cmd(uint8_t cmd, uint32_t arg32, uint16_t arg16_a, uint16_t arg16_b) {
    ebt_ota_cmd_msg_t m;
    m.cmd = cmd;
    m.arg_u32 = arg32;
    m.arg_u16_a = arg16_a;
    m.arg_u16_b = arg16_b;
    uint8_t buf[8];
    ebt_ota_cmd_pack(buf, &m);
    can_send_std(EBT_ID_OTA_CMD, buf);
}

static void can_ota_sender_task(void *arg) {
    if (!s_ack_queue) {
        s_ack_queue = xQueueCreate(8, sizeof(ebt_ota_ack_msg_t));
    }
    xQueueReset(s_ack_queue);

    // 0. Призупиняємо звичайний трафік на Lower (телеметрія 20 Гц і команди VESC 200 Гц)
    dashboard_tx_pause(true);
    can_drive_pause(true);

    s_disp_state = OTA_DISP_CONNECTING;
    s_disp_progress = 0;
    snprintf(s_disp_status, sizeof(s_disp_status), "Перехід у режим оновлення по CAN...");

    FILE *f = NULL;
    size_t total_size = s_expected_size;

    if (s_use_file) {
        f = fopen(s_file_path, "rb");
        if (!f) {
            ESP_LOGE(TAG, "Не вдалося відкрити файл прошивки: %s", s_file_path);
            dashboard_tx_pause(false);
            can_drive_pause(false);
            s_disp_state = OTA_DISP_ERROR;
            snprintf(s_disp_status, sizeof(s_disp_status), "Помилка читання файлу на SD");
            ota_disp_cleanup_resources();
            s_sender_task = NULL;
            vTaskDelete(NULL);
            return;
        }
        fseek(f, 0, SEEK_END);
        total_size = ftell(f);
        fseek(f, 0, SEEK_SET);
    }

    // 1. Крок 1: Handshake переходу в режим OTA (EBT_OTA_CMD_ENTER_MODE)
    ESP_LOGI(TAG, "Крок 1: Запит переходу в режим OTA (EBT_OTA_CMD_ENTER_MODE)...");
    bool mode_entered = false;
    for (int retry = 0; retry < 5 && !mode_entered; retry++) {
        send_cmd(EBT_OTA_CMD_ENTER_MODE, 0, 0, 0);
        ebt_ota_ack_msg_t ack;
        if (xQueueReceive(s_ack_queue, &ack, pdMS_TO_TICKS(1000)) == pdTRUE) {
            if (ack.status == EBT_OTA_ACK_MODE_ENTERED) {
                mode_entered = true;
                break;
            }
        }
    }

    if (!mode_entered) {
        ESP_LOGE(TAG, "Дисплей не підтвердив перехід у режим OTA!");
        dashboard_tx_pause(false);
        can_drive_pause(false);
        s_disp_state = OTA_DISP_ERROR;
        snprintf(s_disp_status, sizeof(s_disp_status), "Дисплей не перейшов у режим OTA");
        if (f) fclose(f);
        ota_disp_cleanup_resources();
        s_sender_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Дисплей успішно перейшов у режим OTA. Звичайний обмін по CAN вимкнено.");
    vTaskDelay(pdMS_TO_TICKS(100));

    // 2. Крок 2: Handshake EBT_OTA_CMD_START
    // Сумісність зі старими білдами Display (<= b116 або коли версія ще не прийшла після ребуту Lower),
    // де arg_u32 передавався напряму в esp_ota_begin(): шлемо OTA_WITH_SEQUENTIAL_WRITES, щоб дисплей
    // не завис на стиранні 800 КБ і не зловив 10s TWDT PANIC!
    bool legacy_disp = !display_version_received() || (display_build_num() <= 116);
    uint32_t start_arg = legacy_disp ? (uint32_t)OTA_WITH_SEQUENTIAL_WRITES : (uint32_t)total_size;
    ESP_LOGI(TAG, "Крок 2: Відправка EBT_OTA_CMD_START (розмір %u Б, arg=0x%08lX, legacy_disp=%d)...",
             (unsigned)total_size, (unsigned long)start_arg, (int)legacy_disp);
    snprintf(s_disp_status, sizeof(s_disp_status), "Підготовка flash на дисплеї...");
    bool ready = false;
    for (int retry = 0; retry < 3 && !ready; retry++) {
        send_cmd(EBT_OTA_CMD_START, start_arg, 0, 0);
        ebt_ota_ack_msg_t ack;
        if (xQueueReceive(s_ack_queue, &ack, pdMS_TO_TICKS(10000)) == pdTRUE) {
            if (ack.status == EBT_OTA_ACK_READY) {
                ready = true;
                break;
            }
        }
    }

    if (!ready) {
        ESP_LOGE(TAG, "Дисплей не готовий до запису (немає ACK_READY)!");
        send_cmd(EBT_OTA_CMD_EXIT_MODE, 0, 0, 0);
        dashboard_tx_pause(false);
        can_drive_pause(false);
        s_disp_state = OTA_DISP_ERROR;
        snprintf(s_disp_status, sizeof(s_disp_status), "Помилка підготовки flash на дисплеї");
        if (f) fclose(f);
        ota_disp_cleanup_resources();
        s_sender_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Дисплей готовий, починаємо блокову передачу по CAN");
    s_disp_state = OTA_DISP_SENDING;
    snprintf(s_disp_status, sizeof(s_disp_status), "Передача блоків прошивки...");

    // 3. Блокова передача
    uint8_t block_buf[EBT_OTA_BLOCK_SIZE];
    uint16_t block_idx = 0;
    size_t bytes_sent = 0;
    bool fatal_error = false;

    while (bytes_sent < total_size && !fatal_error && !s_abort_req) {
        size_t to_read = total_size - bytes_sent;
        if (to_read > EBT_OTA_BLOCK_SIZE) to_read = EBT_OTA_BLOCK_SIZE;

        size_t actual_read = 0;
        if (s_use_file) {
            actual_read = fread(block_buf, 1, to_read, f);
        } else {
            // Потоковий режим із StreamBuffer (перевіряємо s_abort_req кожні 500 мс, таймаут 15 с)
            int idle_ticks = 0;
            while (actual_read < to_read && !s_stream_ended && !s_abort_req) {
                size_t got = xStreamBufferReceive(s_stream_buf, block_buf + actual_read,
                                                  to_read - actual_read, pdMS_TO_TICKS(500));
                if (got > 0) {
                    actual_read += got;
                    idle_ticks = 0;
                } else if (++idle_ticks >= 30) {
                    ESP_LOGE(TAG, "StreamBuffer receive timeout (15s) — aborting Display OTA");
                    fatal_error = true;
                    break;
                }
            }
            if (fatal_error || s_abort_req) break;
            if (actual_read < to_read && s_stream_ended) {
                break;
            }
        }

        if (actual_read == 0) break;

        uint16_t block_crc = ebt_crc16(block_buf, (int)actual_read);
        bool block_ok = false;

        for (int blk_retry = 0; blk_retry < 4 && !block_ok; blk_retry++) {
            // Шлемо кадри даних у блоці (по 7 байт)
            int chunks = ((int)actual_read + EBT_OTA_CHUNK_DATA_SIZE - 1) / EBT_OTA_CHUNK_DATA_SIZE;
            for (int c = 0; c < chunks; c++) {
                int c_off = c * EBT_OTA_CHUNK_DATA_SIZE;
                int c_len = (int)actual_read - c_off;
                if (c_len > EBT_OTA_CHUNK_DATA_SIZE) c_len = EBT_OTA_CHUNK_DATA_SIZE;

                uint8_t frame_data[8];
                frame_data[0] = (uint8_t)c;
                memcpy(frame_data + 1, block_buf + c_off, c_len);

                twai_message_t m = {};
                m.identifier = EBT_ID_OTA_DATA;
                m.extd = 0;
                m.data_length_code = (uint8_t)(c_len + 1);
                memcpy(m.data, frame_data, c_len + 1);
                twai_transmit(&m, pdMS_TO_TICKS(20));

                vTaskDelay(pdMS_TO_TICKS(1)); // коротка пауза для розвантаження черги TWAI
            }

            // Шлемо комміт блоку
            send_cmd(EBT_OTA_CMD_BLOCK_COMMIT, block_crc, block_idx, (uint16_t)actual_read);

            // Чекаємо ACK блоку
            ebt_ota_ack_msg_t ack;
            if (xQueueReceive(s_ack_queue, &ack, pdMS_TO_TICKS(1500)) == pdTRUE) {
                if (ack.status == EBT_OTA_ACK_BLOCK_OK && ack.block_idx == block_idx) {
                    block_ok = true;
                    int calc_pct = total_size ? (int)(((bytes_sent + actual_read) * 100ULL) / total_size) : 0;
                    s_disp_progress = (ack.progress_pct > 0) ? ack.progress_pct : calc_pct;
                    snprintf(s_disp_status, sizeof(s_disp_status), "Запис: %d%% (%u / %u Б)",
                             s_disp_progress, (unsigned)(bytes_sent + actual_read), (unsigned)total_size);
                    vTaskDelay(pdMS_TO_TICKS(5)); // дати дисплею 5 мс на завершення запису у flash та дрейн черги
                } else if (ack.status == EBT_OTA_ACK_ERROR) {
                    fatal_error = true;
                    break;
                }
            }
        }

        if (!block_ok) {
            fatal_error = true;
            break;
        }

        bytes_sent += actual_read;
        if (block_idx % 10 == 0 || bytes_sent >= total_size) {
            ESP_LOGI(TAG, "[LOWER OTA] Блок %u | Прогрес: %d%% (%u / %u Б)",
                     block_idx, s_disp_progress, (unsigned)bytes_sent, (unsigned)total_size);
        }
        block_idx++;
    }

    if (f) {
        fclose(f);
        f = NULL;
    }

    if (fatal_error || s_abort_req || bytes_sent < total_size) {
        ESP_LOGE(TAG, "Помилка/скасування передачі блоків OTA по CAN!");
        send_cmd(EBT_OTA_CMD_ABORT, 0, 0, 0);
        send_cmd(EBT_OTA_CMD_EXIT_MODE, 0, 0, 0);
        dashboard_tx_pause(false);
        can_drive_pause(false);
        s_disp_state = OTA_DISP_ERROR;
        snprintf(s_disp_status, sizeof(s_disp_status), s_abort_req ? "Оновлення скасовано" : "Помилка запису блоку на дисплеї");
        ota_disp_cleanup_resources();
        s_sender_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    // 4. Завершення EBT_OTA_CMD_END
    s_disp_state = OTA_DISP_VERIFYING;
    s_disp_progress = 100;
    snprintf(s_disp_status, sizeof(s_disp_status), "Валідація та перезапуск дисплея...");
    ESP_LOGI(TAG, "Відправка EBT_OTA_CMD_END: очікуємо валідацію на дисплеї...");

    send_cmd(EBT_OTA_CMD_END, 0, 0, 0);

    ebt_ota_ack_msg_t ack;
    if (xQueueReceive(s_ack_queue, &ack, pdMS_TO_TICKS(8000)) == pdTRUE &&
        ack.status == EBT_OTA_ACK_COMPLETE) {
        s_disp_state = OTA_DISP_SUCCESS;
        snprintf(s_disp_status, sizeof(s_disp_status), "Дисплей успішно оновлено!");
        ESP_LOGI(TAG, "OTA дисплея завершено успішно! Дисплей перезавантажується.");
    } else {
        s_disp_state = OTA_DISP_ERROR;
        snprintf(s_disp_status, sizeof(s_disp_status), "Помилка фіналізації OTA на дисплеї");
        ESP_LOGE(TAG, "Помилка відповіді на OTA_CMD_END від дисплея");
        send_cmd(EBT_OTA_CMD_EXIT_MODE, 0, 0, 0);
    }

    // Пауза перед поверненням нормального трафіку Lower (даємо дисплею спокійно піти в ребут)
    vTaskDelay(pdMS_TO_TICKS(1500));
    dashboard_tx_pause(false);
    can_drive_pause(false);

    ota_disp_cleanup_resources();
    s_sender_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t ota_mgr_display_start_from_file(const char *path) {
    if (s_sender_task != NULL || s_disp_state == OTA_DISP_CONNECTING || s_disp_state == OTA_DISP_SENDING || s_disp_state == OTA_DISP_VERIFYING) {
        return ESP_ERR_INVALID_STATE;
    }
    strncpy(s_file_path, path, sizeof(s_file_path) - 1);
    s_file_path[sizeof(s_file_path) - 1] = '\0';
    s_use_file = true;
    s_expected_size = 0;
    s_stream_ended = false;
    s_abort_req = false;
    s_disp_state = OTA_DISP_CONNECTING;

    if (xTaskCreate(can_ota_sender_task, "can_ota_tx", 4096, NULL, 5, &s_sender_task) != pdPASS) {
        s_sender_task = NULL;
        s_disp_state = OTA_DISP_ERROR;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ota_mgr_display_stream_begin(size_t total_size) {
    if (s_sender_task != NULL || s_disp_state == OTA_DISP_CONNECTING || s_disp_state == OTA_DISP_SENDING || s_disp_state == OTA_DISP_VERIFYING) {
        return ESP_ERR_INVALID_STATE;
    }
    s_use_file = false;
    s_expected_size = total_size;
    s_stream_ended = false;
    s_abort_req = false;
    s_disp_state = OTA_DISP_CONNECTING;

    if (!s_stream_buf) {
        s_stream_buf = xStreamBufferCreate(32768, 1);
        if (!s_stream_buf) {
            s_disp_state = OTA_DISP_ERROR;
            return ESP_ERR_NO_MEM;
        }
    } else {
        xStreamBufferReset(s_stream_buf);
    }

    if (xTaskCreate(can_ota_sender_task, "can_ota_tx", 4096, NULL, 5, &s_sender_task) != pdPASS) {
        s_sender_task = NULL;
        ota_disp_cleanup_resources();
        s_disp_state = OTA_DISP_ERROR;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ota_mgr_display_stream_write(const void *data, size_t len) {
    if (!s_stream_buf) return ESP_ERR_INVALID_STATE;
    size_t sent = 0;
    const uint8_t *p = (const uint8_t*)data;
    while (sent < len) {
        if (s_disp_state == OTA_DISP_ERROR || s_abort_req) {
            return ESP_FAIL;
        }
        size_t written = xStreamBufferSend(s_stream_buf, p + sent, len - sent, pdMS_TO_TICKS(1000));
        if (written == 0) {
            if (s_disp_state == OTA_DISP_ERROR || s_abort_req) return ESP_FAIL;
            // Чекаємо далі до загального ліміту? 15 ітерацій по 1с
            static int s_wait_cnt = 0;
            if (++s_wait_cnt >= 15) {
                s_wait_cnt = 0;
                ESP_LOGE(TAG, "Таймаут буфера потоку CAN OTA (>15s)");
                return ESP_ERR_TIMEOUT;
            }
            continue;
        }
        sent += written;
    }
    return ESP_OK;
}

esp_err_t ota_mgr_display_stream_finish(void) {
    s_stream_ended = true;
    return ESP_OK;
}

void ota_mgr_display_abort(void) {
    s_abort_req = true;
    s_stream_ended = true;
    if (s_sender_task == NULL) {
        send_cmd(EBT_OTA_CMD_ABORT, 0, 0, 0);
        send_cmd(EBT_OTA_CMD_EXIT_MODE, 0, 0, 0);
        dashboard_tx_pause(false);
        can_drive_pause(false);
        ota_disp_cleanup_resources();
    }
    s_disp_state = OTA_DISP_ERROR;
    snprintf(s_disp_status, sizeof(s_disp_status), "Оновлення скасовано");
}
