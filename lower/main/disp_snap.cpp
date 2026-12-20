#include "disp_snap.h"
#include "can_link.h"
#include "dashboard_tx.h"
#include "ebike_data.h"
#include "ota_mgr.h"
#include "sd_storage.h"
#include "rtc_ds3231.h"
#include "ebt_can_ids.h"
#include "ebt_can_msgs.h"
#include "ebt_enums.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "DISP_SNAP";

// ── Стан прийому CAN-сесії (синхронізовано через s_evt_sem та s_rx_mux) ──────
static SemaphoreHandle_t s_snap_mux = NULL;
static SemaphoreHandle_t s_evt_sem  = NULL;
static portMUX_TYPE      s_rx_mux   = portMUX_INITIALIZER_UNLOCKED;

static volatile bool     s_session_active = false;
static uint8_t           s_rx_blk[EBT_SNAP_BLOCK_SIZE];
static volatile uint32_t s_rx_chunk_mask  = 0;

static volatile bool     s_got_begin      = false;
static volatile uint16_t s_begin_w        = 0;
static volatile uint16_t s_begin_h        = 0;
static volatile uint8_t  s_begin_fmt      = 0;

static volatile bool     s_got_commit     = false;
static volatile uint16_t s_commit_idx     = 0;
static volatile uint16_t s_commit_len     = 0;
static volatile uint16_t s_commit_crc     = 0;

static volatile bool     s_got_end        = false;
static volatile uint32_t s_end_rle_bytes  = 0;
static volatile uint16_t s_end_blocks     = 0;

static volatile bool     s_got_err        = false;
static volatile uint8_t  s_err_code       = 0;

static void ensure_sync(void)
{
    if (!s_snap_mux) s_snap_mux = xSemaphoreCreateMutex();
    if (!s_evt_sem)  s_evt_sem  = xSemaphoreCreateBinary();
}

static void send_snap_cmd(const ebt_snap_cmd_msg_t *m)
{
    uint8_t buf[8];
    ebt_snap_cmd_pack(buf, m);
    can_send_std(EBT_ID_SNAP_CMD, buf);
}

void disp_snap_rx_data(const uint8_t data[8])
{
    if (!s_session_active) return;
    uint8_t seq = data[0];
    if (seq >= EBT_SNAP_CHUNKS_PER_BLOCK) return;

    taskENTER_CRITICAL(&s_rx_mux);
    memcpy(&s_rx_blk[(size_t)seq * EBT_SNAP_CHUNK_DATA_SIZE], &data[1], EBT_SNAP_CHUNK_DATA_SIZE);
    s_rx_chunk_mask |= (1u << seq);
    taskEXIT_CRITICAL(&s_rx_mux);
}

void disp_snap_rx_meta(const uint8_t data[8])
{
    if (!s_session_active) return;
    ebt_snap_meta_msg_t m;
    ebt_snap_meta_unpack(data, &m);

    taskENTER_CRITICAL(&s_rx_mux);
    if (m.type == EBT_SNAP_META_BEGIN) {
        s_begin_w   = m.u16_a;
        s_begin_h   = m.u16_b;
        s_begin_fmt = (uint8_t)m.u16_c;
        s_got_begin = true;
    } else if (m.type == EBT_SNAP_META_BLOCK_COMMIT) {
        s_commit_idx = m.u16_a;
        s_commit_len = m.u16_b;
        s_commit_crc = m.u16_c;
        s_got_commit = true;
    } else if (m.type == EBT_SNAP_META_END) {
        s_end_rle_bytes = m.u32_a;
        s_end_blocks    = m.u16_a;
        s_got_end       = true;
    } else if (m.type == EBT_SNAP_META_ERR) {
        s_err_code = (uint8_t)m.u16_a;
        s_got_err  = true;
    }
    taskEXIT_CRITICAL(&s_rx_mux);

    if (s_evt_sem) xSemaphoreGive(s_evt_sem);
}

// ── Потоковий RLE RGB565 декодер у RGB888 канву ──────────────────────────────
enum RleState { RLE_HDR, RLE_BAND_HDR, RLE_REP_PX, RLE_LIT_PX };

struct RleDecoder {
    uint8_t  *canvas;
    uint16_t  w, h;
    uint16_t  bx1, by1, bx2, by2;
    uint16_t  cx, cy;
    RleState  st;
    uint8_t   arg[8];
    uint8_t   arg_i;
    uint16_t  run_rem;

    void init(uint8_t *rgb888, uint16_t width, uint16_t height) {
        canvas = rgb888;
        w = width; h = height;
        bx1 = by1 = 0;
        bx2 = (width > 0) ? (width - 1) : 0;
        by2 = (height > 0) ? (height - 1) : 0;
        cx = cy = 0;
        st = RLE_HDR;
        arg_i = 0;
        run_rem = 0;
    }

    inline void put_pixel_rgb(uint8_t r, uint8_t g, uint8_t b) {
        if (cx < w && cy < h) {
            size_t idx = ((size_t)cy * w + cx) * 3u;
            canvas[idx]     = r;
            canvas[idx + 1] = g;
            canvas[idx + 2] = b;
        }
        if (cx < bx2) {
            cx++;
        } else {
            cx = bx1;
            if (cy <= by2) cy++;
        }
    }

    static inline void rgb565_be_to_888(uint8_t b0, uint8_t b1, uint8_t &r, uint8_t &g, uint8_t &b) {
        uint16_t val = (uint16_t)(((uint16_t)b0 << 8) | b1);
        r = (uint8_t)(((val >> 11) & 0x1Fu) * 255u / 31u);
        g = (uint8_t)(((val >> 5)  & 0x3Fu) * 255u / 63u);
        b = (uint8_t)(( val        & 0x1Fu) * 255u / 31u);
    }

    void feed(const uint8_t *buf, size_t len) {
        for (size_t i = 0; i < len; i++) {
            uint8_t byte = buf[i];
            switch (st) {
                case RLE_HDR:
                    if (byte == 0xFF) {
                        st = RLE_BAND_HDR;
                        arg_i = 0;
                    } else if (byte >= 0x80) {
                        run_rem = (uint16_t)(byte - 0x80u) + 2u;
                        st = RLE_REP_PX;
                        arg_i = 0;
                    } else {
                        run_rem = (uint16_t)byte + 1u;
                        st = RLE_LIT_PX;
                        arg_i = 0;
                    }
                    break;
                case RLE_BAND_HDR:
                    arg[arg_i++] = byte;
                    if (arg_i == 8) {
                        bx1 = (uint16_t)((arg[0] << 8) | arg[1]);
                        by1 = (uint16_t)((arg[2] << 8) | arg[3]);
                        bx2 = (uint16_t)((arg[4] << 8) | arg[5]);
                        by2 = (uint16_t)((arg[6] << 8) | arg[7]);
                        cx = bx1;
                        cy = by1;
                        st = RLE_HDR;
                    }
                    break;
                case RLE_REP_PX:
                    arg[arg_i++] = byte;
                    if (arg_i == 2) {
                        uint8_t r, g, b;
                        rgb565_be_to_888(arg[0], arg[1], r, g, b);
                        for (uint16_t k = 0; k < run_rem; k++) {
                            put_pixel_rgb(r, g, b);
                        }
                        st = RLE_HDR;
                    }
                    break;
                case RLE_LIT_PX:
                    arg[arg_i++] = byte;
                    if (arg_i == 2) {
                        uint8_t r, g, b;
                        rgb565_be_to_888(arg[0], arg[1], r, g, b);
                        put_pixel_rgb(r, g, b);
                        arg_i = 0;
                        if (--run_rem == 0) st = RLE_HDR;
                    }
                    break;
            }
        }
    }
};

// ── Перевірка безпеки ────────────────────────────────────────────────────────
bool disp_snap_is_safe_stationary(char *err_buf, size_t err_sz)
{
    EbikeLive live = EbikeData::instance().getLiveData();
    if (live.speed_kmh >= 1.0f) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Vehicle is moving (%.1f km/h)", live.speed_kmh);
        return false;
    }
    if (lower_throttle_permille() >= 25) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Throttle active");
        return false;
    }
    ota_disp_state_t os = ota_mgr_display_get_state();
    if (os == OTA_DISP_CONNECTING || os == OTA_DISP_SENDING || os == OTA_DISP_VERIFYING) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "OTA in progress");
        return false;
    }
    if (!screen_online()) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Display offline");
        return false;
    }
    return true;
}

void disp_snap_free_png(uint8_t *png_buf)
{
    if (png_buf) free(png_buf);
}

static inline void png_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static size_t png_append_chunk(uint8_t *dst, const char tag[4], const uint8_t *data, uint32_t len)
{
    png_put_be32(dst, len);
    memcpy(dst + 4, tag, 4);
    if (len > 0 && data) memcpy(dst + 8, data, len);
    uint32_t crc = esp_rom_crc32_le(0, dst + 4, 4 + len);
    png_put_be32(dst + 8 + len, crc);
    return 12u + len;
}

// Кодує RGB888 канву у 100% стандартний PNG (RFC 1950/1951 stored-block zlib + Adler-32 + CRC-32).
// Нуль ROM-залежностей miniz, <128 Б стеку, ~4 мс кодування, один PSRAM-буфер (~165 КБ).
static uint8_t *encode_rgb888_to_png_psram(const uint8_t *rgb, uint16_t w, uint16_t h, size_t *out_len)
{
    *out_len = 0;
    const size_t row_bytes = 1u + (size_t)w * 3u;
    const size_t raw_sz    = row_bytes * (size_t)h;
    const size_t max_blk   = 65535u;
    const size_t nblocks   = (raw_sz + max_blk - 1u) / max_blk;
    const size_t zlib_sz   = 2u + nblocks * 5u + raw_sz + 4u;
    const size_t png_sz    = 8u + 25u + (12u + zlib_sz) + 12u;

    uint8_t *png = (uint8_t *)heap_caps_malloc(png_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!png) return NULL;

    static const uint8_t PNG_SIG[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    size_t p = 0;
    memcpy(png + p, PNG_SIG, 8); p += 8;

    uint8_t ihdr[13] = {};
    png_put_be32(ihdr + 0, w);
    png_put_be32(ihdr + 4, h);
    ihdr[8] = 8; // 8-bit depth
    ihdr[9] = 2; // Color type 2 = Truecolor RGB
    p += png_append_chunk(png + p, "IHDR", ihdr, 13);

    // IDAT chunk header (пишемо прямо у png без зайвих копіювань)
    const size_t idat_pos = p;
    png_put_be32(png + p, (uint32_t)zlib_sz); p += 4;
    memcpy(png + p, "IDAT", 4);               p += 4;

    // Zlib header: CMF=0x78 (deflate 32K), FLG=0x01 (no dict, FCHECK ok)
    png[p++] = 0x78;
    png[p++] = 0x01;

    uint32_t adler_s1 = 1u, adler_s2 = 0u;
    size_t cur_row = 0, cur_col = 0; // cur_col: 0 = filter byte (0x00), 1..w*3 = RGB bytes
    size_t rem_raw = raw_sz;

    while (rem_raw > 0) {
        size_t blk_len = (rem_raw > max_blk) ? max_blk : rem_raw;
        uint8_t bfinal = (rem_raw == blk_len) ? 0x01u : 0x00u;
        uint16_t l16   = (uint16_t)blk_len;
        uint16_t nl16  = (uint16_t)(~l16);
        png[p++] = bfinal;
        png[p++] = (uint8_t)(l16 & 0xFFu);
        png[p++] = (uint8_t)(l16 >> 8);
        png[p++] = (uint8_t)(nl16 & 0xFFu);
        png[p++] = (uint8_t)(nl16 >> 8);

        size_t left = blk_len;
        while (left > 0) {
            if (cur_col == 0) {
                png[p++] = 0x00;
                // Adler-32 для байта 0x00: s1 не міняється, s2 += s1
                adler_s2 += adler_s1;
                if (adler_s2 >= 65521u) adler_s2 -= 65521u;
                cur_col = 1;
                left--;
            } else {
                size_t row_rgb_rem = (size_t)w * 3u - (cur_col - 1u);
                size_t take = (left < row_rgb_rem) ? left : row_rgb_rem;
                const uint8_t *src = rgb + cur_row * (size_t)w * 3u + (cur_col - 1u);
                memcpy(png + p, src, take);
                for (size_t i = 0; i < take; i++) {
                    adler_s1 += src[i];
                    if (adler_s1 >= 65521u) adler_s1 -= 65521u;
                    adler_s2 += adler_s1;
                    if (adler_s2 >= 65521u) adler_s2 -= 65521u;
                }
                p += take;
                cur_col += take;
                left -= take;
                if (cur_col >= row_bytes) {
                    cur_col = 0;
                    cur_row++;
                }
            }
        }
        rem_raw -= blk_len;
    }

    png_put_be32(png + p, (adler_s2 << 16) | adler_s1); p += 4;
    uint32_t idat_crc = esp_rom_crc32_le(0, png + idat_pos + 4, (uint32_t)(4u + zlib_sz));
    png_put_be32(png + p, idat_crc); p += 4;

    p += png_append_chunk(png + p, "IEND", NULL, 0);

    *out_len = p;
    return png;
}

bool disp_snap_capture_png(uint8_t **out_png, size_t *out_len, bool wake_ss,
                           DispSnapStats *stats, char *err_buf, size_t err_sz)
{
    if (out_png) *out_png = NULL;
    if (out_len) *out_len = 0;
    if (stats) memset(stats, 0, sizeof(*stats));

    if (!disp_snap_is_safe_stationary(err_buf, err_sz)) {
        return false;
    }

    ensure_sync();
    if (!s_snap_mux || !s_evt_sem) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "OOM sync");
        return false;
    }
    if (xSemaphoreTake(s_snap_mux, pdMS_TO_TICKS(6000)) != pdTRUE) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Screenshot busy");
        return false;
    }

    int64_t t_start = esp_timer_get_time();

    // Попередньо алокуємо канву 172x320x3 в PSRAM (якщо дисплей іншого розміру — переалокуємо після BEGIN)
    uint16_t cur_w = 172, cur_h = 320;
    uint8_t *canvas = (uint8_t *)heap_caps_calloc((size_t)cur_w * cur_h * 3u, 1,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!canvas) {
        canvas = (uint8_t *)calloc((size_t)cur_w * cur_h * 3u, 1);
    }
    if (!canvas) {
        xSemaphoreGive(s_snap_mux);
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Out of PSRAM/RAM");
        return false;
    }

    // Скидаємо стан прийому
    taskENTER_CRITICAL(&s_rx_mux);
    s_got_begin = false;
    s_got_commit = false;
    s_got_end = false;
    s_got_err = false;
    s_rx_chunk_mask = 0;
    s_session_active = true;
    taskEXIT_CRITICAL(&s_rx_mux);
    xSemaphoreTake(s_evt_sem, 0);

    // Ставимо тягу та телеметрію на коротку паузу, щоб шина була повністю чиста
    can_drive_pause(true);
    dashboard_tx_pause(true);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Шлемо START
    ebt_snap_cmd_msg_t start_cmd = {};
    start_cmd.cmd = EBT_SNAP_CMD_START;
    start_cmd.a   = wake_ss ? EBT_SNAP_FLAG_WAKE_SS : 0;
    send_snap_cmd(&start_cmd);

    RleDecoder dec;
    dec.init(canvas, cur_w, cur_h);

    bool ok = false;
    bool began = false;
    uint16_t expected_blk = 0;
    uint16_t retries = 0;
    uint32_t rle_bytes_rx = 0;
    int64_t deadline = t_start + 8000000LL; // 8 сек загальний ліміт

    while (esp_timer_get_time() < deadline) {
        int wait_ms = began ? 1200 : 2000;
        if (xSemaphoreTake(s_evt_sem, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
            if (err_buf && err_sz) snprintf(err_buf, err_sz, began ? "CAN block timeout" : "Display did not respond");
            break;
        }

        // Зчитуємо прапорці під спінлоком
        bool got_begin, got_commit, got_end, got_err;
        uint16_t bw, bh, cidx, clen, ccrc, eblks;
        uint8_t bfmt, ecode;
        uint32_t erle;
        taskENTER_CRITICAL(&s_rx_mux);
        got_begin  = s_got_begin;  s_got_begin  = false; bw = s_begin_w; bh = s_begin_h; bfmt = s_begin_fmt;
        got_commit = s_got_commit; s_got_commit = false; cidx = s_commit_idx; clen = s_commit_len; ccrc = s_commit_crc;
        got_end    = s_got_end;    s_got_end    = false; erle = s_end_rle_bytes; eblks = s_end_blocks;
        got_err    = s_got_err;    s_got_err    = false; ecode = s_err_code;
        taskEXIT_CRITICAL(&s_rx_mux);

        if (got_err) {
            if (err_buf && err_sz) snprintf(err_buf, err_sz, "Display snap error (%u)", (unsigned)ecode);
            break;
        }

        if (got_begin) {
            if (bfmt != EBT_SNAP_FMT_RLE_RGB565 || bw == 0 || bh == 0 || bw > 320 || bh > 320) {
                if (err_buf && err_sz) snprintf(err_buf, err_sz, "Unsupported format %ux%u fmt=%u",
                                                (unsigned)bw, (unsigned)bh, (unsigned)bfmt);
                break;
            }
            if (bw != cur_w || bh != cur_h) {
                free(canvas);
                cur_w = bw; cur_h = bh;
                canvas = (uint8_t *)heap_caps_calloc((size_t)cur_w * cur_h * 3u, 1,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!canvas) canvas = (uint8_t *)calloc((size_t)cur_w * cur_h * 3u, 1);
                if (!canvas) {
                    if (err_buf && err_sz) snprintf(err_buf, err_sz, "OOM resize canvas");
                    break;
                }
            }
            dec.init(canvas, cur_w, cur_h);
            began = true;
            expected_blk = 0;
            rle_bytes_rx = 0;
        }

        if (got_commit) {
            uint8_t local_blk[EBT_SNAP_BLOCK_SIZE];
            uint32_t mask = 0;
            taskENTER_CRITICAL(&s_rx_mux);
            memcpy(local_blk, s_rx_blk, EBT_SNAP_BLOCK_SIZE);
            mask = s_rx_chunk_mask;
            s_rx_chunk_mask = 0;
            taskEXIT_CRITICAL(&s_rx_mux);

            bool valid = false;
            if (began && cidx == expected_blk && clen > 0 && clen <= EBT_SNAP_BLOCK_SIZE) {
                uint8_t nchunks = (uint8_t)((clen + EBT_SNAP_CHUNK_DATA_SIZE - 1) / EBT_SNAP_CHUNK_DATA_SIZE);
                uint32_t expected_mask = (nchunks == 32) ? 0xFFFFFFFFu : ((1u << nchunks) - 1u);
                if ((mask & expected_mask) == expected_mask && ebt_crc16(local_blk, clen) == ccrc) {
                    valid = true;
                }
            }

            if (valid) {
                dec.feed(local_blk, clen);
                rle_bytes_rx += clen;
                expected_blk++;

                ebt_snap_cmd_msg_t ack = {};
                ack.cmd       = EBT_SNAP_CMD_BLOCK_ACK;
                ack.block_idx = cidx;
                send_snap_cmd(&ack);
            } else if (cidx < expected_blk) {
                // Повтор вже прийнятого блоку -> просто перепідтверджуємо ACK
                ebt_snap_cmd_msg_t ack = {};
                ack.cmd       = EBT_SNAP_CMD_BLOCK_ACK;
                ack.block_idx = cidx;
                send_snap_cmd(&ack);
            } else {
                retries++;
                ebt_snap_cmd_msg_t nack = {};
                nack.cmd       = EBT_SNAP_CMD_BLOCK_NACK;
                nack.block_idx = expected_blk;
                send_snap_cmd(&nack);
            }
        }

        if (got_end) {
            if (began && expected_blk == eblks) {
                ok = true;
            } else {
                if (err_buf && err_sz) snprintf(err_buf, err_sz, "Incomplete snap (%u/%u blocks)",
                                                (unsigned)expected_blk, (unsigned)eblks);
            }
            (void)erle;
            break;
        }
    }

    if (!ok) {
        ebt_snap_cmd_msg_t ab = {};
        ab.cmd = EBT_SNAP_CMD_ABORT;
        send_snap_cmd(&ab);
    }

    s_session_active = false;
    dashboard_tx_pause(false);
    can_drive_pause(false);

    int64_t t_can_done = esp_timer_get_time();

    if (!ok) {
        free(canvas);
        xSemaphoreGive(s_snap_mux);
        return false;
    }

    // Кодуємо RGB888 -> PNG через вбудований у ROM ESP32-S3 tdefl_compress (усі буфери в PSRAM)
    size_t png_len = 0;
    uint8_t *png_buf = encode_rgb888_to_png_psram(canvas, cur_w, cur_h, &png_len);
    free(canvas);

    int64_t t_png_done = esp_timer_get_time();
    xSemaphoreGive(s_snap_mux);

    if (!png_buf || png_len == 0) {
        if (png_buf) disp_snap_free_png(png_buf);
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "PNG encode failed");
        return false;
    }

    if (out_png) *out_png = png_buf;
    else disp_snap_free_png(png_buf);
    if (out_len) *out_len = png_len;

    if (stats) {
        stats->width     = cur_w;
        stats->height    = cur_h;
        stats->rle_bytes = rle_bytes_rx;
        stats->png_bytes = (uint32_t)png_len;
        stats->blocks    = expected_blk;
        stats->retries   = retries;
        stats->can_ms    = (uint32_t)((t_can_done - t_start) / 1000LL);
        stats->png_ms    = (uint32_t)((t_png_done - t_can_done) / 1000LL);
        stats->total_ms  = (uint32_t)((t_png_done - t_start) / 1000LL);
    }

    ESP_LOGI(TAG, "Captured %ux%u PNG: %u B (RLE %lu B, %u blks, %u retries) in %lu ms (CAN %lu + PNG %lu)",
             (unsigned)cur_w, (unsigned)cur_h, (unsigned)png_len,
             (unsigned long)rle_bytes_rx, (unsigned)expected_blk, (unsigned)retries,
             (unsigned long)((t_png_done - t_start) / 1000LL),
             (unsigned long)((t_can_done - t_start) / 1000LL),
             (unsigned long)((t_png_done - t_can_done) / 1000LL));
    return true;
}

bool disp_snap_save_sd(char *out_filename, size_t fn_sz, bool wake_ss,
                       DispSnapStats *stats, char *err_buf, size_t err_sz)
{
    if (!sd_mounted()) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "SD card not mounted");
        return false;
    }

    uint8_t *png = NULL;
    size_t png_len = 0;
    if (!disp_snap_capture_png(&png, &png_len, wake_ss, stats, err_buf, err_sz)) {
        return false;
    }

    char fname[40];
    RtcTime rt = {};
    if (rtc_get_cached(&rt) && rt.year >= 24 && rt.month >= 1 && rt.month <= 12) {
        rtc_add_minutes(&rt, EbikeData::instance().effectiveTzOffsetMin(rt));
        snprintf(fname, sizeof(fname), "snap_20%02u%02u%02u_%02u%02u%02u.png",
                 rt.year, rt.month, rt.date, rt.hour, rt.min, rt.sec);
    } else {
        snprintf(fname, sizeof(fname), "snap_%lu.png", (unsigned long)(esp_timer_get_time() / 1000000ULL));
    }

    char full_path[64];
    snprintf(full_path, sizeof(full_path), "/sdcard/%s", fname);

    FILE *f = fopen(full_path, "wb");
    if (!f) {
        disp_snap_free_png(png);
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Failed to open %s", full_path);
        return false;
    }
    size_t wr = fwrite(png, 1, png_len, f);
    fclose(f);
    disp_snap_free_png(png);

    if (wr != png_len) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Short SD write (%u/%u)", (unsigned)wr, (unsigned)png_len);
        return false;
    }

    if (out_filename && fn_sz) strlcpy(out_filename, fname, fn_sz);
    ESP_LOGI(TAG, "Saved screenshot to %s (%u bytes)", full_path, (unsigned)png_len);
    return true;
}

bool disp_snap_send_btn(uint8_t btn_id, uint8_t btn_event, char *err_buf, size_t err_sz)
{
    if (!disp_snap_is_safe_stationary(err_buf, err_sz)) return false;
    ebt_snap_cmd_msg_t m = {};
    m.cmd = EBT_SNAP_CMD_REMOTE_BTN;
    m.a   = btn_id;
    m.b   = btn_event;
    send_snap_cmd(&m);
    return true;
}

bool disp_snap_send_cmd(const char *cmd, char *err_buf, size_t err_sz)
{
    if (!cmd || !*cmd) {
        if (err_buf && err_sz) snprintf(err_buf, err_sz, "Empty command");
        return false;
    }
    if (!disp_snap_is_safe_stationary(err_buf, err_sz)) return false;

    size_t len = strlen(cmd);
    if (len > 63) len = 63;

    size_t off = 0;
    while (off < len) {
        ebt_snap_cmd_msg_t m = {};
        m.cmd = EBT_SNAP_CMD_REMOTE_CMD;
        uint8_t flags = 0;
        if (off == 0) flags |= EBT_SNAP_RCMD_FIRST;
        size_t chunk = len - off;
        if (chunk > 6) chunk = 6;
        if (off + chunk >= len) flags |= EBT_SNAP_RCMD_LAST;
        m.a = flags;
        memcpy(m.text, cmd + off, chunk);
        send_snap_cmd(&m);
        off += chunk;
        if (off < len) vTaskDelay(pdMS_TO_TICKS(2));
    }
    return true;
}
