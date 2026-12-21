#pragma once
#include <stdint.h>
#include <stdbool.h>

// ─────────────────────────────────────────────────────────────────────────────
// vesc_id — «особа» VESC (FW-версія + UUID) через COMM_FW_VERSION по CAN.
// Відповідь приходить багатокадрово (FILL_RX_BUFFER + PROCESS_RX_BUFFER), тож
// rx_task має годувати ці кадри сюди через vesc_id_rx_frame().
// Прив'язка (Bind) зберігає поточну особу в NVS; на старті жива звіряється зі збереженою.
// ─────────────────────────────────────────────────────────────────────────────

#define CAN_PACKET_FILL_RX_BUFFER       5
#define CAN_PACKET_FILL_RX_BUFFER_LONG  6
#define CAN_PACKET_PROCESS_RX_BUFFER    7

typedef struct {
    bool    valid;        // чи отримано/збережено
    uint8_t fw_major;     // напр. 6
    uint8_t fw_minor;     // напр. 2  (тобто 6.02)
    char    hw_name[32];  // напр. "75_100_V2"
    uint8_t uuid[12];     // унікальний ID контролера
} vesc_id_t;

typedef struct {
    bool    valid;          // signature збігся з очікуваним
    uint32_t signature;
    float   current_max, current_min;       // мотор: тяга / гальмо(−)
    float   in_current_max, in_current_min; // батарея: розряд / рекуперація(−)
    float   abs_current_max;
    float   min_erpm, max_erpm;             // реверс(−) / макс
    float   erpm_start;                     // частка (0..1)
    float   min_vin, max_vin;
    float   batt_cut_start, batt_cut_end;
    float   max_duty;
    float   watt_max, watt_min;             // потужність: тяга / гальмо(−)
    float   fw_current_max, fw_duty_start;  // ослаблення поля (FOC)
} vesc_mcconf_t;

typedef enum {
    VESC_BIND_NONE = 0,
    VESC_BIND_OK,             // особа + mcconf розібрані й збережені в NVS
    VESC_BIND_OFFLINE,        // VESC не шле CAN heartbeat
    VESC_BIND_NO_FW_RESP,     // немає відповіді на COMM_FW_VERSION
    VESC_BIND_MCCONF_TIMEOUT, // FW отримано, але COMM_GET_MCCONF не прийшов
    VESC_BIND_MCCONF_CRC,     // COMM_GET_MCCONF прийшов, але CRC не зійшовся
    VESC_BIND_UNKNOWN_SIG,    // COMM_GET_MCCONF цілий (CRC OK), але signature невідома
    VESC_BIND_MCCONF_TOO_LARGE, // відповідь VESC більша за буфер прийому
    VESC_BIND_NVS_FAIL,       // помилка запису в NVS
} vesc_bind_status_t;

typedef struct {
    vesc_bind_status_t status;
    bool               can_online;
    bool               fw_ok;
    bool               mcconf_rx;
    bool               crc_ok;
    bool               sig_ok;
    bool               nvs_saved_id;
    bool               nvs_saved_lim;
    uint8_t            attempts_fw;
    uint8_t            attempts_mc;
    uint16_t           rx_len;
    uint16_t           crc_rx;
    uint16_t           crc_calc;
    uint32_t           sig;
    uint32_t           ts_ms;
    uint8_t            unknown_cmd;
    uint16_t           unknown_len;
} vesc_bind_report_t;

void             vesc_id_start(void);    // запускає опитування FW + звірку з NVS
void             vesc_id_request(void);  // надіслати один запит COMM_FW_VERSION
void             vesc_mcconf_request(void); // запит COMM_GET_MCCONF (дамп mcconf)
void             vesc_id_rx_frame(uint8_t packet, const uint8_t *data, int len);
const vesc_id_t *vesc_id_get(void);      // остання зчитана жива особа

bool             vesc_id_load_stored(void); // завантажити прив'язану особу з NVS
const vesc_id_t *vesc_id_get_stored(void); // завантажена збережена особа (з NVS)
void             vesc_id_bind(void);        // зняти особу+ліміти й зберегти (раз на контролер)
bool             vesc_id_bind_sync(uint32_t timeout_ms = 5000); // синхронний виклик bind з очікуванням завершення
const vesc_bind_report_t *vesc_id_get_report(void);
const char      *vesc_bind_status_str(vesc_bind_status_t st);
int              vesc_id_get_mcconf_raw(const uint8_t **out_buf); // останній отриманий mcconf (вкл. CRC bad / unknown sig)
int              vesc_id_get_fw_raw(const uint8_t **out_buf);     // останній отриманий COMM_FW_VERSION
void             vesc_id_check(void);       // звірити живу зі збереженою + лог
void             vesc_dump_current_mcconf(void); // вивести повний hexdump поточного mcconf в лог
const vesc_mcconf_t *vesc_mcconf_get(void); // прив'язані ліміти (для логіки режимів)
const vesc_mcconf_t *vesc_mcconf_get_live(void); // поточні живі ліміти
bool             vesc_fw_is_active(void);        // чи активний FW у VESC зараз (fw_current_max > 0)
bool             vesc_set_field_weakening(float current, float duty_start); // змінити FW у VESC (синхронно)
void             vesc_request_field_weakening(float current, float duty_start); // асинхронний безпечний запит (з rx_task)

