#pragma once
#include <stdint.h>
#include <stdbool.h>

// ─────────────────────────────────────────────────────────────────────────────
// sd_storage — робота з SD-картою (SDMMC 1-bit, FAT) і лог-файлами.
//   • лог-файли іменуються за датою-часом створення (з RTC);
//   • кожні 256 КіБ — автоматично новий файл (ротація);
//   • flush на вимогу, чисте закриття на вимкненні.
// ─────────────────────────────────────────────────────────────────────────────

typedef enum {
    SD_ERR_NONE = 0,
    SD_ERR_NO_CARD = 1,
    SD_ERR_OPEN_FAIL = 2,
    SD_ERR_WRITE_FAIL = 3,
    SD_ERR_FLUSH_FAIL = 4,
    SD_ERR_LOW_SPACE = 5,
} sd_err_code_t;

bool     sd_init(void);                  // монтує карту; true якщо ок
bool     sd_mounted(void);               // чи карта змонтована
sd_err_code_t sd_get_error_code(void);   // код останньої помилки SD
const char   *sd_get_error_str(void);    // текст причини останньої помилки SD
void     sd_log_write(const char *line); // дописує рядок (+\n), сам ротує за розміром
void     sd_log_flush(void);             // скидає буфер на карту (макс. безпека)
void     sd_log_close(void);             // чисте закриття файлу (виклик на shutdown)
uint64_t sd_free_bytes(void);            // вільне місце, байт (для діагностики)

void     sd_logging_start(void);         // запускає задачу логування ~1 Гц

// Blackbox (високочастотний запис 25 Гц у окремий файл bb_YYYYMMDD_HHMMSS.csv)
bool     sd_bb_start(uint32_t duration_s); // 1..600 с (макс 10 хв); false якщо SD не змонтована/пауза
void     sd_bb_stop(void);
bool     sd_bb_is_active(void);
uint16_t sd_bb_remaining_s(void);
uint32_t sd_bb_rows(void);

// Пауза логування на час роботи веб-порталу. Портал підіймається лише коли
// стоїмо й тяга заблокована — писати однаково нема чого, зате всі файли на
// карті лишаються ЦІЛИМИ й закритими, тож їх можна безпечно віддавати по HTTP.
void     sd_log_pause(void);             // дописує+закриває активний файл, стопить запис
void     sd_log_resume(void);            // наступний запис відкриє НОВИЙ файл

struct BleRideLogSummary;
int      sd_log_name_cmp(const char *a, const char *b); // <0 якщо a старіший за b (датовані завжди новіші за log_*)
int      sd_list_logs(char names[][24], uint32_t sizes[], int max_files);
bool     sd_get_log_summary(const char *filename, struct BleRideLogSummary *out_summary);
