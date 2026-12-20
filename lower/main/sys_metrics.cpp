#include "sys_metrics.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "sd_storage.h"
#include "driver/twai.h"
#include <string.h>
#include <stdlib.h>

static float s_cpu_pct = 0.0f;
static TaskStatus_t *s_prev_tasks = NULL;
static UBaseType_t s_prev_task_count = 0;
static uint32_t s_prev_total_runtime = 0;
static int64_t s_last_calc_time = 0;
static SemaphoreHandle_t s_metrics_mux = NULL;

static void update_cpu_usage(void)
{
    if (!s_metrics_mux) {
        s_metrics_mux = xSemaphoreCreateMutex();
    }
    if (s_metrics_mux && xSemaphoreTake(s_metrics_mux, pdMS_TO_TICKS(20)) != pdTRUE) {
        return;
    }

    int64_t now = esp_timer_get_time();
    // Update at most once per 200 ms to minimize overhead
    if (s_last_calc_time != 0 && (now - s_last_calc_time < 200000)) {
        if (s_metrics_mux) xSemaphoreGive(s_metrics_mux);
        return;
    }
    s_last_calc_time = now;

    UBaseType_t task_count = uxTaskGetNumberOfTasks();
    TaskStatus_t *task_array = (TaskStatus_t *)malloc(task_count * sizeof(TaskStatus_t));
    if (!task_array) {
        if (s_metrics_mux) xSemaphoreGive(s_metrics_mux);
        return;
    }

    uint32_t total_runtime = 0;
    task_count = uxTaskGetSystemState(task_array, task_count, &total_runtime);

    if (s_prev_tasks != NULL && total_runtime > s_prev_total_runtime) {
        uint32_t delta_total = total_runtime - s_prev_total_runtime;
        uint32_t delta_idle = 0;

        for (UBaseType_t i = 0; i < task_count; i++) {
            if (strncmp(task_array[i].pcTaskName, "IDLE", 4) == 0) {
                for (UBaseType_t j = 0; j < s_prev_task_count; j++) {
                    if (s_prev_tasks[j].xHandle == task_array[i].xHandle) {
                        if (task_array[i].ulRunTimeCounter >= s_prev_tasks[j].ulRunTimeCounter) {
                            delta_idle += (task_array[i].ulRunTimeCounter - s_prev_tasks[j].ulRunTimeCounter);
                        }
                        break;
                    }
                }
            }
        }

        if (delta_total > 0) {
            // На SMP (2 ядра) сума IDLE0+IDLE1 може досягати portNUM_PROCESSORS * delta_total
            float idle_pct = ((float)delta_idle / (float)portNUM_PROCESSORS) * 100.0f / (float)delta_total;
            if (idle_pct > 100.0f) idle_pct = 100.0f;
            s_cpu_pct = 100.0f - idle_pct;
            if (s_cpu_pct < 0.0f) s_cpu_pct = 0.0f;
            if (s_cpu_pct > 100.0f) s_cpu_pct = 100.0f;
        }
    }

    if (s_prev_tasks) free(s_prev_tasks);
    s_prev_tasks = task_array;
    s_prev_task_count = task_count;
    s_prev_total_runtime = total_runtime;

    if (s_metrics_mux) xSemaphoreGive(s_metrics_mux);
}

SysMetrics sys_metrics_get(void)
{
    update_cpu_usage();

    SysMetrics m = {};
    m.cpu_pct = s_cpu_pct;
    m.heap_free = esp_get_free_heap_size();
    m.heap_min = esp_get_minimum_free_heap_size();
    m.heap_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    m.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);

    twai_status_info_t twai_info = {};
    if (twai_get_status_info(&twai_info) == ESP_OK) {
        m.can_tx_err = twai_info.tx_error_counter;
        m.can_rx_err = twai_info.rx_error_counter;
        m.can_bus_err = twai_info.bus_error_count;
        m.can_rx_missed = twai_info.rx_missed_count;
    }

    if (sd_mounted()) {
        m.sd_free_mb = (float)sd_free_bytes() / (1024.0f * 1024.0f);
    } else {
        m.sd_free_mb = 0.0f;
    }

    return m;
}
