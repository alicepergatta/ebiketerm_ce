#include "screenshot.h"
#include "config.h"
#include "can_link.h"
#include "can_ota.h"
#include "controls.h"
#include "screensaver.h"
#include "dev_mock.h"
#include "ui.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ebt_enums.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "SNAP";

static lv_disp_t *s_disp = NULL;
static void (*s_orig_flush_cb)(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map) = NULL;
static volatile bool s_serial_capture_active = false;
static volatile bool s_can_capture_active    = false;

// ── USB Serial Base64 ────────────────────────────────────────────────────────
static const char B64_CHARS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void print_base64(const uint8_t *data, size_t len)
{
    char out_buf[76];
    size_t i = 0;
    while (i < len) {
        size_t chunk = (len - i >= 48) ? 48 : (len - i);
        size_t o = 0;
        for (size_t j = 0; j < chunk; j += 3) {
            uint32_t b0 = data[i + j];
            uint32_t b1 = (j + 1 < chunk) ? data[i + j + 1] : 0;
            uint32_t b2 = (j + 2 < chunk) ? data[i + j + 2] : 0;
            uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

            out_buf[o++] = B64_CHARS[(triple >> 18) & 0x3F];
            out_buf[o++] = B64_CHARS[(triple >> 12) & 0x3F];
            out_buf[o++] = (j + 1 < chunk) ? B64_CHARS[(triple >> 6) & 0x3F] : '=';
            out_buf[o++] = (j + 2 < chunk) ? B64_CHARS[triple & 0x3F] : '=';
        }
        out_buf[o++] = '\n';
        out_buf[o] = '\0';
        fputs(out_buf, stdout);
        i += chunk;
    }
}

// ── CAN RLE Streaming State (нуль постійних буферів/тасків у простої) ────────
static volatile bool s_can_busy       = false;
static volatile bool s_can_abort      = false;
static volatile bool s_can_wake_ss    = true;
static SemaphoreHandle_t s_ack_sem    = NULL;
static volatile uint8_t  s_ack_type   = 0;
static volatile uint16_t s_ack_block  = 0;

static uint8_t  s_blk_buf[EBT_SNAP_BLOCK_SIZE];
static uint16_t s_blk_len             = 0;
static uint16_t s_blk_idx             = 0;
static uint32_t s_total_rle_bytes     = 0;
static bool     s_can_stream_ok       = true;

static void send_snap_meta(const ebt_snap_meta_msg_t *m)
{
    uint8_t buf[8];
    ebt_snap_meta_pack(buf, m);
    can_send_std(EBT_ID_SNAP_META, buf);
}

static void send_snap_err(uint8_t err_code)
{
    ebt_snap_meta_msg_t m = {};
    m.type  = EBT_SNAP_META_ERR;
    m.u16_a = err_code;
    send_snap_meta(&m);
}

static bool can_flush_block(void)
{
    if (!s_can_stream_ok || s_can_abort) return false;
    if (s_blk_len == 0) return true;

    const uint16_t idx = s_blk_idx;
    const uint16_t len = s_blk_len;
    const uint16_t crc = ebt_crc16(s_blk_buf, len);

    for (int attempt = 0; attempt < 4; attempt++) {
        if (s_can_abort) { s_can_stream_ok = false; return false; }

        // Очищаємо можливий старий семафор перед передачею
        xSemaphoreTake(s_ack_sem, 0);

        uint8_t nchunks = (uint8_t)((len + EBT_SNAP_CHUNK_DATA_SIZE - 1) / EBT_SNAP_CHUNK_DATA_SIZE);
        for (uint8_t seq = 0; seq < nchunks; seq++) {
            uint8_t frame[8] = {};
            frame[0] = seq;
            uint16_t off = (uint16_t)seq * EBT_SNAP_CHUNK_DATA_SIZE;
            uint16_t rem = len - off;
            uint16_t cp  = (rem > EBT_SNAP_CHUNK_DATA_SIZE) ? EBT_SNAP_CHUNK_DATA_SIZE : rem;
            memcpy(&frame[1], &s_blk_buf[off], cp);
            can_send_std(EBT_ID_SNAP_DATA, frame);
            // Легкий pacing кожні 8 кадрів, щоб не переповнити RX-чергу TWAI
            if ((seq & 7) == 7) {
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        }

        ebt_snap_meta_msg_t cm = {};
        cm.type  = EBT_SNAP_META_BLOCK_COMMIT;
        cm.u16_a = idx;
        cm.u16_b = len;
        cm.u16_c = crc;
        send_snap_meta(&cm);

        if (xSemaphoreTake(s_ack_sem, pdMS_TO_TICKS(500)) == pdTRUE) {
            if (s_can_abort) {
                s_can_stream_ok = false;
                return false;
            }
            if (s_ack_type == EBT_SNAP_CMD_BLOCK_ACK && s_ack_block == idx) {
                s_total_rle_bytes += len;
                s_blk_idx++;
                s_blk_len = 0;
                return true;
            }
            // NACK або інший блок -> повторюємо спробу
        }
    }

    ESP_LOGW(TAG, "CAN snap timeout/NACK on block %u", (unsigned)idx);
    s_can_stream_ok = false;
    return false;
}

static inline void rle_emit_byte(uint8_t b)
{
    if (!s_can_stream_ok || s_can_abort) return;
    s_blk_buf[s_blk_len++] = b;
    if (s_blk_len >= EBT_SNAP_BLOCK_SIZE) {
        can_flush_block();
    }
}

static inline void rle_emit_u16_be(uint16_t v)
{
    rle_emit_byte((uint8_t)(v >> 8));
    rle_emit_byte((uint8_t)(v & 0xFF));
}

// Формат RLE RGB565:
//   0xFF + x1(u16 BE) + y1(u16 BE) + x2(u16 BE) + y2(u16 BE) -> початок смуги (band)
//   0x80..0xFE -> повтор (hdr - 0x80 + 2) однакових пікселів [2..128], далі 2 байти RGB565 (b0, b1)
//   0x00..0x7F -> літерал (hdr + 1) різних пікселів [1..128], далі count * 2 байти RGB565
static void rle_encode_band(const lv_area_t *area, const uint8_t *px_bytes)
{
    if (!s_can_stream_ok || s_can_abort) return;

    const uint16_t x1 = (uint16_t)area->x1;
    const uint16_t y1 = (uint16_t)area->y1;
    const uint16_t x2 = (uint16_t)area->x2;
    const uint16_t y2 = (uint16_t)area->y2;
    const uint32_t npix = (uint32_t)(x2 - x1 + 1) * (uint32_t)(y2 - y1 + 1);

    rle_emit_byte(0xFF);
    rle_emit_u16_be(x1);
    rle_emit_u16_be(y1);
    rle_emit_u16_be(x2);
    rle_emit_u16_be(y2);

    uint32_t i = 0;
    while (i < npix && s_can_stream_ok && !s_can_abort) {
        uint8_t b0 = px_bytes[i * 2];
        uint8_t b1 = px_bytes[i * 2 + 1];

        // Перевіряємо довжину повтору однакових пікселів
        uint32_t run = 1;
        while (run < 128 && (i + run) < npix &&
               px_bytes[(i + run) * 2] == b0 &&
               px_bytes[(i + run) * 2 + 1] == b1) {
            run++;
        }

        if (run >= 2) {
            rle_emit_byte((uint8_t)(0x80u + (run - 2u)));
            rle_emit_byte(b0);
            rle_emit_byte(b1);
            i += run;
        } else {
            // Накопичуємо літеральний відрізок доки не зустрінемо повтор >= 2 або 128 пікселів
            uint32_t lit_start = i;
            uint32_t lit_len = 1;
            i++;
            while (lit_len < 128 && i < npix) {
                if ((i + 1) < npix &&
                    px_bytes[i * 2] == px_bytes[(i + 1) * 2] &&
                    px_bytes[i * 2 + 1] == px_bytes[(i + 1) * 2 + 1]) {
                    break;
                }
                lit_len++;
                i++;
            }
            rle_emit_byte((uint8_t)(lit_len - 1u));
            for (uint32_t k = 0; k < lit_len; k++) {
                rle_emit_byte(px_bytes[(lit_start + k) * 2]);
                rle_emit_byte(px_bytes[(lit_start + k) * 2 + 1]);
            }
        }
    }
}

static void screenshot_flush_hook(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    // Обов'язково передаємо в рідний драйвер панелі для виводу на реальний LCD
    if (s_orig_flush_cb) {
        s_orig_flush_cb(drv, area, color_map);
    }

    if (s_serial_capture_active && color_map) {
        int w = area->x2 - area->x1 + 1;
        int h = area->y2 - area->y1 + 1;
        size_t bytes = (size_t)w * h * sizeof(lv_color_t);

        printf("BAND:%d,%d,%d,%d\n", area->x1, area->y1, area->x2, area->y2);
        print_base64((const uint8_t *)color_map, bytes);
        fflush(stdout);
    }

    if (s_can_capture_active && color_map) {
        rle_encode_band(area, (const uint8_t *)color_map);
    }
}

static void snap_can_task(void *arg)
{
    (void)arg;
    int64_t t0 = esp_timer_get_time();

    if (s_can_wake_ss) {
        screensaver_wake();
    }

    // Призупиняємо 500 Гц DRIVE_CMD та HB на ~1 с, щоб шина була чистою
    controls_tx_pause(true);
    screen_hb_pause(true);
    vTaskDelay(pdMS_TO_TICKS(15));

    s_blk_len         = 0;
    s_blk_idx         = 0;
    s_total_rle_bytes = 0;
    s_can_stream_ok   = true;

    ebt_snap_meta_msg_t bm = {};
    bm.type  = EBT_SNAP_META_BEGIN;
    bm.u16_a = DISP_LCD_HRES;
    bm.u16_b = DISP_LCD_VRES;
    bm.u16_c = EBT_SNAP_FMT_RLE_RGB565;
    send_snap_meta(&bm);

    if (lvgl_port_lock(1000)) {
        s_can_capture_active = true;
        lv_obj_invalidate(lv_scr_act());
        lv_refr_now(s_disp);
        s_can_capture_active = false;
        lvgl_port_unlock();
    } else {
        ESP_LOGW(TAG, "CAN snap failed to lock LVGL");
        s_can_stream_ok = false;
    }

    if (s_can_stream_ok && !s_can_abort) {
        can_flush_block();
    }

    if (s_can_stream_ok && !s_can_abort) {
        ebt_snap_meta_msg_t em = {};
        em.type  = EBT_SNAP_META_END;
        em.u32_a = s_total_rle_bytes;
        em.u16_a = s_blk_idx;
        send_snap_meta(&em);
        int elapsed_ms = (int)((esp_timer_get_time() - t0) / 1000LL);
        ESP_LOGI(TAG, "CAN snap done: %lu RLE bytes (%u blocks) in %d ms",
                 (unsigned long)s_total_rle_bytes, (unsigned)s_blk_idx, elapsed_ms);
    } else {
        send_snap_err(3); // aborted / failed
    }

    controls_tx_pause(false);
    screen_hb_pause(false);
    s_can_busy = false;
    vTaskDelete(NULL);
}

// ── Черга відкладених дистанційних кнопок та mock-команд по CAN ──────────────
static portMUX_TYPE s_rem_mux = portMUX_INITIALIZER_UNLOCKED;

struct RemBtn { uint8_t id; uint8_t evt; };
static RemBtn  s_btn_q[4];
static uint8_t s_btn_head = 0, s_btn_tail = 0;

static char    s_rcmd_rx[72];
static uint8_t s_rcmd_rx_len = 0;
static char    s_rcmd_pending[72];
static volatile bool s_rcmd_ready = false;

void screenshot_can_rx_frame(const uint8_t data[8])
{
    ebt_snap_cmd_msg_t m;
    ebt_snap_cmd_unpack(data, &m);

    if (m.cmd == EBT_SNAP_CMD_BLOCK_ACK || m.cmd == EBT_SNAP_CMD_BLOCK_NACK) {
        s_ack_type  = m.cmd;
        s_ack_block = m.block_idx;
        if (s_ack_sem) xSemaphoreGive(s_ack_sem);
        return;
    }

    if (m.cmd == EBT_SNAP_CMD_ABORT) {
        s_can_abort = true;
        if (s_ack_sem) xSemaphoreGive(s_ack_sem);
        return;
    }

    if (m.cmd == EBT_SNAP_CMD_START) {
        if (can_ota_is_active()) { send_snap_err(4); return; }
        if (!s_disp)             { send_snap_err(2); return; }
        if (s_can_busy)          { send_snap_err(1); return; }
        if (!s_ack_sem)          { s_ack_sem = xSemaphoreCreateBinary(); }
        if (!s_ack_sem)          { send_snap_err(3); return; }

        s_can_busy    = true;
        s_can_abort   = false;
        s_can_wake_ss = (m.a & EBT_SNAP_FLAG_WAKE_SS) != 0;
        if (xTaskCreate(snap_can_task, "snap_can", 4096, NULL, 4, NULL) != pdPASS) {
            s_can_busy = false;
            send_snap_err(3);
        }
        return;
    }

    if (m.cmd == EBT_SNAP_CMD_REMOTE_BTN) {
        if (can_ota_is_active()) return;
        taskENTER_CRITICAL(&s_rem_mux);
        uint8_t next = (uint8_t)((s_btn_head + 1) & 3);
        if (next != s_btn_tail) {
            s_btn_q[s_btn_head].id  = m.a;
            s_btn_q[s_btn_head].evt = m.b;
            s_btn_head = next;
        }
        taskEXIT_CRITICAL(&s_rem_mux);
        return;
    }

    if (m.cmd == EBT_SNAP_CMD_REMOTE_CMD) {
        if (can_ota_is_active()) return;
        if (m.a & EBT_SNAP_RCMD_FIRST) {
            s_rcmd_rx_len = 0;
        }
        for (int i = 0; i < 6; i++) {
            char c = (char)m.text[i];
            if (c == '\0') break;
            if (s_rcmd_rx_len < sizeof(s_rcmd_rx) - 1) {
                s_rcmd_rx[s_rcmd_rx_len++] = c;
            }
        }
        if (m.a & EBT_SNAP_RCMD_LAST) {
            s_rcmd_rx[s_rcmd_rx_len] = '\0';
            taskENTER_CRITICAL(&s_rem_mux);
            strlcpy(s_rcmd_pending, s_rcmd_rx, sizeof(s_rcmd_pending));
            s_rcmd_ready = true;
            taskEXIT_CRITICAL(&s_rem_mux);
            s_rcmd_rx_len = 0;
        }
        return;
    }
}

void screenshot_remote_poll(void)
{
    // 1. Обробка віртуальних кнопок
    while (true) {
        RemBtn rb = {};
        bool have = false;
        taskENTER_CRITICAL(&s_rem_mux);
        if (s_btn_tail != s_btn_head) {
            rb = s_btn_q[s_btn_tail];
            s_btn_tail = (uint8_t)((s_btn_tail + 1) & 3);
            have = true;
        }
        taskEXIT_CRITICAL(&s_rem_mux);
        if (!have) break;

        screensaver_wake();
        ui_handle_button_local(rb.id, rb.evt);
    }

    // 2. Обробка дистанційної mock/CLI-команди
    if (s_rcmd_ready) {
        char cmd[72];
        taskENTER_CRITICAL(&s_rem_mux);
        strlcpy(cmd, s_rcmd_pending, sizeof(cmd));
        s_rcmd_ready = false;
        taskEXIT_CRITICAL(&s_rem_mux);

        screensaver_wake();
        ESP_LOGI(TAG, "Remote CAN cmd: '%s'", cmd);
        dev_mock_handle_cmd(cmd);
    }
}

void screenshot_init(lv_disp_t *disp)
{
    s_disp = disp;
    if (disp && disp->driver && disp->driver->flush_cb != screenshot_flush_hook) {
        s_orig_flush_cb = disp->driver->flush_cb;
        disp->driver->flush_cb = screenshot_flush_hook;
    }
}

void screenshot_capture(void)
{
    if (!s_disp) {
        printf("[SCREENSHOT] Помилка: дисплей не ініціалізовано\n");
        fflush(stdout);
        return;
    }

    lvgl_port_lock(0);

    printf("\n---BEGIN SCREENSHOT W:%d H:%d FMT:RGB565---\n", DISP_LCD_HRES, DISP_LCD_VRES);
    fflush(stdout);

    s_serial_capture_active = true;

    // Інвалідуємо поточний активний екран
    lv_obj_invalidate(lv_scr_act());

    // Синхронно форсуємо перемальовку всіх смуг прямо зараз
    lv_refr_now(s_disp);

    s_serial_capture_active = false;

    printf("---END SCREENSHOT---\n");
    fflush(stdout);

    lvgl_port_unlock();
}
