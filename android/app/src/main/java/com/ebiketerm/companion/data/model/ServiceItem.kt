package com.ebiketerm.companion.data.model

enum class ServiceCategory {
    CHAIN,
    BRAKES,
    SUSPENSION,
    TIRES,
    BATTERY,
    GENERAL
}

data class ServiceItem(
    val id: Long = 0,
    val vehicleId: String,
    val category: ServiceCategory,
    val title: String,
    val description: String,
    val intervalKm: Double,          // Target interval in km
    val lastServiceOdoKm: Double,    // Vehicle ODO when last serviced
    val lastServiceDate: Long,       // Timestamp of last service
    val warningThresholdPct: Float = 0.85f // Threshold to show warning (85%)
) {
    fun currentKm(currentOdo: Double): Double {
        val traveled = currentOdo - lastServiceOdoKm
        return if (traveled < 0) 0.0 else traveled
    }

    fun remainingKm(currentOdo: Double): Double {
        val rem = intervalKm - currentKm(currentOdo)
        return if (rem < 0) 0.0 else rem
    }

    fun progress(currentOdo: Double): Float {
        if (intervalKm <= 0) return 0f
        val p = (currentKm(currentOdo) / intervalKm).toFloat()
        return p.coerceIn(0f, 1.5f)
    }

    fun isOverdue(currentOdo: Double): Boolean = currentKm(currentOdo) >= intervalKm

    fun isWarning(currentOdo: Double): Boolean {
        val p = progress(currentOdo)
        return p >= warningThresholdPct && !isOverdue(currentOdo)
    }
}

data class ServiceHistoryRecord(
    val id: Long = 0,
    val vehicleId: String,
    val serviceItemId: Long,
    val serviceTitle: String,
    val odoKm: Double,
    val date: Long = System.currentTimeMillis(),
    val notes: String = "",
    val costUah: Double = 0.0
)
