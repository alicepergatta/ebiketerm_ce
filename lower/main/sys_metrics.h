#pragma once
#include <stdint.h>
#include <stddef.h>

struct SysMetrics {
    float cpu_pct;          // 0.0 - 100.0% (total across both cores)
    float cpu0_pct;         // 0.0 - 100.0% (Core 0: Wi-Fi, BLE, I2C, SD, portal)
    float cpu1_pct;         // 0.0 - 100.0% (Core 1: realtime CAN, 500 Hz drive)
    uint32_t heap_free;     // total free heap (internal + PSRAM), bytes
    uint32_t heap_min;      // min total free heap ever, bytes
    uint32_t heap_int;      // internal SRAM free, bytes
    uint32_t heap_int_min;  // min internal SRAM free ever, bytes
    uint32_t psram_free;    // external PSRAM free, bytes
    uint32_t psram_min;     // min external PSRAM free ever, bytes
    uint32_t task_count;    // active FreeRTOS task count
    uint32_t uptime_s;      // seconds
    uint32_t can_tx_err;    // TWAI error counter
    uint32_t can_rx_err;
    uint32_t can_bus_err;
    uint32_t can_rx_missed;
    float sd_free_mb;
};

SysMetrics sys_metrics_get(void);

// Повний текстовий звіт ресурсів + таблиця задач (для CLI / Telnet 'top')
size_t sys_metrics_format_top_text(char *buf, size_t buf_sz);

// JSON-звіт ресурсів + масив задач (для HTTP GET /api/sys)
size_t sys_metrics_format_top_json(char *buf, size_t buf_sz);
