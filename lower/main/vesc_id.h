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

void             vesc_id_start(void);    // запускає опитування FW + звірку з NVS
void             vesc_id_request(void);  // надіслати один запит COMM_FW_VERSION
void             vesc_mcconf_request(void); // запит COMM_GET_MCCONF (дамп mcconf)
void             vesc_id_rx_frame(uint8_t packet, const uint8_t *data, int len);
const vesc_id_t *vesc_id_get(void);      // остання зчитана жива особа

bool             vesc_id_load_stored(void); // завантажити прив'язану особу з NVS
const vesc_id_t *vesc_id_get_stored(void); // завантажена збережена особа (з NVS)
void             vesc_id_bind(void);        // зняти особу+ліміти й зберегти (раз на контролер)
bool             vesc_id_bind_sync(uint32_t timeout_ms = 2500); // синхронний виклик bind з очікуванням
void             vesc_id_check(void);       // звірити живу зі збереженою + лог
void             vesc_dump_current_mcconf(void); // вивести повний hexdump поточного mcconf в лог
const vesc_mcconf_t *vesc_mcconf_get(void); // прив'язані ліміти (для логіки режимів)
const vesc_mcconf_t *vesc_mcconf_get_live(void); // поточні живі ліміти
bool             vesc_fw_is_active(void);        // чи активний FW у VESC зараз (fw_current_max > 0)
bool             vesc_set_field_weakening(float current, float duty_start); // змінити FW у VESC (синхронно)
void             vesc_request_field_weakening(float current, float duty_start); // асинхронний безпечний запит (з rx_task)

