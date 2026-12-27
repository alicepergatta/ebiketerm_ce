package com.ebiketerm.companion.model

data class VehicleTelemetry(
    val isConnected: Boolean = true,
    val isBonded: Boolean = false,
    val lowerOnline: Boolean = true,
    val vescOnline: Boolean = true,
    val portalActive: Boolean = false,
    val vescBtActive: Boolean = false,

    // Time & Date from RTC (local with TZ/DST) + GPS + Wi-Fi STA + Hall BT_BTN
    val clockHour: Int = 0,
    val clockMin: Int = 0,
    val clockSec: Int = 0,
    val rtcDate: Int = 0,
    val rtcMonth: Int = 0,             // 0 = RTC unavailable
    val rtcYear: Int = 0,              // 26 = 2026
    val rtcDow: Int = 0,               // 1=Пн .. 7=Нд
    val gpsState: Int = 0,             // 0=NA, 1=NO_FIX, 2=OK
    val gpsSats: Int = 0,
    val wifiStaOn: Boolean = false,
    val wifiStaIpOk: Boolean = false,
    val wifiStaIp: String = "",
    val btBtnPressed: Boolean = false,

    // Dynamics & Power
    val speedKmh: Float = 0.0f,
    val maxSpeedKmh: Float = 0.0f,
    val motorCurrentA: Float = 0.0f,
    val powerW: Int = 0,
    val erpm: Long = 0,
    val duty: Float = 0.0f,
    val rideMode: Int = 1, // 0=N, 1..5, 6=R (Reverse)

    // Battery
    val voltageV: Float = 41.6f,
    val socPercent: Int = 85,
    val currentInA: Float = 0.0f,
    val whUsed: Int = 0,
    val energyWhKm: Float = 14.5f,

    // Odometry & Time
    val tripDistanceKm: Float = 0.40f,
    val totalOdoKm: Float = 142.5f,
    val tripMinutes: Int = 0,
    val tripSeconds: Int = 0,

    // Thermals & Environment
    val tempMosfetC: Float = 27.1f,
    val tempMotorC: Float = 20.0f,
    val tempAmbientC: Float = 0.0f,
    val humidityPct: Int = 0,
    val pressureHpa: Float = 0.0f,
    val ambientLux: Float = 0.0f,
    val envValid: Boolean = false,
    val luxValid: Boolean = false,
    val envSrcActive: Int = 0, // 0=none, 1=Display [D], 2=Lower [L], 3=Mean [M]
    val envLwrValid: Boolean = false,
    val tempLwrC: Float = 0.0f,
    val pressLwrHpa: Float = 0.0f,
    val humLwrPct: Int = 0,
    val envDispValid: Boolean = false,
    val tempDispC: Float = 0.0f,
    val pressDispHpa: Float = 0.0f,
    val humDispPct: Int = 0,

    // Indicators (Mirrors EBT_IND_* flags from ebt_enums.h / ui.cpp)
    val headlightOn: Boolean = false,
    val highBeamOn: Boolean = false,
    val brakeActive: Boolean = false,
    val hornActive: Boolean = false,
    val pasActive: Boolean = false,
    val fieldWeakeningActive: Boolean = false,
    val turnLeftOn: Boolean = false,
    val turnRightOn: Boolean = false,

    // Fault code (0=OK, 1..10, 100=NO VESC, 101=SPD SENS, 102=NO SD CARD, 103=SD ERR)
    val faultCode: Int = 0,

    // Controls ADC (Diagnostic)
    val thrRaw: Int = 0,
    val thrPct: Float = 0.0f,
    val brkRaw: Int = 0,
    val brkPct: Float = 0.0f,

    // Diagnostics & Performance Metrics
    val latencyMs: Long = 0L,
    val appFps: Float = 60.0f,
    val appFreeMemMb: Float = 0.0f,
    val lowerCpuPct: Float = 0.0f,
    val lowerHeapFreeKb: Int = 0,
    val lowerCanBusErr: Long = 0L,
    val isLiveMode: Boolean = true
) {
    val isHazardOn: Boolean
        get() = turnLeftOn && turnRightOn

    val isReverse: Boolean
        get() = rideMode == 6

    val rtcValid: Boolean
        get() = rtcMonth in 1..12 && rtcDate in 1..31

    val rtcDateFormatted: String
        get() {
            if (!rtcValid) return "--.--.--"
            val dowUa = when (rtcDow) {
                1 -> "Пн"; 2 -> "Вт"; 3 -> "Ср"; 4 -> "Чт"; 5 -> "Пт"; 6 -> "Сб"; 7 -> "Нд"
                else -> ""
            }
            return "%02d.%02d.20%02d %s".format(rtcDate, rtcMonth, rtcYear, dowUa).trim()
        }

    val gpsStatusText: String
        get() = when (gpsState) {
            2 -> if (gpsSats > 0) "OK ($gpsSats)" else "OK"
            1 -> "NO FIX"
            else -> "NA"
        }

    val rideModeName: String
        get() = when (rideMode) {
            0 -> "MODE  N"
            6 -> "MODE  R"
            1 -> "MODE  1 (ECO)"
            2 -> "MODE  2 (25K)"
            3 -> "MODE  3 (TOUR)"
            4 -> "MODE  4 (SPORT)"
            5 -> "MODE  5 (BOOST)"
            else -> "MODE  $rideMode"
        }

    val faultString: String
        get() = when (faultCode) {
            0 -> "OK"
            1 -> "OVERVOLT"
            2 -> "UNDERVOLT"
            3 -> "DRV FAULT"
            4 -> "OVERCURR"
            5 -> "FET HOT"
            6 -> "MOT HOT"
            7 -> "GATE HI"
            8 -> "GATE LO"
            9 -> "MCU UVLO"
            10 -> "WATCHDOG"
            100 -> "NO VESC"
            101 -> "SPD SENS"
            102 -> "NO SD CARD"
            103 -> "SD ERR"
            else -> "FAULT ($faultCode)"
        }
}
