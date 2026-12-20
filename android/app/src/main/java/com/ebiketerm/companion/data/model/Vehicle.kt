package com.ebiketerm.companion.data.model

data class Vehicle(
    val id: String,                  // Unique ID / UUID (e.g. from VESC or auto-generated)
    val name: String,                // Display name (e.g. "Stealth Bomber 72V")
    val model: String,               // Vehicle model description
    val vescUuid: String = "",       // Hardware UUID of bound VESC (e.g. "3A:00:59:00:18:51:34:30:37:35:37:39")
    val totalOdoKm: Double = 0.0,    // Total lifetime odometer in km
    val batteryCells: Int = 14,      // Number of cells in series (e.g. 14S, 20S)
    val batteryMinV: Float = 3.0f,
    val batteryMaxV: Float = 4.2f,
    val lastSyncTime: Long = System.currentTimeMillis(),
    val isPrimary: Boolean = false
) {
    val totalNominalVoltage: Float
        get() = batteryCells * 3.7f

    val totalMaxVoltage: Float
        get() = batteryCells * batteryMaxV
}
