#pragma once
#include <stdint.h>
#include <stdbool.h>

// ─────────────────────────────────────────────────────────────────────────────
// sd_storage — робота з SD-картою (SDMMC 1-bit, FAT) і лог-файлами.
//   • лог-файли іменуються за датою-часом створення (з RTC);
//   • кожні 256 КіБ — автоматично новий файл (ротація);
//   • flush на вимогу, чисте закриття на вимкненні.
// ─────────────────────────────────────────────────────────────────────────────

bool     sd_init(void);                  // монтує карту; true якщо ок
bool     sd_mounted(void);               // чи карта змонтована
void     sd_log_write(const char *line); // дописує рядок (+\n), сам ротує за розміром
void     sd_log_flush(void);             // скидає буфер на карту (макс. безпека)
void     sd_log_close(void);             // чисте закриття файлу (виклик на shutdown)
uint64_t sd_free_bytes(void);            // вільне місце, байт (для діагностики)

void     sd_logging_start(void);         // запускає задачу логування ~1 Гц

// Пауза логування на час роботи веб-порталу. Портал підіймається лише коли
// стоїмо й тяга заблокована — писати однаково нема чого, зате всі файли на
// карті лишаються ЦІЛИМИ й закритими, тож їх можна безпечно віддавати по HTTP.
void     sd_log_pause(void);             // дописує+закриває активний файл, стопить запис
void     sd_log_resume(void);            // наступний запис відкриє НОВИЙ файл

struct BleRideLogSummary;
int      sd_log_name_cmp(const char *a, const char *b); // <0 якщо a старіший за b (датовані завжди новіші за log_*)
int      sd_list_logs(char names[][24], uint32_t sizes[], int max_files);
bool     sd_get_log_summary(const char *filename, struct BleRideLogSummary *out_summary);
