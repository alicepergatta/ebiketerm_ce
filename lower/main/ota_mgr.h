#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/twai.h"

// ── Boot / Rollback перевірка ──
void ota_mgr_boot_check(void);

// ── Оновлення плати Lower (ESP32-S3) ──
esp_err_t ota_mgr_lower_begin(size_t total_size);
esp_err_t ota_mgr_lower_write(const void *data, size_t len);
esp_err_t ota_mgr_lower_finish(void);
void      ota_mgr_lower_abort(void);

// ── Оновлення плати Display (ESP32-C6) по CAN ──
void ota_mgr_display_rx_ack(const twai_message_t &msg);

// Запуск оновлення Display із збереженого на SD файлу
esp_err_t ota_mgr_display_start_from_file(const char *path);

// Потоковий режим оновлення Display (через RAM буфер, якщо нема SD)
esp_err_t ota_mgr_display_stream_begin(size_t total_size);
esp_err_t ota_mgr_display_stream_write(const void *data, size_t len);
esp_err_t ota_mgr_display_stream_finish(void);
void      ota_mgr_display_abort(void);

// Стан оновлення Display
typedef enum {
    OTA_DISP_IDLE,
    OTA_DISP_CONNECTING,
    OTA_DISP_SENDING,
    OTA_DISP_VERIFYING,
    OTA_DISP_SUCCESS,
    OTA_DISP_ERROR
} ota_disp_state_t;

ota_disp_state_t ota_mgr_display_get_state(void);
int              ota_mgr_display_get_progress(void); // 0..100%
const char*      ota_mgr_display_get_status_str(void);
