package com.ebiketerm.companion.model

data class BikeSettings(
    val thrSrc: Int = 0,               // 0=Display (CAN), 1=ADC at Lower, 2=Вимкнено / at VESC
    val speedSrc: Int = 1,             // 1=VESC, 2=Sensor, 3=Hybrid
    val vescBtOn: Boolean = false,
    val lowerBtOn: Boolean = true,
    val portalOn: Boolean = false,
    val autolightOn: Boolean = false,
    val autoThrFallback: Boolean = false,
    val pasMagnets: Int = 12,
    val wheelDiamMm: Int = 735,
    val motorPoles: Int = 102,
    val thrMin: Int = 1000,
    val thrMax: Int = 3000,
    val thrDeadband: Int = 40,
    val brkMin: Int = 1000,
    val brkMax: Int = 3000,
    val brkDeadband: Int = 40,
    val calibActive: Boolean = false,
    val hornActive: Boolean = false,
    val envSrc: Int = 0,               // 0=Auto (Disp->Lower), 1=Display, 2=Lower, 3=Mean
    val wifiStaOn: Boolean = false,    // Home Wi-Fi STA / Dev debug mode
    val reverseEnabled: Boolean = false, // Дозвіл режиму заднього ходу (MODE_R)
    val wifiStaKeep: Boolean = false   // Зберігати Wi-Fi STA після ребуту
) {
    companion object {
        const val KEY_THR_SRC = 1
        const val KEY_VESC_BT = 2
        const val KEY_AUTOLIGHT = 3
        const val KEY_PORTAL = 4
        const val KEY_BRAKE_SIG = 5
        const val KEY_TURN = 6
        const val KEY_SPEED_SRC = 7
        const val KEY_PAS_PULSES_PER_REV = 8
        const val KEY_LOWER_THR_MIN = 10
        const val KEY_LOWER_THR_MAX = 11
        const val KEY_LOWER_THR_DB = 12
        const val KEY_LOWER_BRK_MIN = 13
        const val KEY_LOWER_BRK_MAX = 14
        const val KEY_LOWER_BRK_DB = 15
        const val KEY_LOWER_CALIB_SAVE = 16
        const val KEY_CALIB_ACTIVE = 17
        const val KEY_LOWER_BT = 18
        const val KEY_AUTO_THR_FALLBACK = 19
        const val KEY_WHEEL_DIAM_MM = 20
        const val KEY_MOTOR_POLES = 21
        const val KEY_ENV_SRC = 22
        const val KEY_WIFI_STA = 23
        const val KEY_RTC_EPOCH = 24
        const val KEY_WIFI_STA_KEEP = 25
        const val KEY_REVERSE_EN = 26
    }
}
