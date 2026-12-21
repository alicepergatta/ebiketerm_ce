#include "vesc_id.h"
#include "config.h"
#include "can_link.h"     // vesc_online()
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/twai.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <string.h>
#include <stdio.h>
#include <math.h>         // ldexpf

static const char *TAG = "VESCID";

#define CAN_PACKET_PROCESS_SHORT_BUFFER 8
#define COMM_FW_VERSION                 0
#define COMM_GET_MCCONF                 14

#define VESC_NVS_NS   "storage"
#define KEY_VESC_ID   "vesc_id"      // прив'язана особа
#define KEY_VESC_LIM  "vesc_lim"     // прив'язані ліміти (mcconf)

// Відома розкладка mcconf для різних версій VESC FW:
#define VESC_MCCONF_SIG_602  0x2E43A161u  // FW 6.02 (напр. Flipsky 75100 v2)
#define VESC_MCCONF_SIG_605  0x3F829CF7u  // FW 6.05 (напр. Spintend Ubox Single)
#define VESC_MCCONF_SIG      VESC_MCCONF_SIG_602

static vesc_id_t     s_id        = {};   // жива особа (зчитана зараз)
static vesc_id_t     s_stored    = {};   // прив'язана особа (NVS)
static vesc_mcconf_t s_mc_live   = {};   // живі ліміти (останній розбір)
static vesc_mcconf_t s_mc_stored = {};   // прив'язані ліміти (NVS)

static uint8_t       s_buf[1024];        // буфер збирання багатокадрової відповіді
static uint8_t       s_mcconf_raw[1024]; // окремий знімок mcconf (вкл. CRC bad / unknown sig для діагностики)
static volatile int  s_mcconf_len = 0;   // >0 = mcconf отримано цілим (CRC ok)
static volatile int  s_mcconf_last_len = 0;
static volatile uint16_t s_mcconf_last_crc_rx = 0;
static volatile uint16_t s_mcconf_last_crc_calc = 0;
static uint8_t       s_fw_raw[96];       // останній COMM_FW_VERSION пакет
static volatile int  s_fw_raw_len = 0;
static volatile bool s_mcconf_bad = false;
static volatile bool s_do_bind    = false; // запит Bind із кнопки/команди
static volatile uint32_t s_bind_seq = 0;   // лічильник завершених операцій do_bind()
static vesc_bind_report_t s_report = {};
static volatile uint8_t  s_unknown_cmd = 0;
static volatile uint16_t s_unknown_len = 0;

typedef struct {
    float current;
    float duty_start;
    volatile bool requested;
} vesc_fw_req_t;
static vesc_fw_req_t s_fw_req = {};

void vesc_request_field_weakening(float current, float duty_start) {
    s_fw_req.current = current;
    s_fw_req.duty_start = duty_start;
    s_fw_req.requested = true;
}

const vesc_id_t     *vesc_id_get(void)     { return &s_id; }
const vesc_mcconf_t *vesc_mcconf_get(void) { return &s_mc_stored; }  // ліміти для логіки режимів
const vesc_mcconf_t *vesc_mcconf_get_live(void) { return &s_mc_live; }
bool vesc_fw_is_active(void) { return s_mc_live.valid && (s_mc_live.fw_current_max > 0.0f); }

#define COMM_SET_MCCONF 13

static void buffer_append_f32_auto(uint8_t *buffer, float number, int *index) {
    int e = 0;
    float sig = frexpf(number, &e);
    float sig_abs = fabsf(sig);
    uint32_t sig_i = 0;
    if (sig_abs >= 0.5f) {
        sig_i = (uint32_t)((sig_abs - 0.5f) * 2.0f * 8388608.0f);
        e += 126;
    }
    uint32_t res = ((e & 0xFF) << 23) | (sig_i & 0x7FFFFF);
    if (sig < 0.0f) {
        res |= 1U << 31;
    }
    buffer[(*index)++] = (uint8_t)(res >> 24);
    buffer[(*index)++] = (uint8_t)(res >> 16);
    buffer[(*index)++] = (uint8_t)(res >> 8);
    buffer[(*index)++] = (uint8_t)res;
}

static void buffer_append_f16(uint8_t *buffer, float number, float scale, int *index) {
    int16_t v = (int16_t)roundf(number * scale);
    buffer[(*index)++] = (uint8_t)(v >> 8);
    buffer[(*index)++] = (uint8_t)(v & 0xFF);
}

static uint16_t vesc_crc16(const uint8_t *buf, int len);

static bool vesc_send_buffer(const uint8_t *data, int len) {
    int off = 0;
    while (off < len) {
        twai_message_t m = {};
        m.extd = 1;
        if (off <= 255) {
            m.identifier = VESC_NODE_ID | (CAN_PACKET_FILL_RX_BUFFER << 8);
            int chunk = len - off;
            if (chunk > 7) chunk = 7;
            m.data_length_code = chunk + 1;
            m.data[0] = (uint8_t)off;
            memcpy(m.data + 1, data + off, chunk);
            off += chunk;
        } else {
            m.identifier = VESC_NODE_ID | (CAN_PACKET_FILL_RX_BUFFER_LONG << 8);
            int chunk = len - off;
            if (chunk > 6) chunk = 6;
            m.data_length_code = chunk + 2;
            m.data[0] = (uint8_t)(off >> 8);
            m.data[1] = (uint8_t)(off & 0xFF);
            memcpy(m.data + 2, data + off, chunk);
            off += chunk;
        }
        esp_err_t err = ESP_FAIL;
        for (int r = 0; r < 3; r++) {
            err = twai_transmit(&m, pdMS_TO_TICKS(15));
            if (err == ESP_OK) break;
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "vesc_send_buffer: помилка передачі кадру off=%d", off);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(3));
    }
    // PROCESS_RX_BUFFER
    uint16_t crc = vesc_crc16(data, len);
    twai_message_t m = {};
    m.extd = 1;
    m.identifier = VESC_NODE_ID | (CAN_PACKET_PROCESS_RX_BUFFER << 8);
    m.data_length_code = 6;
    m.data[0] = VESC_OWN_CAN_ID;
    m.data[1] = 0;
    m.data[2] = (uint8_t)(len >> 8);
    m.data[3] = (uint8_t)(len & 0xFF);
    m.data[4] = (uint8_t)(crc >> 8);
    m.data[5] = (uint8_t)(crc & 0xFF);
    esp_err_t err = twai_transmit(&m, pdMS_TO_TICKS(25));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "vesc_send_buffer: помилка передачі PROCESS_RX_BUFFER");
        return false;
    }
    return true;
}

bool vesc_set_field_weakening(float current, float duty_start) {
    if (!s_mc_live.valid || s_mcconf_len <= 0) {
        ESP_LOGW(TAG, "vesc_set_field_weakening: live mcconf не готовий");
        return false;
    }

    // Економія EEPROM VESC: не пишемо, якщо значення вже збігаються
    if (fabsf(s_mc_live.fw_current_max - current) < 0.1f &&
        fabsf(s_mc_live.fw_duty_start - duty_start) < 0.01f) {
        ESP_LOGI(TAG, "FW вже у стані %.1f A @ %.2f (пропускаємо запис EEPROM)", current, duty_start);
        return true;
    }

    int off_curr = -1, off_duty = -1;
    if (s_mc_live.signature == VESC_MCCONF_SIG_602) {
        off_curr = 304;
        off_duty = 308;
    } else if (s_mc_live.signature == VESC_MCCONF_SIG_605) {
        off_curr = 306;
        off_duty = 310;
    } else {
        ESP_LOGE(TAG, "vesc_set_field_weakening: невідома signature 0x%08X", (unsigned)s_mc_live.signature);
        return false;
    }

    if (s_mcconf_len < 1 + off_duty + 2) {
        ESP_LOGE(TAG, "vesc_set_field_weakening: mcconf len %d занадто малий", s_mcconf_len);
        return false;
    }

    static uint8_t s_tx_buf[1024];
    memcpy(s_tx_buf, s_mcconf_raw, s_mcconf_len);
    s_tx_buf[0] = COMM_SET_MCCONF;

    int idx_c = 1 + off_curr;
    buffer_append_f32_auto(s_tx_buf, current, &idx_c);

    int idx_d = 1 + off_duty;
    buffer_append_f16(s_tx_buf, duty_start, 10000.0f, &idx_d);

    ESP_LOGI(TAG, "Запис FW у VESC: %.1f A @ %.2f duty (off_curr=%d, len=%d)...",
             current, duty_start, off_curr, s_mcconf_len);

    if (vesc_send_buffer(s_tx_buf, s_mcconf_len)) {
        s_mc_live.fw_current_max = current;
        s_mc_live.fw_duty_start = duty_start;
        // Оновлюємо виділений знімок s_mcconf_raw, щоб наступні зміни базувалися на актуальних даних
        memcpy(s_mcconf_raw + 1 + off_curr, s_tx_buf + 1 + off_curr, 4);
        memcpy(s_mcconf_raw + 1 + off_duty, s_tx_buf + 1 + off_duty, 2);
        ESP_LOGI(TAG, "FW успішно передано до VESC: %.1f A @ %.2f duty", current, duty_start);
        return true;
    } else {
        ESP_LOGE(TAG, "Помилка передачі FW конфігурації у VESC!");
        return false;
    }
}

// ── Декодери VESC-формату ─────────────────────────────────────────────────────
static uint32_t buf_get_u32(const uint8_t *b, int *i) {
    uint32_t r = ((uint32_t)b[*i] << 24) | ((uint32_t)b[*i+1] << 16) |
                 ((uint32_t)b[*i+2] << 8) |  (uint32_t)b[*i+3];
    *i += 4;
    return r;
}
// VESC "float32_auto" — кастомне пакування, НЕ стандартний IEEE.
static float buf_get_f32_auto(const uint8_t *b, int *i) {
    uint32_t res = buf_get_u32(b, i);
    int e = (res >> 23) & 0xFF;
    uint32_t sig_i = res & 0x7FFFFF;
    bool neg = res & (1u << 31);
    float sig = 0.0f;
    // ВАЖЛИВО: e != 0 обов'язково перевіряти, бо точні ступені двійки (1, 2, 4, 8, 16, 32, 64, 128) мають sig_i == 0!
    if (sig_i != 0 || e != 0) { sig = (float)sig_i / (8388608.0f * 2.0f) + 0.5f; e -= 126; }
    if (neg) sig = -sig;
    return ldexpf(sig, e);
}
// VESC float16: signed int16 (big-endian) / scale.
static float buf_get_f16(const uint8_t *b, float scale, int *i) {
    int16_t v = (int16_t)(((uint16_t)b[*i] << 8) | b[*i + 1]);
    *i += 2;
    return (float)v / scale;
}
// VESC CRC16 (CCITT/XMODEM, poly 0x1021, init 0).
static uint16_t vesc_crc16(const uint8_t *buf, int len) {
    uint16_t crc = 0;
    for (int i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i] << 8;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}
static void uuid_str(const uint8_t *u, char *out, int outsz) {
    out[0] = 0;
    for (int i = 0; i < 12 && i*3 + 3 < outsz; i++) sprintf(out + i*3, "%02X ", u[i]);
}

// ── Запити ────────────────────────────────────────────────────────────────────
static void vesc_short_cmd(uint8_t comm_id) {
    twai_message_t m = {};
    m.extd             = 1;
    m.identifier       = VESC_NODE_ID | (CAN_PACKET_PROCESS_SHORT_BUFFER << 8);
    m.data_length_code = 3;
    m.data[0]          = VESC_OWN_CAN_ID;
    m.data[1]          = 0;
    m.data[2]          = comm_id;
    twai_transmit(&m, pdMS_TO_TICKS(20));
}
void vesc_id_request(void)     { vesc_short_cmd(COMM_FW_VERSION); }
void vesc_mcconf_request(void) { vesc_short_cmd(COMM_GET_MCCONF); }

// ── Розбір FW_VERSION ─────────────────────────────────────────────────────────
static void vesc_id_parse(const uint8_t *b, int len) {
    if (len < 3 || b[0] != COMM_FW_VERSION) return;
    int ind = 1;
    uint8_t major = b[ind++];
    uint8_t minor = b[ind++];
    char hw[32] = {0};
    int hi = 0;
    while (ind < len && b[ind] != 0 && hi < (int)sizeof(hw) - 1) hw[hi++] = (char)b[ind++];
    hw[hi] = 0;
    if (ind < len && b[ind] == 0) ind++;
    uint8_t uuid[12] = {0};
    if (ind + 12 <= len) memcpy(uuid, b + ind, 12);

    s_id.valid = true; s_id.fw_major = major; s_id.fw_minor = minor;
    memcpy(s_id.hw_name, hw, sizeof(s_id.hw_name));
    memcpy(s_id.uuid, uuid, 12);
    char us[40]; uuid_str(uuid, us, sizeof(us));
    ESP_LOGI(TAG, "VESC FW %d.%02d  hw=%s  UUID=%s", major, minor, hw, us);

    
}

// ── Лог зведення лімітів ──────────────────────────────────────────────────────
static void vesc_mcconf_log(const vesc_mcconf_t *m) {
    ESP_LOGI(TAG, "--- mcconf limits ---");
    ESP_LOGI(TAG, "motor:  max=%.1f A  min(brake)=%.1f A  abs=%.1f A",
             m->current_max, m->current_min, m->abs_current_max);
    ESP_LOGI(TAG, "batt:   max=%.1f A  min(regen)=%.1f A", m->in_current_max, m->in_current_min);
    ESP_LOGI(TAG, "ERPM:   max=%.0f  min(rev)=%.0f  start=%.2f",
             m->max_erpm, m->min_erpm, m->erpm_start);
    ESP_LOGI(TAG, "watt:   max=%.0f W  min=%.0f W", m->watt_max, m->watt_min);
    ESP_LOGI(TAG, "duty:   max=%.3f", m->max_duty);
    ESP_LOGI(TAG, "FW:     current_max=%.1f A  duty_start=%.2f", m->fw_current_max, m->fw_duty_start);
    ESP_LOGI(TAG, "vin:    %.0f..%.0f V  cut %.0f..%.0f V",
             m->min_vin, m->max_vin, m->batt_cut_end, m->batt_cut_start);
}

const vesc_bind_report_t *vesc_id_get_report(void) { return &s_report; }

const char *vesc_bind_status_str(vesc_bind_status_t st) {
    switch (st) {
        case VESC_BIND_NONE:           return "NONE";
        case VESC_BIND_OK:             return "OK";
        case VESC_BIND_OFFLINE:        return "VESC_OFFLINE";
        case VESC_BIND_NO_FW_RESP:     return "NO_FW_RESPONSE";
        case VESC_BIND_MCCONF_TIMEOUT: return "MCCONF_TIMEOUT";
        case VESC_BIND_MCCONF_CRC:     return "MCCONF_CRC_MISMATCH";
        case VESC_BIND_UNKNOWN_SIG:    return "UNKNOWN_SIGNATURE";
        case VESC_BIND_NVS_FAIL:       return "NVS_ERROR";
        default:                       return "UNKNOWN";
    }
}

int vesc_id_get_mcconf_raw(const uint8_t **out_buf) {
    if (out_buf) *out_buf = s_mcconf_raw;
    return s_mcconf_last_len;
}

int vesc_id_get_fw_raw(const uint8_t **out_buf) {
    if (out_buf) *out_buf = s_fw_raw;
    return s_fw_raw_len;
}

// Повний hex — для перерозбору, якщо колись signature стане невідомою.
static void vesc_mcconf_hexdump(const uint8_t *b, int len) {
    for (int r = 0; r < len; r += 16) {
        char line[64]; int p = 0;
        for (int c = 0; c < 16 && r + c < len; c++)
            p += sprintf(line + p, "%02X ", b[r + c]);
        ESP_LOGI(TAG, "hex @%3d: %s", r, line);
    }
}

// Зручна обгортка для дампу поточного отриманого mcconf буфера
void vesc_dump_current_mcconf(void) {
    if (s_mcconf_last_len > 1) {
        ESP_LOGI(TAG, "--- Друкую весь mcconf hexdump (len=%d) ---", s_mcconf_last_len - 1);
        vesc_mcconf_hexdump(s_mcconf_raw + 1, s_mcconf_last_len - 1);
    } else {
        ESP_LOGW(TAG, "mcconf буфер порожній або ще не завантажений!");
    }
}

// ── Розбір mcconf у s_mc_live (підтримка FW 6.02 та FW 6.05) ─────────────────
static void vesc_mcconf_parse(const uint8_t *b, int len) {
    if (len < 80) { ESP_LOGW(TAG, "mcconf закороткий (%d)", len); return; }
    int sind = 0;
    uint32_t sig = buf_get_u32(b, &sind);

    vesc_mcconf_t m = {};
    m.signature = sig;

    if (sig == VESC_MCCONF_SIG_602) {
        // ── FW 6.02 (Flipsky 75100 v2 тощо, sig 0x2E43A161) ─────────────────
        int ind = 8;                                        // після sig(4) + 4 mode-байти
        m.current_max     = buf_get_f32_auto(b, &ind);      // l_current_max
        m.current_min     = buf_get_f32_auto(b, &ind);      // l_current_min
        m.in_current_max  = buf_get_f32_auto(b, &ind);      // l_in_current_max
        m.in_current_min  = buf_get_f32_auto(b, &ind);      // l_in_current_min
        m.abs_current_max = buf_get_f32_auto(b, &ind);      // l_abs_current_max (@24)
        m.min_erpm        = buf_get_f32_auto(b, &ind);      // l_min_erpm (@28)
        m.max_erpm        = buf_get_f32_auto(b, &ind);      // l_max_erpm (@32)
        m.erpm_start      = buf_get_f16(b, 10000.0f, &ind); // l_erpm_start (f16, @36)
        buf_get_f32_auto(b, &ind);                          // l_max_erpm_fbrake (пропуск, @38)
        buf_get_f32_auto(b, &ind);                          // l_max_erpm_fbrake_cc (пропуск, @42)
        m.min_vin         = buf_get_f32_auto(b, &ind);      // l_min_vin (f32auto, @46)
        m.max_vin         = buf_get_f32_auto(b, &ind);      // l_max_vin (f32auto, @50)
        m.batt_cut_start  = buf_get_f32_auto(b, &ind);      // l_battery_cut_start (f32auto, @54)
        m.batt_cut_end    = buf_get_f32_auto(b, &ind);      // l_battery_cut_end (f32auto, @58)
        ind += 1;                                           // bool l_slow_abs_current (@62)
        ind += 2 * 5;                                       // 5xf16: temp fet/motor start/end + accel_dec (@63..@72)
        buf_get_f16(b, 10000.0f, &ind);                     // l_min_duty (пропуск, @73)
        m.max_duty        = buf_get_f16(b, 10000.0f, &ind); // l_max_duty (f16, @75)
        m.watt_max        = buf_get_f32_auto(b, &ind);      // l_watt_max (@77)
        m.watt_min        = buf_get_f32_auto(b, &ind);      // l_watt_min (@81)

        // foc_fw_* — глибоко в секції FOC:
        //   @304 foc_fw_current_max (f32auto), @308 foc_fw_duty_start (f16/10000).
        if (len >= 310) {
            int fi = 304;
            m.fw_current_max = buf_get_f32_auto(b, &fi);
            m.fw_duty_start  = buf_get_f16(b, 10000.0f, &fi);
        }
        m.valid = true;

    } else if (sig == VESC_MCCONF_SIG_605) {
        // ── FW 6.05 (Spintend Ubox Single тощо, sig 0x3F829CF7) ─────────────
        int ind = 8;                                        // після sig(4) + 4 mode-байти
        m.current_max     = buf_get_f32_auto(b, &ind);      // l_current_max (@8)
        m.current_min     = buf_get_f32_auto(b, &ind);      // l_current_min (@12)
        m.in_current_max  = buf_get_f32_auto(b, &ind);      // l_in_current_max (@16)
        m.in_current_min  = buf_get_f32_auto(b, &ind);      // l_in_current_min (@20)
        ind += 4;                                           // пропуск l_in_current_map_start/filter (2x f16, @24..@27)
        m.abs_current_max = buf_get_f32_auto(b, &ind);      // l_abs_current_max (@28)
        m.min_erpm        = buf_get_f32_auto(b, &ind);      // l_min_erpm (@32)
        m.max_erpm        = buf_get_f32_auto(b, &ind);      // l_max_erpm (@36)
        m.erpm_start      = buf_get_f16(b, 10000.0f, &ind); // l_erpm_start (f16, @40)
        buf_get_f32_auto(b, &ind);                          // l_max_erpm_fbrake (пропуск, @42)
        buf_get_f32_auto(b, &ind);                          // l_max_erpm_fbrake_cc (пропуск, @46)
        m.min_vin         = buf_get_f16(b, 10.0f, &ind);    // l_min_vin (f16 scale 10, @50)
        m.max_vin         = buf_get_f16(b, 10.0f, &ind);    // l_max_vin (f16 scale 10, @52)
        m.batt_cut_start  = buf_get_f16(b, 10.0f, &ind);    // l_battery_cut_start (f16 scale 10, @54)
        m.batt_cut_end    = buf_get_f16(b, 10.0f, &ind);    // l_battery_cut_end (f16 scale 10, @56)
        ind += 4;                                           // пропуск l_battery_regen_cut_start/end (2x f16 scale 10, @58..@61)
        ind += 1;                                           // bool l_slow_abs_current (@62)
        ind += 4;                                           // 4x u8: temp fet/motor start/end (@63..@66)
        ind += 2;                                           // f16: l_temp_accel_dec (@67..@68)
        buf_get_f16(b, 10000.0f, &ind);                     // l_min_duty (пропуск, @69..@70)
        m.max_duty        = buf_get_f16(b, 10000.0f, &ind); // l_max_duty (f16, @71..@72)
        m.watt_max        = buf_get_f32_auto(b, &ind);      // l_watt_max (@73..@76)
        m.watt_min        = buf_get_f32_auto(b, &ind);      // l_watt_min (@77..@80)

        // foc_fw_* у 6.05: зсув @306 для foc_fw_current_max, @310 для foc_fw_duty_start
        if (len >= 312) {
            int fi = 306;
            m.fw_current_max = buf_get_f32_auto(b, &fi);    // @306
            m.fw_duty_start  = buf_get_f16(b, 10000.0f, &fi); // @310
        }
        m.valid = true;

    } else {
        m.valid = false;
        s_mc_live.valid = false;
        s_mc_live.signature = sig;
        ESP_LOGW(TAG, "mcconf signature 0x%08X НЕВІДОМА (очік. 6.02=0x%08X / 6.05=0x%08X) — значенням не довіряю.",
                 (unsigned)sig, (unsigned)VESC_MCCONF_SIG_602, (unsigned)VESC_MCCONF_SIG_605);
        ESP_LOGW(TAG, "Друкую hex для перерозбору під нову прошивку:");
        vesc_mcconf_hexdump(b, len);
        return;
    }

    s_mc_live = m;
    vesc_mcconf_log(&m);
}

// ── Збір багатокадрової відповіді + диспетчер за command-id ───────────────────
void vesc_id_rx_frame(uint8_t packet, const uint8_t *d, int len) {
    if (packet == CAN_PACKET_FILL_RX_BUFFER) {
        if (len < 1) return;
        int off = d[0];
        for (int i = 1; i < len; i++)
            if (off + i - 1 < (int)sizeof(s_buf)) s_buf[off + i - 1] = d[i];
    } else if (packet == CAN_PACKET_FILL_RX_BUFFER_LONG) {
        if (len < 2) return;
        int off = (d[0] << 8) | d[1];
        for (int i = 2; i < len; i++)
            if (off + i - 2 < (int)sizeof(s_buf)) s_buf[off + i - 2] = d[i];
    } else if (packet == CAN_PACKET_PROCESS_RX_BUFFER) {
        if (len < 6) return;
        int rxlen = (d[2] << 8) | d[3];
        if (rxlen <= 0 || rxlen > (int)sizeof(s_buf)) return;
        switch (s_buf[0]) {                       // перший байт = command-id
            case COMM_FW_VERSION: {
                int cpy = (rxlen < (int)sizeof(s_fw_raw)) ? rxlen : (int)sizeof(s_fw_raw);
                memcpy(s_fw_raw, s_buf, cpy);
                s_fw_raw_len = cpy;
                vesc_id_parse(s_buf, rxlen);
                break;
            }
            case COMM_GET_MCCONF: {
                uint16_t crc_rx   = (d[4] << 8) | d[5];
                uint16_t crc_calc = vesc_crc16(s_buf, rxlen);
                // Завжди зберігаємо останній пакет (навіть при CRC mismatch) для діагностичного HEX-дампу
                memcpy(s_mcconf_raw, s_buf, rxlen);
                s_mcconf_last_len      = rxlen;
                s_mcconf_last_crc_rx   = crc_rx;
                s_mcconf_last_crc_calc = crc_calc;
                if (crc_rx == crc_calc) {
                    s_mcconf_len = rxlen;
                } else {
                    s_mcconf_bad = true;    // буде ретрай
                }
                break;
            }
            default:
                s_unknown_cmd = s_buf[0];
                s_unknown_len = (uint16_t)rxlen;
                ESP_LOGW(TAG, "невідома відповідь cmd=%u len=%d", s_buf[0], rxlen);
        }
    }
}

// ── NVS ───────────────────────────────────────────────────────────────────────
bool vesc_id_load_stored(void) {
    nvs_handle_t h;
    if (nvs_open(VESC_NVS_NS, NVS_READONLY, &h) != ESP_OK) { s_stored.valid = false; return false; }
    size_t sz = sizeof(s_stored);
    esp_err_t err = nvs_get_blob(h, KEY_VESC_ID, &s_stored, &sz);
    nvs_close(h);
    if (err == ESP_OK && sz == sizeof(s_stored)) { s_stored.valid = true; return true; }
    s_stored.valid = false;
    return false;
}
static bool vesc_mcconf_load_stored(void) {
    nvs_handle_t h;
    if (nvs_open(VESC_NVS_NS, NVS_READONLY, &h) != ESP_OK) { s_mc_stored.valid = false; return false; }
    size_t sz = sizeof(s_mc_stored);
    esp_err_t err = nvs_get_blob(h, KEY_VESC_LIM, &s_mc_stored, &sz);
    nvs_close(h);
    if (err == ESP_OK && sz == sizeof(s_mc_stored)) { s_mc_stored.valid = true; return true; }
    s_mc_stored.valid = false;
    return false;
}

void vesc_id_check(void) {
    if (!s_id.valid) return;
    if (!s_stored.valid) { ESP_LOGW(TAG, "VESC не прив'язаний — виконай Bind VESC"); return; }
    bool match = (s_id.fw_major == s_stored.fw_major) &&
                 (s_id.fw_minor == s_stored.fw_minor) &&
                 (memcmp(s_id.uuid, s_stored.uuid, 12) == 0);
    if (match) ESP_LOGI(TAG, "VESC збігається з прив'язаним — OK"); 
    else       ESP_LOGW(TAG, "можливо інший контролер — варто ініціалізувати (Bind VESC)");
}

// ── Bind: зняти особу + mcconf і зберегти разом (раз на контролер) ─────────────
// Запит mcconf із ретраями за CRC; повертає true якщо зібрано цілим.
static bool mcconf_fetch(int *out_attempts) {
    s_mcconf_len = 0;
    s_mcconf_bad = false;
    int att = 0;
    for (int attempt = 0; attempt < 6 && s_mcconf_len == 0; attempt++) {
        att = attempt + 1;
        s_mcconf_bad = false;
        vesc_mcconf_request();
        for (int w = 0; w < 30 && s_mcconf_len == 0 && !s_mcconf_bad; w++)
            vTaskDelay(pdMS_TO_TICKS(50));
        if (s_mcconf_bad) ESP_LOGW(TAG, "mcconf CRC не зійшовся — повтор #%d", att);
    }
    if (out_attempts) *out_attempts = att;
    if (s_mcconf_len > 0) {
        s_mc_live.valid = false;
        vesc_mcconf_parse(s_mcconf_raw + 1, s_mcconf_len - 1);
        return true;
    }
    ESP_LOGW(TAG, "mcconf не отримано цілим");
    return false;
}

static void do_bind(void) {
    vesc_bind_report_t rep = {};
    rep.ts_ms      = (uint32_t)(esp_timer_get_time() / 1000);
    rep.can_online = vesc_online();
    s_unknown_cmd  = 0;
    s_unknown_len  = 0;

    if (!rep.can_online) {
        // Все одно зробимо 1 швидку спробу FW — раптом heartbeat просто не встиг оновитись
        s_id.valid = false;
    }

    int fw_att = 0;
    for (int retry = 0; retry < 4 && !s_id.valid; retry++) {
        fw_att = retry + 1;
        vesc_id_request();
        for (int w = 0; w < 10 && !s_id.valid; w++) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    rep.attempts_fw = (uint8_t)fw_att;
    rep.fw_ok       = s_id.valid;
    rep.unknown_cmd = s_unknown_cmd;
    rep.unknown_len = s_unknown_len;

    if (!s_id.valid) {
        rep.status = rep.can_online ? VESC_BIND_NO_FW_RESP : VESC_BIND_OFFLINE;
        s_report = rep;
        s_bind_seq++;
        ESP_LOGW(TAG, "Bind: %s (online=%d, attempts=%d)",
                 vesc_bind_status_str(rep.status), (int)rep.can_online, fw_att);
        return;
    }

    rep.can_online = true; // раз відповів на FW, CAN живий
    int mc_att = 0;
    s_mcconf_last_len = 0;
    s_mcconf_last_crc_rx = 0;
    s_mcconf_last_crc_calc = 0;
    bool got = mcconf_fetch(&mc_att);
    rep.attempts_mc = (uint8_t)mc_att;
    rep.mcconf_rx   = (s_mcconf_last_len > 0);
    rep.rx_len      = (uint16_t)s_mcconf_last_len;
    rep.crc_rx      = s_mcconf_last_crc_rx;
    rep.crc_calc    = s_mcconf_last_crc_calc;
    rep.crc_ok      = got;
    rep.sig         = s_mc_live.signature;
    rep.sig_ok      = (got && s_mc_live.valid);
    rep.unknown_cmd = s_unknown_cmd;
    rep.unknown_len = s_unknown_len;

    nvs_handle_t h;
    if (nvs_open(VESC_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        rep.status = VESC_BIND_NVS_FAIL;
        s_report = rep;
        s_bind_seq++;
        ESP_LOGW(TAG, "Bind: NVS open fail");
        return;
    }
    s_stored = s_id; s_stored.valid = true;
    if (nvs_set_blob(h, KEY_VESC_ID, &s_stored, sizeof(s_stored)) == ESP_OK) {
        rep.nvs_saved_id = true;
    }
    bool lim_ok = (got && s_mc_live.valid);
    if (lim_ok) {
        s_mc_stored = s_mc_live;
        if (nvs_set_blob(h, KEY_VESC_LIM, &s_mc_stored, sizeof(s_mc_stored)) == ESP_OK) {
            rep.nvs_saved_lim = true;
        }
    }
    nvs_commit(h); nvs_close(h);

    if (!rep.nvs_saved_id) {
        rep.status = VESC_BIND_NVS_FAIL;
    } else if (lim_ok) {
        rep.status = VESC_BIND_OK;
    } else if (got && !s_mc_live.valid) {
        rep.status = VESC_BIND_UNKNOWN_SIG;
    } else if (rep.mcconf_rx && !got) {
        rep.status = VESC_BIND_MCCONF_CRC;
    } else {
        rep.status = VESC_BIND_MCCONF_TIMEOUT;
    }
    s_report = rep;
    s_bind_seq++;

    char us[40]; uuid_str(s_stored.uuid, us, sizeof(us));
    ESP_LOGI(TAG, "Прив'язано VESC: FW %d.%02d hw=%s UUID=%s | status=%s",
             s_stored.fw_major, s_stored.fw_minor, s_stored.hw_name, us,
             vesc_bind_status_str(rep.status));
    if (lim_ok) { ESP_LOGI(TAG, "Bind OK: особу + ліміти збережено."); vesc_mcconf_log(&s_mc_stored); }
    else        ESP_LOGW(TAG, "Bind: особу збережено; ЛІМІТИ не оновлено (%s, sig=0x%08X, len=%u).",
                         vesc_bind_status_str(rep.status), (unsigned)rep.sig, (unsigned)rep.rx_len);
}

const vesc_id_t *vesc_id_get_stored(void) { return &s_stored; }

void vesc_id_bind(void) { s_do_bind = true; }   // безпечно з будь-якого контексту

bool vesc_id_bind_sync(uint32_t timeout_ms) {
    uint32_t target = s_bind_seq + 1;
    s_do_bind = true;
    uint32_t elapsed = 0;
    while (s_bind_seq < target && elapsed < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
        elapsed += 50;
    }
    return (s_bind_seq >= target && s_report.status == VESC_BIND_OK);
}

// ── Задача: на старті зчитати/звірити особу + підвантажити ліміти; далі — Bind ─
static void vesc_id_task(void *arg) {
    vesc_id_load_stored();
    vesc_mcconf_load_stored();
    
    int tries = 0;
    while (!s_id.valid && tries < 30) {
        tries++;
        if (vesc_online()) { 
            vesc_id_request(); 
            // Також можна одразу смикнути запит mcconf на старті, якщо треба
            vTaskDelay(pdMS_TO_TICKS(100));
            if (mcconf_fetch(NULL)) {
                //ESP_LOGI(TAG, "=== ДАМП MCCONF ПРИ СТАРТІ КОНТРОЛЕРА ===");
                //vesc_dump_current_mcconf(); //додала дамп MCCONF при старті для дебагу, прибрати при необхідності
            }
            break; 
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    if (s_id.valid) vesc_id_check();
    else ESP_LOGW(TAG, "FW-версію VESC не отримано (перевір VESC_OWN_CAN_ID / send-флаг)");

    if (s_mc_stored.valid) { ESP_LOGI(TAG, "Збережені ліміти VESC (з NVS):"); vesc_mcconf_log(&s_mc_stored); }
    else                    ESP_LOGW(TAG, "Ліміти VESC ще не зняті — зроби Bind VESC");

    for (;;) {                                   // персистентно: обробка Bind та FW на вимогу
        if (s_do_bind) { s_do_bind = false; do_bind(); }
        if (s_fw_req.requested) {
            s_fw_req.requested = false;
            vesc_set_field_weakening(s_fw_req.current, s_fw_req.duty_start);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void vesc_id_start(void) { xTaskCreatePinnedToCore(vesc_id_task, "vesc_id", 5120, NULL, 5, NULL, 0); }   // CORE 0
