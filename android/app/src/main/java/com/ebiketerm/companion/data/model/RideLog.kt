package com.ebiketerm.companion.data.model

data class RideLog(
    val id: Long = 0,
    val vehicleId: String,
    val filename: String,           // e.g. "20261017_032807.csv"
    val dateStr: String,            // Formatted date
    val durationSec: Int,           // Total ride duration in seconds
    val distanceKm: Double,         // Total distance in km
    val energyWh: Double,           // Total Wh consumed
    val whPerKm: Double,            // Efficiency Wh/km
    val maxSpeedKmh: Double,        // Peak speed
    val avgSpeedKmh: Double,        // Average speed
    val maxCurrentA: Double,        // Peak motor current
    val maxPowerW: Double,          // Peak power
    val maxTempFet: Double,         // Peak MOSFET temp
    val maxTempMotor: Double,       // Peak Motor temp
    val minVoltageV: Double,        // Minimum battery voltage observed (sag)
    val maxVoltageV: Double,        // Max voltage observed
    val sampleCount: Int,           // Number of data points
    val importedAt: Long = System.currentTimeMillis()
)
