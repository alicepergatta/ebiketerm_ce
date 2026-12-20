#pragma once
#include <stdint.h>

struct SysMetrics {
    float cpu_pct;          // 0.0 - 100.0%
    uint32_t heap_free;     // bytes
    uint32_t heap_min;      // min free heap ever
    uint32_t heap_int;      // internal RAM free
    uint32_t uptime_s;      // seconds
    uint32_t can_tx_err;    // TWAI error counter
    uint32_t can_rx_err;
    uint32_t can_bus_err;
    uint32_t can_rx_missed;
    float sd_free_mb;
};

SysMetrics sys_metrics_get(void);
