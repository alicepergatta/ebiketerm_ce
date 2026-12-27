#include "sd_storage.h"
#include "config.h"
#include "rtc_ds3231.h"
#include "ebike_data.h"
#include "gps.h"
#include "bme280.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>     // fsync, fileno
#include <dirent.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <ctype.h>
#include "esp_timer.h"
#include "esp_system.h"
#include "can_link.h"
#include "dashboard_tx.h"
#include "driver/twai.h"
#include "ebt_enums.h"
#include "ble_server.h"
#include "speed_sensor.h"
#include "pas_sensor.h"
#include "bmi160.h"

static const char *TAG = "SD";

#define SD_MOUNT        "/sdcard"
#define SD_ROTATE_BYTES (256 * 1024)        // 256 КіБ -> новий файл
#define SD_CSV_HEADER   "time,gps_fix,lat,lon,speed,voltage,current,power,erpm,t_fet,t_mot,t_amb_lwr,press_lwr,hum_lwr,wh,soc,mode,lux,t_amb_disp,press_disp,hum_disp,uptime_lwr_s,uptime_disp_s,rst_lwr,rst_disp,fault,can_tx_err,can_rx_err,can_bus_err\n"
#define BB_CSV_HEADER   "t_ms,speed,sens_spd,v,i,p,erpm,duty,mode,brake,thr_pct,brk_pct,t_fet,t_mot,pas_act,pas_dir,pas_rpm,ax,ay,az,gx,gy,gz,fault,can_bus_err\n"
#define BB_MAX_SEC      600u
#define BB_MAX_BYTES    (8u * 1024u * 1024u)

static volatile bool     s_bb_active = false;
static volatile int64_t  s_bb_start_us = 0;
static volatile int64_t  s_bb_end_us   = 0;
static volatile uint32_t s_bb_rows     = 0;
static FILE             *s_bb_file     = NULL;
static size_t            s_bb_bytes    = 0;
static char              s_bb_path[64] = "";
static void              bb_close_locked(void);

static sdmmc_card_t *s_card    = NULL;
static volatile bool s_mounted = false;
static FILE         *s_file    = NULL;
static size_t        s_bytes   = 0;        // скільки записано в поточний файл
static volatile bool s_paused  = false;    // портал живий -> лог на паузі (див. sd_log_pause)
static SemaphoreHandle_t s_sd_mutex = NULL;
static int           s_io_errs = 0;
static volatile sd_err_code_t s_err_code = SD_ERR_NONE;
static char          s_err_msg[64] = "";

static void sd_set_error(sd_err_code_t code, const char *msg) {
    s_err_code = code;
    if (msg && msg[0]) {
        strlcpy(s_err_msg, msg, sizeof(s_err_msg));
    } else {
        s_err_msg[0] = '\0';
    }
}

sd_err_code_t sd_get_error_code(void) { return s_err_code; }
const char   *sd_get_error_str(void)  { return s_err_msg; }

static void sd_ensure_mutex(void) {
    if (!s_sd_mutex) {
        s_sd_mutex = xSemaphoreCreateRecursiveMutex();
    }
}

static bool sd_lock(uint32_t timeout_ms = 500) {
    sd_ensure_mutex();
    if (!s_sd_mutex) return false;
    return xSemaphoreTakeRecursive(s_sd_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void sd_unlock(void) {
    if (s_sd_mutex) xSemaphoreGiveRecursive(s_sd_mutex);
}

bool sd_mounted(void) { return s_mounted; }

// ─────────────────────────────────────────────────────────────────────────────
// sd_init — монтує карту: SDMMC, слот 1, 1-бітний режим, кастомні піни.
// На ESP32-S3 SDMMC роутиться через GPIO-матрицю, тож піни задаємо явно.
// ─────────────────────────────────────────────────────────────────────────────
bool sd_init(void) {
    sd_ensure_mutex();
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;                                  // 1-bit достатньо для логів
    slot.clk   = (gpio_num_t)PIN_SD_CLK;
    slot.cmd   = (gpio_num_t)PIN_SD_CMD;
    slot.d0    = (gpio_num_t)PIN_SD_D0;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;   // запас, якщо нема зовнішніх підтяжок

    esp_vfs_fat_sdmmc_mount_config_t mcfg = {};
    mcfg.format_if_mount_failed = false;             // НЕ форматувати карту випадково!
    mcfg.max_files              = 4;
    mcfg.allocation_unit_size   = 16 * 1024;

    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT, &host, &slot, &mcfg, &s_card);
    if (ret != ESP_OK) {
        char emsg[64];
        snprintf(emsg, sizeof(emsg), "mount: %s", esp_err_to_name(ret));
        sd_set_error(SD_ERR_NO_CARD, emsg);
        ESP_LOGE(TAG, "Монтування не вдалось (%s). Карта вставлена? Піни CLK/CMD/D0? FS=FAT?",
                 esp_err_to_name(ret));
        s_mounted = false;
        return false;
    }
    s_mounted = true;
    sd_set_error(SD_ERR_NONE, "");
    ESP_LOGI(TAG, "Карта змонтована на %s", SD_MOUNT);
    sdmmc_card_print_info(stdout, s_card);           // тип/розмір карти в лог
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// sd_open_new_file — закриває поточний файл і відкриває новий з іменем-таймстемпом
// (YYYYMMDD_HHMMSS.csv з RTC) + записує CSV-заголовок. Скидає лічильник байтів.
// ─────────────────────────────────────────────────────────────────────────────
static char          s_cur_path[64] = "";

// Повертає вказівник на YYYYMMDD... якщо ім'я має дату (YYYYMMDD_HHMMSS.csv або bb_YYYYMMDD_HHMMSS.csv)
static const char* log_date_key(const char *name) {
    if (!name) return NULL;
    const char *p = name;
    if (strncmp(p, "bb_", 3) == 0) p += 3;
    for (int i = 0; i < 8; i++) {
        if (!isdigit((unsigned char)p[i])) return NULL;
    }
    return p;
}

// Порівняння хронологічної «свіжості» лог-файлів:
//   < 0 : a старіший за b
//   > 0 : a новіший за b
// Датовані файли (YYYYMMDD_* / bb_YYYYMMDD_*) завжди вважаються новішими за бездатні (log_*).
int sd_log_name_cmp(const char *a, const char *b) {
    const char *ka = log_date_key(a);
    const char *kb = log_date_key(b);
    if ((ka != NULL) != (kb != NULL)) {
        return (ka != NULL) ? 1 : -1;
    }
    if (ka && kb) {
        int c = strcmp(ka, kb);
        return (c != 0) ? c : strcmp(a, b);
    }
    // Обидва бездатні (напр. log_12345.csv vs log_100000.csv): числовий порядок якщо формат log_<num>
    if (strncmp(a, "log_", 4) == 0 && strncmp(b, "log_", 4) == 0 &&
        isdigit((unsigned char)a[4]) && isdigit((unsigned char)b[4])) {
        unsigned long na = strtoul(a + 4, NULL, 10);
        unsigned long nb = strtoul(b + 4, NULL, 10);
        if (na != nb) return (na < nb) ? -1 : 1;
    }
    return strcmp(a, b);
}

// Видаляє найстаріший .csv файл на SD (крім поточного), якщо закінчується місце (ENOSPC / < 16 МБ)
// Спочатку підчищає бездатні log_*.csv, потім найстаріші датовані.
static bool sd_prune_oldest_log(void) {
    DIR *dir = opendir(SD_MOUNT);
    if (!dir) return false;
    char oldest[48] = "";
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        size_t n = strlen(ent->d_name);
        if (n < 5 || strcasecmp(ent->d_name + n - 4, ".csv") != 0) continue;
        if (n >= sizeof(oldest)) continue;
        char full[80];
        snprintf(full, sizeof(full), "%s/%s", SD_MOUNT, ent->d_name);
        if (s_cur_path[0] && strcmp(full, s_cur_path) == 0) continue;
        if (s_bb_path[0] && strcmp(full, s_bb_path) == 0) continue;
        if (oldest[0] == '\0' || sd_log_name_cmp(ent->d_name, oldest) < 0) {
            strlcpy(oldest, ent->d_name, sizeof(oldest));
        }
    }
    closedir(dir);
    if (oldest[0] == '\0') return false;
    char del_path[80];
    snprintf(del_path, sizeof(del_path), "%s/%s", SD_MOUNT, oldest);
    if (remove(del_path) == 0) {
        ESP_LOGW(TAG, "SD low space: видалено найстаріший лог %s", oldest);
        return true;
    }
    return false;
}

static void sd_open_new_file(void) {
    if (s_file) { fclose(s_file); s_file = NULL; }
    s_cur_path[0] = '\0';

    // Якщо вільно < 16 МБ — підчищаємо найстаріші логи (до 4 файлів за раз)
    for (int i = 0; i < 4 && sd_free_bytes() < 16ULL * 1024ULL * 1024ULL; i++) {
        if (!sd_prune_oldest_log()) break;
    }

    RtcTime t = {};
    bool have = rtc_get_cached(&t);
    if (!have) have = rtc_read(&t);

    char path[64];
    if (have) {
        int year = (t.year < 100) ? 2000 + t.year : t.year;   // 26 -> 2026
        snprintf(path, sizeof(path), "%s/%04d%02d%02d_%02d%02d%02d.csv",
                 SD_MOUNT, year, t.month, t.date, t.hour, t.min, t.sec);
    } else {
        // нема часу (RTC не зчитався) -> запасне ім'я з аптайму
        snprintf(path, sizeof(path), "%s/log_%lu.csv",
                 SD_MOUNT, (unsigned long)esp_log_timestamp());
    }

    s_file = fopen(path, "w");
    if (!s_file) {
        char emsg[64];
        snprintf(emsg, sizeof(emsg), "open: errno %d (%s)", errno, strerror(errno));
        sd_set_error(SD_ERR_OPEN_FAIL, emsg);
        ESP_LOGE(TAG, "Не вдалось створити %s: %s", path, emsg);
        return;
    }
    strlcpy(s_cur_path, path, sizeof(s_cur_path));
    fputs(SD_CSV_HEADER, s_file);
    s_bytes = strlen(SD_CSV_HEADER);
    fflush(s_file);
    ESP_LOGI(TAG, "Новий лог-файл: %s", path);
    ESP_LOGI(TAG, "Вільно на карті: %llu байт", (unsigned long long)sd_free_bytes());
}


static void sd_handle_io_error(const char *op) {
    int err = errno;
    if (err == ENOSPC) {
        if (s_file) { fclose(s_file); s_file = NULL; }
        s_cur_path[0] = '\0';
        if (sd_prune_oldest_log()) {
            s_io_errs = 0;
            return;
        }
    }
    s_io_errs++;
    char emsg[64];
    snprintf(emsg, sizeof(emsg), "%s: errno %d (%s)", op, err, strerror(err));
    sd_err_code_t ecode = (strcmp(op, "fopen") == 0) ? SD_ERR_OPEN_FAIL
                        : (strstr(op, "flush") != NULL ? SD_ERR_FLUSH_FAIL : SD_ERR_WRITE_FAIL);
    sd_set_error(ecode, emsg);
    ESP_LOGE(TAG, "SD I/O error during %s (errno=%d: %s, err#%d)", op, err, strerror(err), s_io_errs);
    if (s_file) {
        fclose(s_file);
        s_file = NULL;
    }
    s_cur_path[0] = '\0';
    if (s_io_errs >= 5) {
        ESP_LOGE(TAG, "SD: 5 послідовних помилок I/O -> припиняємо запис (карта вилучена або пошкоджена)");
        sd_set_error(SD_ERR_NO_CARD, emsg);
        s_mounted = false;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// sd_log_write — дописує рядок (+\n). Відкриває файл за потреби; коли розмір
// перевалив за SD_ROTATE_BYTES — закриває і починає новий файл.
// ─────────────────────────────────────────────────────────────────────────────
void sd_log_write(const char *line) {
    if (!s_mounted || s_paused) return;
    if (!sd_lock(500)) return;
    if (!s_mounted || s_paused) { sd_unlock(); return; }
    if (!s_file) sd_open_new_file();
    if (!s_file) {
        sd_handle_io_error("fopen");
        sd_unlock();
        return;
    }

    int w = fprintf(s_file, "%s\n", line);
    if (w < 0) {
        sd_handle_io_error("fprintf");
        sd_unlock();
        return;
    }
    s_bytes += (size_t)w;
    s_io_errs = 0;
    if (s_err_code != SD_ERR_NONE) sd_set_error(SD_ERR_NONE, "");

    if (s_bytes >= SD_ROTATE_BYTES) {     // ротація за розміром
        sd_open_new_file();
    }
    sd_unlock();
}

// Скидає буфер stdio + fsync на карту — щоб при зриві живлення втратити
// максимум останній рядок, а не весь буфер.
void sd_log_flush(void) {
    if (!sd_lock(500)) return;
    if (s_file) {
        if (fflush(s_file) != 0 || fsync(fileno(s_file)) != 0) {
            sd_handle_io_error("flush/fsync");
        }
    }
    sd_unlock();
}

// Чисте закриття файлу (викликати в послідовності shutdown ПЕРЕД скиданням живлення).
void sd_log_close(void) {
    if (!sd_lock(1000)) return;
    bb_close_locked();
    if (s_file) {
        fflush(s_file);
        fsync(fileno(s_file));
        fclose(s_file);
        s_file = NULL;
    }
    sd_unlock();
}

// ─────────────────────────────────────────────────────────────────────────────
// Пауза/поновлення логування (прив'язані до життя веб-порталу, див. portal.cpp).
// Після pause() на карті НЕМА жодного відкритого на запис файлу — саме тому
// портал може спокійно віддавати будь-який файл цілком.
// ─────────────────────────────────────────────────────────────────────────────
void sd_log_pause(void) {
    if (!sd_lock(1000)) return;
    if (!s_paused) {
        sd_log_close();          // дописати + fsync + закрити активний файл
        s_paused = true;
        ESP_LOGI(TAG, "Лог на паузі (портал/OTA)");
    }
    sd_unlock();
}

void sd_log_resume(void) {
    if (!sd_lock(1000)) return;
    if (s_paused) {
        s_paused = false;        // наступний sd_log_write сам відкриє НОВИЙ файл
        ESP_LOGI(TAG, "Лог поновлено");
    }
    sd_unlock();
}

uint64_t sd_free_bytes(void) {
    if (!s_mounted) return 0;
    uint64_t total = 0, freeb = 0;
    if (esp_vfs_fat_info(SD_MOUNT, &total, &freeb) == ESP_OK) return freeb;
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// sd_log_task — раз/сек збирає телеметрію в CSV-рядок, пише на карту й робить
// flush. Окрема задача, бо запис на SD може блокувати — контур керування не чіпаємо.
// lat/lon поки не пишемо (нема джерела координат у спільному доступі) — додамо,
// коли винесемо координати з gps.cpp у геттер.
// ─────────────────────────────────────────────────────────────────────────────
bool sd_bb_is_active(void) {
    if (!s_bb_active) return false;
    return esp_timer_get_time() < s_bb_end_us;
}

uint16_t sd_bb_remaining_s(void) {
    if (!s_bb_active) return 0;
    int64_t rem_us = s_bb_end_us - esp_timer_get_time();
    if (rem_us <= 0) return 0;
    uint32_t rem_s = (uint32_t)((rem_us + 999999LL) / 1000000LL);
    return (rem_s > BB_MAX_SEC) ? (uint16_t)BB_MAX_SEC : (uint16_t)rem_s;
}

uint32_t sd_bb_rows(void) { return s_bb_rows; }

static void bb_close_locked(void) {
    if (s_bb_file) {
        fflush(s_bb_file);
        fsync(fileno(s_bb_file));
        fclose(s_bb_file);
        s_bb_file = NULL;
        ESP_LOGI(TAG, "Blackbox закрито: %s (%lu рядків, %u Б)",
                 s_bb_path, (unsigned long)s_bb_rows, (unsigned)s_bb_bytes);
    }
    s_bb_active = false;
    s_bb_end_us = 0;
    s_bb_path[0] = '\0';
}

void sd_bb_stop(void) {
    if (!sd_lock(500)) {
        s_bb_active = false;
        return;
    }
    bb_close_locked();
    sd_unlock();
}

bool sd_bb_start(uint32_t duration_s) {
    if (!s_mounted) {
        if (s_err_code == SD_ERR_NONE) sd_set_error(SD_ERR_NO_CARD, "NO SD CARD");
        ESP_LOGW(TAG, "Blackbox: SD не змонтована (%s)", s_err_msg);
        return false;
    }
    if (s_paused) {
        ESP_LOGW(TAG, "Blackbox: лог на паузі (портал/OTA)");
        return false;
    }
    if (duration_s == 0) {
        sd_bb_stop();
        return false;
    }
    if (duration_s > BB_MAX_SEC) duration_s = BB_MAX_SEC;

    if (!sd_lock(500)) return false;
    bb_close_locked();
    // Зупиняємо звичайний 1 Гц лог на час запису Blackbox (тільки 1 відкритий файл — без race condition)
    if (s_file) {
        fflush(s_file);
        fsync(fileno(s_file));
        fclose(s_file);
        s_file = NULL;
        s_cur_path[0] = '\0';
        ESP_LOGI(TAG, "Звичайний 1 Гц лог призупинено на час Blackbox");
    }

    // Підчищаємо місце якщо < 16 МБ
    for (int i = 0; i < 4 && sd_free_bytes() < 16ULL * 1024ULL * 1024ULL; i++) {
        if (!sd_prune_oldest_log()) break;
    }

    RtcTime t = {};
    bool have = rtc_get_cached(&t);
    if (!have) have = rtc_read(&t);
    if (have) {
        snprintf(s_bb_path, sizeof(s_bb_path), "%s/bb_20%02u%02u%02u_%02u%02u%02u.csv",
                 SD_MOUNT, t.year, t.month, t.date, t.hour, t.min, t.sec);
    } else {
        snprintf(s_bb_path, sizeof(s_bb_path), "%s/bb_%lu.csv",
                 SD_MOUNT, (unsigned long)(esp_timer_get_time() / 1000000ULL));
    }

    s_bb_file = fopen(s_bb_path, "w");
    if (!s_bb_file) {
        char emsg[64];
        snprintf(emsg, sizeof(emsg), "bb open: errno %d (%s)", errno, strerror(errno));
        sd_set_error(SD_ERR_OPEN_FAIL, emsg);
        ESP_LOGE(TAG, "Blackbox: не вдалося відкрити %s (%s)", s_bb_path, emsg);
        s_bb_path[0] = '\0';
        sd_unlock();
        return false;
    }
    sd_set_error(SD_ERR_NONE, "");
    fputs(BB_CSV_HEADER, s_bb_file);
    s_bb_bytes = strlen(BB_CSV_HEADER);
    s_bb_rows  = 0;
    int64_t now_us = esp_timer_get_time();
    s_bb_start_us = now_us;
    s_bb_end_us   = now_us + (int64_t)duration_s * 1000000LL;
    s_bb_active   = true;
    ESP_LOGI(TAG, "Blackbox START: %s (%lu s @ 25 Hz)", s_bb_path, (unsigned long)duration_s);
    sd_unlock();
    return true;
}

static void sd_bb_write_sample(void) {
    if (!s_bb_active) return;
    int64_t now_us = esp_timer_get_time();
    if (now_us >= s_bb_end_us || s_bb_bytes >= BB_MAX_BYTES) {
        sd_bb_stop();
        return;
    }
    EbikeLive d = EbikeData::instance().getLiveData();
    bmi160_data_t imu = {};
    bmi160_get_data(&imu);
    PasDiag pd = PasSensor::instance().getDiag();
    uint32_t t_ms = (uint32_t)((now_us - s_bb_start_us) / 1000LL);
    float thr_pct = (float)lower_throttle_permille() * 0.1f;
    float brk_pct = (float)lower_brake_permille() * 0.1f;

    twai_status_info_t tw = {};
    twai_get_status_info(&tw);
    uint8_t fault = system_get_fault_code(d);

    char line[288];
    int n = snprintf(line, sizeof(line),
        "%lu,%.1f,%.1f,%.2f,%.2f,%.0f,%.0f,%.3f,%u,%d,%.1f,%.1f,%.1f,%.1f,%d,%d,%.1f,%.2f,%.2f,%.2f,%.1f,%.1f,%.1f,%u,%lu\n",
        (unsigned long)t_ms,
        d.speed_kmh, SpeedSensor::instance().getSpeedKmh(),
        d.voltage, d.current, d.power, d.erpm, d.duty,
        (unsigned)d.current_mode, stoplight_is_on() ? 1 : 0,
        thr_pct, brk_pct,
        d.temp_mosfet, d.temp_motor,
        pd.active ? 1 : 0, (int)pd.dir, pd.cadence_rpm,
        imu.ax, imu.ay, imu.az, imu.gx, imu.gy, imu.gz,
        (unsigned)fault, (unsigned long)tw.bus_error_count);
    if (n <= 0) return;

    if (!sd_lock(100)) return;
    if (s_bb_file && s_bb_active) {
        size_t w = fwrite(line, 1, (size_t)n, s_bb_file);
        if (w == (size_t)n) {
            s_bb_bytes += w;
            s_bb_rows = s_bb_rows + 1;
            if ((s_bb_rows % 25) == 0) {
                if (fflush(s_bb_file) != 0 || fsync(fileno(s_bb_file)) != 0) {
                    char emsg[64];
                    snprintf(emsg, sizeof(emsg), "bb flush: errno %d (%s)", errno, strerror(errno));
                    sd_set_error(SD_ERR_FLUSH_FAIL, emsg);
                    ESP_LOGE(TAG, "Blackbox flush err (%s) -> auto-stop", emsg);
                    bb_close_locked();
                }
            }
        } else {
            char emsg[64];
            snprintf(emsg, sizeof(emsg), "bb write: errno %d (%s)", errno, strerror(errno));
            sd_set_error(SD_ERR_WRITE_FAIL, emsg);
            ESP_LOGE(TAG, "Blackbox write err (%s) -> auto-stop", emsg);
            bb_close_locked();
        }
    }
    sd_unlock();
}

static void sd_log_task(void *arg) {
    char row[448];
    int64_t last_1hz_us = 0;
    while (true) {
        if (s_mounted && !s_paused) {   // портал живий -> не збираємо й не пишемо
            if (s_bb_active) {
                // Під час запису Blackbox звичайний 1 Гц лог на паузі (один відкритий файл)
                sd_bb_write_sample();
                vTaskDelay(pdMS_TO_TICKS(40));
                continue;
            }
            int64_t now_us = esp_timer_get_time();
            if (now_us - last_1hz_us >= 1000000LL) {
                last_1hz_us = now_us;
                RtcTime t = {};
            bool have = rtc_get_cached(&t);
            if (!have) have = rtc_read(&t);
            EbikeLive d = EbikeData::instance().getLiveData();

            double lat = 0.0, lon = 0.0;
            bool gps_fix = false;
            gps_get_location(&lat, &lon, &gps_fix);

            float tl = 0.0f, pl = 0.0f, hl = 0.0f;
            bool lwr_ok = bme280_get_data(&tl, &pl, &hl);
            char lwr_buf[40];
            if (lwr_ok) {
                snprintf(lwr_buf, sizeof(lwr_buf), "%.1f,%.1f,%.1f", tl, pl, hl);
            } else {
                strlcpy(lwr_buf, "NA,NA,NA", sizeof(lwr_buf));
            }

            float td = 0.0f, pd = 0.0f, hd = 0.0f;
            bool disp_ok = EbikeData::instance().getDispEnv(&td, &pd, &hd);
            char disp_buf[40];
            if (disp_ok) {
                snprintf(disp_buf, sizeof(disp_buf), "%.1f,%.1f,%.1f", td, pd, hd);
            } else {
                strlcpy(disp_buf, "NA,NA,NA", sizeof(disp_buf));
            }

            float lux = EbikeData::instance().getAmbientLux();
            char lux_buf[16];
            if (lux >= 0.0f) {
                snprintf(lux_buf, sizeof(lux_buf), "%.1f", lux);
            } else {
                strlcpy(lux_buf, "NA", sizeof(lux_buf));
            }

            uint64_t up_lwr = (uint64_t)(esp_timer_get_time() / 1000000ULL);
            bool scr_ok = screen_online();
            uint32_t up_disp = scr_ok ? display_uptime_s() : 0;
            const char *rst_lwr = ebt_reset_reason_str((uint8_t)esp_reset_reason());
            const char *rst_disp = scr_ok ? ebt_reset_reason_str(display_reset_reason()) : "OFF";

            twai_status_info_t tw = {};
            twai_get_status_info(&tw);
            uint8_t fault = system_get_fault_code(d);

            snprintf(row, sizeof(row),
                "%02d:%02d:%02d,%d,%.6f,%.6f,%.1f,%.1f,%.1f,%.0f,%.0f,%.0f,%.0f,%s,%.1f,%d,%d,%s,%s,%llu,%lu,%s,%s,%u,%lu,%lu,%lu",
                have ? t.hour : 0, have ? t.min : 0, have ? t.sec : 0,
                gps_fix ? 1 : 0, lat, lon,
                d.speed_kmh, d.voltage, d.current, d.power, d.erpm,
                d.temp_mosfet, d.temp_motor,
                lwr_buf,
                d.total_wh, d.battery_percent, d.current_mode,
                lux_buf, disp_buf,
                (unsigned long long)up_lwr, (unsigned long)up_disp,
                rst_lwr, rst_disp,
                (unsigned)fault,
                (unsigned long)tw.tx_error_counter,
                (unsigned long)tw.rx_error_counter,
                (unsigned long)tw.bus_error_count);

            sd_log_write(row);
            sd_log_flush();                 // ~1 раз/сек -> макс. втрата = 1 рядок
            }
        }
        vTaskDelay(pdMS_TO_TICKS(s_bb_active ? 40 : 1000));
    }
}

void sd_logging_start(void) {
    xTaskCreatePinnedToCore(sd_log_task, "sd_log", 5120, NULL, 4, NULL, 0);   // CORE 0: запис SD блокує — подалі від тяги (+1 КБ запасу на ротацію)
}

int sd_list_logs(char names[][24], uint32_t sizes[], int max_files) {
    if (!s_mounted || max_files <= 0) return 0;
    DIR *d = opendir(SD_MOUNT);
    if (!d) return 0;

    int count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t len = strlen(e->d_name);
        if (len >= 4 && strcasecmp(e->d_name + len - 4, ".csv") == 0) {
            int slot = -1;
            if (count < max_files) {
                slot = count++;
            } else {
                // Замінюємо найстаріший запис, якщо новий файл свіжіший (датовані завжди вище за log_*)
                int min_idx = 0;
                for (int i = 1; i < count; i++) {
                    if (sd_log_name_cmp(names[i], names[min_idx]) < 0) min_idx = i;
                }
                if (sd_log_name_cmp(e->d_name, names[min_idx]) > 0) {
                    slot = min_idx;
                }
            }
            if (slot >= 0) {
                strlcpy(names[slot], e->d_name, 24);
                char path[64];
                snprintf(path, sizeof(path), "%s/%s", SD_MOUNT, names[slot]);
                struct stat st;
                sizes[slot] = (stat(path, &st) == 0) ? (uint32_t)st.st_size : 0;
            }
        }
    }
    closedir(d);

    // Сортування від найновішого до найстарішого (датовані зверху, log_* внизу)
    for (int i = 0; i < count - 1; i++) {
        for (int j = i + 1; j < count; j++) {
            if (sd_log_name_cmp(names[i], names[j]) < 0) {
                char tmp_name[24];
                memcpy(tmp_name, names[i], 24);
                memcpy(names[i], names[j], 24);
                memcpy(names[j], tmp_name, 24);
                uint32_t tmp_sz = sizes[i];
                sizes[i] = sizes[j];
                sizes[j] = tmp_sz;
            }
        }
    }
    return count;
}

bool sd_get_log_summary(const char *filename, BleRideLogSummary *out_summary) {
    if (!s_mounted || !filename || !filename[0] || !out_summary) return false;
    // Захист від path traversal: дозволяємо лише плоске ім'я файлу без /, \ та ..
    if (strchr(filename, '/') || strchr(filename, '\\') || strstr(filename, "..")) {
        ESP_LOGW(TAG, "Rejected unsafe log filename: %s", filename);
        return false;
    }
    memset(out_summary, 0, sizeof(BleRideLogSummary));
    strlcpy(out_summary->filename, filename, sizeof(out_summary->filename));

    char path[64];
    snprintf(path, sizeof(path), "%s/%s", SD_MOUNT, out_summary->filename);

    if (sd_lock(500)) {
        if (s_file) fflush(s_file);
        sd_unlock();
    }

    FILE *f = fopen(path, "r");
    if (!f) return false;

    char line[256];
    bool header_skipped = false;
    uint32_t samples = 0;
    float max_speed = 0.0f;
    double speed_sum = 0.0;
    uint32_t moving_samples = 0;
    double dist_km = 0.0;
    float max_curr = 0.0f;
    float max_pwr = 0.0f;
    float max_t_fet = -100.0f;
    float max_t_mot = -100.0f;
    float min_volt = 999.0f;
    float max_volt = 0.0f;
    float start_wh = -1.0f;
    float last_wh = 0.0f;

    while (fgets(line, sizeof(line), f)) {
        if (!header_skipped) {
            header_skipped = true;
            if (strstr(line, "speed") || strstr(line, "time")) continue;
        }

        float spd = 0.0f, v = 0.0f, cur = 0.0f, pwr = 0.0f;
        float fet = 0.0f, mot = 0.0f, wh = 0.0f;

        char *p = line;
        int col = 0;
        while (p && *p) {
            char *next = strchr(p, ',');
            if (next) *next = '\0';

            if (col == 4) spd = strtof(p, NULL);
            else if (col == 5) v = strtof(p, NULL);
            else if (col == 6) cur = strtof(p, NULL);
            else if (col == 7) pwr = strtof(p, NULL);
            else if (col == 9) fet = strtof(p, NULL);
            else if (col == 10) mot = strtof(p, NULL);
            else if (col == 14) wh = strtof(p, NULL);

            if (!next) break;
            p = next + 1;
            col++;
        }

        if (col >= 7) {
            samples++;
            if (spd > max_speed) max_speed = spd;
            if (spd > 1.0f) {
                speed_sum += spd;
                moving_samples++;
            }
            dist_km += (spd / 3600.0);
            if (cur > max_curr) max_curr = cur;
            if (pwr > max_pwr) max_pwr = pwr;
            if (fet > max_t_fet) max_t_fet = fet;
            if (mot > max_t_mot) max_t_mot = mot;
            if (v > 10.0f) {
                if (v < min_volt) min_volt = v;
                if (v > max_volt) max_volt = v;
            }
            if (start_wh < 0.0f) start_wh = wh;
            last_wh = wh;
        }
    }
    fclose(f);

    float total_wh = (last_wh >= start_wh && start_wh >= 0.0f) ? (last_wh - start_wh) : 0.0f;
    float avg_speed = (moving_samples > 0) ? (float)(speed_sum / moving_samples) : 0.0f;

    out_summary->duration_sec = samples;
    out_summary->sample_count = samples;
    out_summary->distance_m = (uint32_t)(dist_km * 1000.0);
    out_summary->energy_dwh = (uint32_t)(total_wh * 10.0f);
    out_summary->max_speed_dkmh = (uint16_t)(max_speed * 10.0f);
    out_summary->avg_speed_dkmh = (uint16_t)(avg_speed * 10.0f);
    out_summary->max_current_da = (uint16_t)(max_curr * 10.0f);
    out_summary->max_power_w = (uint16_t)max_pwr;
    out_summary->max_temp_fet_dc = (int16_t)(max_t_fet * 10.0f);
    out_summary->max_temp_mot_dc = (int16_t)(max_t_mot * 10.0f);
    out_summary->min_voltage_dv = (min_volt < 500.0f) ? (uint16_t)(min_volt * 100.0f) : 0;
    out_summary->max_voltage_dv = (uint16_t)(max_volt * 100.0f);

    return (samples > 0);
}

