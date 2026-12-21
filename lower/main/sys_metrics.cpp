#include "sys_metrics.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "sd_storage.h"
#include "can_link.h"
#include "ebt_enums.h"
#include "build_info.h"
#include "ebt_edition.h"
#include "driver/twai.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static float s_cpu_pct  = 0.0f;
static float s_cpu0_pct = 0.0f;
static float s_cpu1_pct = 0.0f;
static uint32_t s_task_count = 0;

struct TaskSample {
    TaskHandle_t handle;
    char name[configMAX_TASK_NAME_LEN];
    int core;
    UBaseType_t prio;
    uint32_t stack_hwm_b;
    uint32_t runtime;
    float cpu_pct;
};

static TaskSample *s_prev_tasks = NULL;
static UBaseType_t s_prev_task_count = 0;
static uint32_t s_prev_total_runtime = 0;
static int64_t s_last_calc_time = 0;
static SemaphoreHandle_t s_metrics_mux = NULL;

static inline float clamp_pct(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 100.0f) return 100.0f;
    return v;
}

static void update_cpu_usage_locked(bool force)
{
    int64_t now = esp_timer_get_time();
    if (!force && s_last_calc_time != 0 && (now - s_last_calc_time < 200000)) {
        return;
    }
    s_last_calc_time = now;

    UBaseType_t n = uxTaskGetNumberOfTasks();
    s_task_count = (uint32_t)n;
    if (n == 0) return;

    // Невеликий запас (+4), якщо між викликами з'явиться задача
    UBaseType_t alloc_n = n + 4;
    TaskStatus_t *raw = (TaskStatus_t *)malloc(alloc_n * sizeof(TaskStatus_t));
    TaskSample *cur = (TaskSample *)malloc(alloc_n * sizeof(TaskSample));
    if (!raw || !cur) {
        if (raw) free(raw);
        if (cur) free(cur);
        return;
    }

    uint32_t total_runtime = 0;
    UBaseType_t count = uxTaskGetSystemState(raw, alloc_n, &total_runtime);
    s_task_count = (uint32_t)count;

    uint32_t delta_total = (s_prev_tasks && total_runtime > s_prev_total_runtime)
                           ? (total_runtime - s_prev_total_runtime) : 0;

    uint32_t delta_idle0 = 0;
    uint32_t delta_idle1 = 0;
    bool have_idle0 = false;
    bool have_idle1 = false;

    for (UBaseType_t i = 0; i < count; i++) {
        cur[i].handle = raw[i].xHandle;
        strlcpy(cur[i].name, raw[i].pcTaskName ? raw[i].pcTaskName : "?", sizeof(cur[i].name));
        BaseType_t aff = xTaskGetCoreID(raw[i].xHandle);
        cur[i].core = (aff == 0 || aff == 1) ? (int)aff : -1;
        cur[i].prio = raw[i].uxCurrentPriority;
        // В ESP-IDF FreeRTOS StackType_t = uint8_t (1 байт)
        cur[i].stack_hwm_b = (uint32_t)(raw[i].usStackHighWaterMark * sizeof(StackType_t));
        cur[i].runtime = raw[i].ulRunTimeCounter;
        cur[i].cpu_pct = 0.0f;

        if (delta_total > 0) {
            for (UBaseType_t j = 0; j < s_prev_task_count; j++) {
                if (s_prev_tasks[j].handle == raw[i].xHandle) {
                    if (raw[i].ulRunTimeCounter >= s_prev_tasks[j].runtime) {
                        uint32_t d = raw[i].ulRunTimeCounter - s_prev_tasks[j].runtime;
                        cur[i].cpu_pct = clamp_pct((float)d * 100.0f / (float)delta_total);
                        if (strcmp(cur[i].name, "IDLE0") == 0) {
                            delta_idle0 = d;
                            have_idle0 = true;
                        } else if (strcmp(cur[i].name, "IDLE1") == 0) {
                            delta_idle1 = d;
                            have_idle1 = true;
                        } else if (strncmp(cur[i].name, "IDLE", 4) == 0) {
                            if (cur[i].core == 0) { delta_idle0 += d; have_idle0 = true; }
                            else if (cur[i].core == 1) { delta_idle1 += d; have_idle1 = true; }
                        }
                    }
                    break;
                }
            }
        }
    }

    if (delta_total > 0) {
        if (have_idle0) {
            s_cpu0_pct = clamp_pct(100.0f - ((float)delta_idle0 * 100.0f / (float)delta_total));
        }
        if (have_idle1) {
            s_cpu1_pct = clamp_pct(100.0f - ((float)delta_idle1 * 100.0f / (float)delta_total));
        }
        if (have_idle0 && have_idle1) {
            s_cpu_pct = clamp_pct((s_cpu0_pct + s_cpu1_pct) * 0.5f);
        } else {
            uint32_t d_idle = delta_idle0 + delta_idle1;
            float idle_pct = ((float)d_idle / (float)portNUM_PROCESSORS) * 100.0f / (float)delta_total;
            s_cpu_pct = clamp_pct(100.0f - idle_pct);
        }
    }

    free(raw);
    if (s_prev_tasks) free(s_prev_tasks);
    s_prev_tasks = cur;
    s_prev_task_count = count;
    s_prev_total_runtime = total_runtime;
}

static void ensure_mux(void)
{
    if (!s_metrics_mux) {
        s_metrics_mux = xSemaphoreCreateMutex();
    }
}

SysMetrics sys_metrics_get(void)
{
    ensure_mux();
    if (s_metrics_mux && xSemaphoreTake(s_metrics_mux, pdMS_TO_TICKS(25)) == pdTRUE) {
        update_cpu_usage_locked(false);
        xSemaphoreGive(s_metrics_mux);
    }

    SysMetrics m = {};
    m.cpu_pct      = s_cpu_pct;
    m.cpu0_pct     = s_cpu0_pct;
    m.cpu1_pct     = s_cpu1_pct;
    m.heap_free    = esp_get_free_heap_size();
    m.heap_min     = esp_get_minimum_free_heap_size();
    m.heap_int     = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    m.heap_int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    m.psram_free   = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    m.psram_min    = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    m.task_count   = s_task_count;
    m.uptime_s     = (uint32_t)(esp_timer_get_time() / 1000000ULL);

    twai_status_info_t twai_info = {};
    if (twai_get_status_info(&twai_info) == ESP_OK) {
        m.can_tx_err    = twai_info.tx_error_counter;
        m.can_rx_err    = twai_info.rx_error_counter;
        m.can_bus_err   = twai_info.bus_error_count;
        m.can_rx_missed = twai_info.rx_missed_count;
    }

    if (sd_mounted()) {
        m.sd_free_mb = (float)sd_free_bytes() / (1024.0f * 1024.0f);
    } else {
        m.sd_free_mb = 0.0f;
    }

    return m;
}

static int cmp_task_cpu_desc(const void *a, const void *b)
{
    const TaskSample *ta = (const TaskSample *)a;
    const TaskSample *tb = (const TaskSample *)b;
    if (tb->cpu_pct > ta->cpu_pct) return 1;
    if (tb->cpu_pct < ta->cpu_pct) return -1;
    return (int)tb->prio - (int)ta->prio;
}

size_t sys_metrics_format_top_text(char *buf, size_t buf_sz)
{
    if (!buf || buf_sz == 0) return 0;
    SysMetrics m = sys_metrics_get();

    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, (pos < buf_sz) ? buf_sz - pos : 0,
        "=== SYSTEM RESOURCES (%s [%s], up=%lu s, rst=%s) ===\r\n"
        "CPU:   Total %.1f%% | Core0 %.1f%% | Core1 %.1f%% | Tasks: %lu\r\n"
        "RAM:   Internal %lu B (min %lu B) | PSRAM %lu B (min %lu B)\r\n"
        "HEAP:  Total %lu B (min %lu B) | SD: %s (%.1f MB free)\r\n"
        "CAN:   tx_err=%lu rx_err=%lu bus_err=%lu rx_missed=%lu | Disp: %s (up=%lus, rst=%s)\r\n"
        "--- TASKS (sorted by CPU%%) ---\r\n"
        "%-16s %4s %4s %6s %9s\r\n",
        EBT_BUILD_STR, ebt_edition_tag(), (unsigned long)m.uptime_s,
        ebt_reset_reason_str((uint8_t)esp_reset_reason()),
        m.cpu_pct, m.cpu0_pct, m.cpu1_pct, (unsigned long)m.task_count,
        (unsigned long)m.heap_int, (unsigned long)m.heap_int_min,
        (unsigned long)m.psram_free, (unsigned long)m.psram_min,
        (unsigned long)m.heap_free, (unsigned long)m.heap_min,
        sd_mounted() ? "OK" : "none", m.sd_free_mb,
        (unsigned long)m.can_tx_err, (unsigned long)m.can_rx_err,
        (unsigned long)m.can_bus_err, (unsigned long)m.can_rx_missed,
        screen_online() ? "ONLINE" : "OFFLINE",
        (unsigned long)display_uptime_s(), ebt_reset_reason_str(display_reset_reason()),
        "TASK", "CORE", "PRIO", "CPU%", "STACK_MIN");

    ensure_mux();
    if (s_metrics_mux && xSemaphoreTake(s_metrics_mux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_prev_tasks && s_prev_task_count > 0) {
            TaskSample *copy = (TaskSample *)malloc(s_prev_task_count * sizeof(TaskSample));
            UBaseType_t cnt = s_prev_task_count;
            if (copy) {
                memcpy(copy, s_prev_tasks, cnt * sizeof(TaskSample));
                xSemaphoreGive(s_metrics_mux);

                qsort(copy, cnt, sizeof(TaskSample), cmp_task_cpu_desc);
                for (UBaseType_t i = 0; i < cnt && pos + 64 < buf_sz; i++) {
                    char core_s[4];
                    if (copy[i].core == 0) strcpy(core_s, "0");
                    else if (copy[i].core == 1) strcpy(core_s, "1");
                    else strcpy(core_s, "*");
                    pos += (size_t)snprintf(buf + pos, buf_sz - pos,
                        "%-16s %4s %4u %5.1f%% %7lu B\r\n",
                        copy[i].name, core_s, (unsigned)copy[i].prio,
                        copy[i].cpu_pct, (unsigned long)copy[i].stack_hwm_b);
                }
                free(copy);
                return pos;
            }
        }
        xSemaphoreGive(s_metrics_mux);
    }
    return pos;
}

size_t sys_metrics_format_top_json(char *buf, size_t buf_sz)
{
    if (!buf || buf_sz == 0) return 0;
    SysMetrics m = sys_metrics_get();

    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, (pos < buf_sz) ? buf_sz - pos : 0,
        "{\"build\":\"%s\",\"edition\":\"%s\",\"uptime_s\":%lu,\"rst\":\"%s\","
        "\"cpu_pct\":%.1f,\"cpu0_pct\":%.1f,\"cpu1_pct\":%.1f,\"task_count\":%lu,"
        "\"heap_free\":%lu,\"heap_min\":%lu,\"heap_int\":%lu,\"heap_int_min\":%lu,"
        "\"psram_free\":%lu,\"psram_min\":%lu,\"sd_mounted\":%s,\"sd_free_mb\":%.1f,"
        "\"can\":{\"tx_err\":%lu,\"rx_err\":%lu,\"bus_err\":%lu,\"rx_missed\":%lu},"
        "\"display\":{\"online\":%s,\"uptime_s\":%lu,\"rst\":\"%s\",\"bl\":%u,\"build\":\"%s\"},"
        "\"tasks\":[",
        EBT_BUILD_STR, ebt_edition_tag(), (unsigned long)m.uptime_s,
        ebt_reset_reason_str((uint8_t)esp_reset_reason()),
        m.cpu_pct, m.cpu0_pct, m.cpu1_pct, (unsigned long)m.task_count,
        (unsigned long)m.heap_free, (unsigned long)m.heap_min,
        (unsigned long)m.heap_int, (unsigned long)m.heap_int_min,
        (unsigned long)m.psram_free, (unsigned long)m.psram_min,
        sd_mounted() ? "true" : "false", m.sd_free_mb,
        (unsigned long)m.can_tx_err, (unsigned long)m.can_rx_err,
        (unsigned long)m.can_bus_err, (unsigned long)m.can_rx_missed,
        screen_online() ? "true" : "false", (unsigned long)display_uptime_s(),
        ebt_reset_reason_str(display_reset_reason()), (unsigned)display_brightness_pct(),
        display_version_received() ? display_version_str() : "unknown");

    ensure_mux();
    if (s_metrics_mux && xSemaphoreTake(s_metrics_mux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_prev_tasks && s_prev_task_count > 0) {
            TaskSample *copy = (TaskSample *)malloc(s_prev_task_count * sizeof(TaskSample));
            UBaseType_t cnt = s_prev_task_count;
            if (copy) {
                memcpy(copy, s_prev_tasks, cnt * sizeof(TaskSample));
                xSemaphoreGive(s_metrics_mux);

                qsort(copy, cnt, sizeof(TaskSample), cmp_task_cpu_desc);
                for (UBaseType_t i = 0; i < cnt && pos + 96 < buf_sz; i++) {
                    pos += (size_t)snprintf(buf + pos, buf_sz - pos,
                        "%s{\"name\":\"%s\",\"core\":%d,\"prio\":%u,\"cpu\":%.1f,\"stack_min\":%lu}",
                        (i > 0) ? "," : "",
                        copy[i].name, copy[i].core, (unsigned)copy[i].prio,
                        copy[i].cpu_pct, (unsigned long)copy[i].stack_hwm_b);
                }
                free(copy);
                if (pos + 3 < buf_sz) {
                    buf[pos++] = ']';
                    buf[pos++] = '}';
                    buf[pos] = '\0';
                }
                return pos;
            }
        }
        xSemaphoreGive(s_metrics_mux);
    }
    if (pos + 3 < buf_sz) {
        buf[pos++] = ']';
        buf[pos++] = '}';
        buf[pos] = '\0';
    }
    return pos;
}
