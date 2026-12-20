#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

struct DispSnapStats {
    uint16_t width;
    uint16_t height;
    uint32_t rle_bytes;
    uint32_t png_bytes;
    uint16_t blocks;
    uint16_t retries;
    uint32_t can_ms;
    uint32_t png_ms;
    uint32_t total_ms;
};

// Обробники вхідних CAN-кадрів від Display (викликати з can_rx_task)
void disp_snap_rx_meta(const uint8_t data[8]);
void disp_snap_rx_data(const uint8_t data[8]);

// Перевірка, чи можна робити скріншот / дистанційне керування (байк стоїть, газ=0, OTA неактивне)
bool disp_snap_is_safe_stationary(char *err_buf, size_t err_sz);

// Захопити скріншот дисплея по CAN та закодувати в PNG (PSRAM + ROM miniz).
// Повертає true при успіху; викликувач має звільнити *out_png через disp_snap_free_png().
bool disp_snap_capture_png(uint8_t **out_png, size_t *out_len, bool wake_ss,
                           DispSnapStats *stats, char *err_buf, size_t err_sz);
void disp_snap_free_png(uint8_t *png_buf);

// Захопити PNG і зберегти на SD-карту (/sdcard/snap_YYYYMMDD_HHMMSS.png)
bool disp_snap_save_sd(char *out_filename, size_t fn_sz, bool wake_ss,
                       DispSnapStats *stats, char *err_buf, size_t err_sz);

// Дистанційна віртуальна кнопка на дисплей по CAN (тільки на стоянці)
bool disp_snap_send_btn(uint8_t btn_id, uint8_t btn_event, char *err_buf, size_t err_sz);

// Дистанційна mock/CLI-команда на дисплей по CAN (до 63 символів, тільки на стоянці)
bool disp_snap_send_cmd(const char *cmd, char *err_buf, size_t err_sz);
