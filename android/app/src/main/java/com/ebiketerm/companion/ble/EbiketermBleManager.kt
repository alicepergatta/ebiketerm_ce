package com.ebiketerm.companion.ble

import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCharacteristic
import android.content.Context
import android.os.Build
import android.util.Log
import com.ebiketerm.companion.model.BikeSettings
import com.ebiketerm.companion.model.VehicleTelemetry
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import no.nordicsemi.android.ble.BleManager
import no.nordicsemi.android.ble.data.Data
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID

sealed class BleLogEvent {
    data class FileInfo(val index: Int, val total: Int, val sizeBytes: Long, val filename: String) : BleLogEvent()
    data class ListEnd(val total: Int) : BleLogEvent()
    data class Summary(val summary: BleRideLogSummary) : BleLogEvent()
    data class Error(val code: Int) : BleLogEvent()
}

data class BleRideLogSummary(
    val filename: String,
    val durationSec: Int,
    val sampleCount: Int,
    val distanceKm: Double,
    val energyWh: Double,
    val whPerKm: Double,
    val maxSpeedKmh: Double,
    val avgSpeedKmh: Double,
    val maxCurrentA: Double,
    val maxPowerW: Double,
    val maxTempFet: Double,
    val maxTempMotor: Double,
    val minVoltageV: Double,
    val maxVoltageV: Double
)

enum class BleAuthState {
    DISCONNECTED,
    CONNECTING,
    AUTHENTICATING,
    PIN_REQUIRED,
    AUTHORIZED,
    REJECTED_MOVING,
    BLACKLISTED,
    FAILED
}

class EbiketermBleManager(private val context: Context) : BleManager(context) {

    companion object {
        private const val TAG = "EbiketermBleManager"

        // UUID 0xEB70 base: 0000eb70-0000-1000-8000-00805f9b34fb
        val SERVICE_UUID: UUID = UUID.fromString("0000eb70-0000-1000-8000-00805f9b34fb")
        val TELEMETRY_CHAR_UUID: UUID = UUID.fromString("0000eb71-0000-1000-8000-00805f9b34fb")
        val CONTROL_CHAR_UUID: UUID = UUID.fromString("0000eb72-0000-1000-8000-00805f9b34fb")
        val AUTH_CHAR_UUID: UUID = UUID.fromString("0000eb73-0000-1000-8000-00805f9b34fb")
        val SETTINGS_CHAR_UUID: UUID = UUID.fromString("0000eb74-0000-1000-8000-00805f9b34fb")
        val LOGS_CHAR_UUID: UUID = UUID.fromString("0000eb75-0000-1000-8000-00805f9b34fb")
    }

    private var telemetryChar: BluetoothGattCharacteristic? = null
    private var controlChar: BluetoothGattCharacteristic? = null
    private var authChar: BluetoothGattCharacteristic? = null
    private var settingsChar: BluetoothGattCharacteristic? = null
    private var logsChar: BluetoothGattCharacteristic? = null

    val logEventsFlow = MutableSharedFlow<BleLogEvent>(extraBufferCapacity = 64)

    private val _connectionState = MutableStateFlow(false)
    val connectionState: StateFlow<Boolean> = _connectionState.asStateFlow()

    private val _authState = MutableStateFlow(BleAuthState.DISCONNECTED)
    val authState: StateFlow<BleAuthState> = _authState.asStateFlow()

    private val _telemetryFlow = MutableStateFlow(VehicleTelemetry(isConnected = false, isLiveMode = false))
    val telemetryFlow: StateFlow<VehicleTelemetry> = _telemetryFlow.asStateFlow()

    private val _settingsFlow = MutableStateFlow(BikeSettings())
    val settingsFlow: StateFlow<BikeSettings> = _settingsFlow.asStateFlow()

    private var lastPacketTime = 0L
    private var smoothedIntervalMs = 50f

    override fun getGattCallback(): BleManagerGattCallback {
        return object : BleManagerGattCallback() {
            override fun isRequiredServiceSupported(gatt: BluetoothGatt): Boolean {
                val service = gatt.getService(SERVICE_UUID)
                if (service == null) {
                    Log.w(TAG, "Service 0xEB70 not found")
                    return false
                }
                telemetryChar = service.getCharacteristic(TELEMETRY_CHAR_UUID)
                controlChar = service.getCharacteristic(CONTROL_CHAR_UUID)
                authChar = service.getCharacteristic(AUTH_CHAR_UUID)
                settingsChar = service.getCharacteristic(SETTINGS_CHAR_UUID)
                logsChar = service.getCharacteristic(LOGS_CHAR_UUID)

                val ok = telemetryChar != null && controlChar != null && authChar != null
                Log.i(TAG, "Service discovery: telemetry=${telemetryChar != null}, control=${controlChar != null}, auth=${authChar != null}, settings=${settingsChar != null}, logs=${logsChar != null}")
                return ok
            }

            override fun initialize() {
                requestMtu(247).enqueue()
                requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH).enqueue()

                // Setup Auth notification callback
                setNotificationCallback(authChar).with { _, data ->
                    onAuthDataReceived(data)
                }
                enableNotifications(authChar).enqueue()

                // Setup Settings notification callback (read happens AFTER AUTH_OK!)
                if (settingsChar != null) {
                    setNotificationCallback(settingsChar).with { _, data ->
                        onSettingsDataReceived(data)
                    }
                    enableNotifications(settingsChar).enqueue()
                }

                // Setup Logs notification callback
                if (logsChar != null) {
                    setNotificationCallback(logsChar).with { _, data ->
                        onLogsDataReceived(data)
                    }
                    enableNotifications(logsChar).enqueue()
                }

                // Setup Telemetry notification callback
                setNotificationCallback(telemetryChar).with { _, data ->
                    onTelemetryDataReceived(data)
                }
                enableNotifications(telemetryChar).enqueue()
            }

            override fun onServicesInvalidated() {
                telemetryChar = null
                controlChar = null
                authChar = null
                settingsChar = null
                logsChar = null
                _connectionState.value = false
                // Зберігаємо термінальні помилки авторизації, поки користувач не закриє діалог!
                val curAuth = _authState.value
                if (curAuth != BleAuthState.REJECTED_MOVING &&
                    curAuth != BleAuthState.BLACKLISTED &&
                    curAuth != BleAuthState.FAILED) {
                    _authState.value = BleAuthState.DISCONNECTED
                }
                _telemetryFlow.value = _telemetryFlow.value.copy(
                    isConnected = false,
                    isLiveMode = false,
                    isBonded = false,
                    lowerOnline = false,
                    vescOnline = false,
                    speedKmh = 0f,
                    powerW = 0,
                    motorCurrentA = 0f,
                    erpm = 0L,
                    duty = 0f
                )
            }

            override fun onDeviceReady() {
                super.onDeviceReady()
                _connectionState.value = true
                Log.i(TAG, "BLE connected & GATT ready. Initiating Auth Handshake...")
                initiateAuthHandshake()
            }
        }
    }

    private fun tokenPrefsKey(): String {
        val mac = bluetoothDevice?.address
        return if (!mac.isNullOrBlank()) "bond_token_$mac" else "bond_token"
    }

    fun dismissAuthError() {
        _authState.value = BleAuthState.DISCONNECTED
        disconnect().enqueue()
    }

    private fun initiateAuthHandshake() {
        val char = authChar ?: return
        _authState.value = BleAuthState.AUTHENTICATING

        val prefs = context.getSharedPreferences("ebt_ble_auth", Context.MODE_PRIVATE)
        val macKey = tokenPrefsKey()
        val savedToken = prefs.getLong(macKey, prefs.getLong("bond_token", 0L))

        val deviceName = (Build.MODEL ?: "Android").take(20)
        val rawNameBytes = deviceName.toByteArray(Charsets.UTF_8)
        val nameBytes = if (rawNameBytes.size > 20) rawNameBytes.copyOf(20) else rawNameBytes

        val packet = ByteBuffer.allocate(2 + nameBytes.size + 8).order(ByteOrder.LITTLE_ENDIAN)
        packet.put(0x01) // HELLO
        packet.put(nameBytes.size.toByte())
        packet.put(nameBytes)
        packet.putLong(savedToken)

        Log.i(TAG, "Sending Auth HELLO as '$deviceName' (${macKey}) with token=0x${java.lang.Long.toHexString(savedToken)}")
        writeCharacteristic(char, packet.array(), BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
            .enqueue()
    }

    private fun onAuthDataReceived(data: Data) {
        val bytes = data.value ?: return
        if (bytes.isEmpty()) return
        val opcode = bytes[0].toInt() and 0xFF
        Log.i(TAG, "Auth response received: opcode=0x%02X len=%d".format(opcode, bytes.size))

        when (opcode) {
            0x02 -> { // AUTH_OK
                if (bytes.size >= 9) {
                    val token = ByteBuffer.wrap(bytes, 1, 8).order(ByteOrder.LITTLE_ENDIAN).long
                    val prefs = context.getSharedPreferences("ebt_ble_auth", Context.MODE_PRIVATE)
                    prefs.edit()
                        .putLong(tokenPrefsKey(), token)
                        .putLong("bond_token", token)
                        .apply()
                    Log.i(TAG, "Authenticated successfully! Saved bond token 0x${java.lang.Long.toHexString(token)}")
                }
                _authState.value = BleAuthState.AUTHORIZED
                _telemetryFlow.value = _telemetryFlow.value.copy(isBonded = true)
                // Зчитуємо актуальні налаштування ВЖЕ ПІСЛЯ авторизації
                settingsChar?.let { sc ->
                    readCharacteristic(sc).with { _, sdata ->
                        onSettingsDataReceived(sdata)
                    }.enqueue()
                }
            }
            0x03 -> { // PIN_REQUIRED
                Log.w(TAG, "Bike requires PIN verification from display!")
                _authState.value = BleAuthState.PIN_REQUIRED
            }
            0x05 -> { // REJECTED_MOVING
                Log.w(TAG, "Pairing REJECTED: Bike is moving!")
                _authState.value = BleAuthState.REJECTED_MOVING
            }
            0x06 -> { // BLACKLISTED
                Log.w(TAG, "Connection REJECTED: Temporarily blacklisted for 5 minutes!")
                _authState.value = BleAuthState.BLACKLISTED
            }
            0x07 -> { // PIN_FAIL
                Log.w(TAG, "Pairing FAILED: Wrong PIN or timeout!")
                _authState.value = BleAuthState.FAILED
            }
        }
    }

    fun submitPin(pinStr: String) {
        val char = authChar ?: return
        val cleanPin = pinStr.replace(" ", "").trim()
        val pinInt = cleanPin.toLongOrNull() ?: return
        val buf = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
        buf.put(0x04) // SUBMIT_PIN
        buf.putInt(pinInt.toInt())

        Log.i(TAG, "Submitting PIN $cleanPin to bike...")
        writeCharacteristic(char, buf.array(), BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
            .enqueue()
    }

    fun unpair() {
        val char = authChar
        if (char != null) {
            writeCharacteristic(char, byteArrayOf(0x08), BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
                .enqueue()
        }
        val prefs = context.getSharedPreferences("ebt_ble_auth", Context.MODE_PRIVATE)
        prefs.edit().remove(tokenPrefsKey()).remove("bond_token").apply()
        _authState.value = BleAuthState.DISCONNECTED
        _telemetryFlow.value = _telemetryFlow.value.copy(isBonded = false)
        disconnect().enqueue()
        Log.i(TAG, "Unpaired & cleared saved bond token.")
    }

    private fun safeFloat(v: Float, fallback: Float = 0f): Float = if (v.isFinite()) v else fallback

    private fun onTelemetryDataReceived(data: Data) {
        val bytes = data.value ?: return
        if (bytes.size < 63) {
            Log.w(TAG, "Received short packet: ${bytes.size} bytes (min 63)")
            return
        }

        val now = System.currentTimeMillis()
        val delta = if (lastPacketTime > 0L) (now - lastPacketTime).coerceIn(10L, 1000L) else 50L
        lastPacketTime = now
        smoothedIntervalMs = smoothedIntervalMs * 0.85f + delta * 0.15f
        val displayLatency = smoothedIntervalMs.toLong()

        try {
            val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            val magic = buf.get().toInt() and 0xFF
            if (magic != 0xEB) return
            val version = buf.get().toInt() and 0xFF
            val seq = buf.short.toInt() and 0xFFFF

            val speedKmh = safeFloat(buf.float)
            val voltageV = safeFloat(buf.float)
            val currentA = safeFloat(buf.float)
            val powerW = buf.short.toInt()
            val erpm = buf.int.toLong()
            val duty = safeFloat(buf.float)

            val tempMosfetC = safeFloat(buf.float)
            val tempMotorC = safeFloat(buf.float)
            val tempAmbientC = safeFloat(buf.float)

            val batteryPct = buf.get().toInt() and 0xFF
            val rideMode = buf.get().toInt() and 0xFF
            val faultCode = buf.get().toInt() and 0xFF
            val flags = buf.get().toInt() and 0xFF

            val tripKm = safeFloat(buf.float)
            val odoKm = safeFloat(buf.float)
            val tripMin = buf.short.toInt() and 0xFFFF

            val thrRaw = buf.short.toInt() and 0xFFFF
            val brkRaw = buf.short.toInt() and 0xFFFF
            val thrPct = (buf.get().toInt() and 0xFF).toFloat()
            val brkPct = (buf.get().toInt() and 0xFF).toFloat()

            val cpuPct = (buf.get().toInt() and 0xFF).toFloat()
            val heapFreeKb = buf.short.toInt() and 0xFFFF
            val canBusErr = (buf.short.toInt() and 0xFFFF).toLong()

            val headlightOn = (flags and (1 shl 0)) != 0
            val highBeamOn  = (flags and (1 shl 1)) != 0
            val brakeActive = (flags and (1 shl 2)) != 0
            val turnLeftOn  = (flags and (1 shl 3)) != 0
            val turnRightOn = (flags and (1 shl 4)) != 0
            val hornActive  = (flags and (1 shl 5)) != 0
            val pasActive   = (flags and (1 shl 6)) != 0
            val vescOnline  = (flags and (1 shl 7)) != 0

            val current = _telemetryFlow.value

            var fwActive = current.fieldWeakeningActive
            var portalActive = current.portalActive
            var vescBtActive = current.vescBtActive
            var envValid = false
            var luxValid = false
            var pressureHpa = current.pressureHpa
            var ambientLux = current.ambientLux
            var humidityPct = current.humidityPct
            var tripSeconds = if (tripMin > 0) tripMin * 60 else current.tripSeconds

            // Extended v2 packet parsing
            if (buf.remaining() >= 1) {
                val flags2 = buf.get().toInt() and 0xFF
                fwActive = (flags2 and (1 shl 0)) != 0
                portalActive = (flags2 and (1 shl 1)) != 0
                vescBtActive = (flags2 and (1 shl 2)) != 0
                envValid = (flags2 and (1 shl 3)) != 0
                luxValid = (flags2 and (1 shl 4)) != 0
            }
            if (buf.remaining() >= 4) {
                pressureHpa = safeFloat(buf.float, pressureHpa)
            }
            if (buf.remaining() >= 4) {
                ambientLux = safeFloat(buf.float, ambientLux)
            }
            if (buf.remaining() >= 1) {
                humidityPct = buf.get().toInt() and 0xFF
            }
            if (buf.remaining() >= 2) {
                val rawTripSec = buf.short.toInt() and 0xFFFF
                // Якщо поїздка > 18.2 год (uint16 wrap при 65535 с = 1092 хв), спираємось на tripMin + секунди
                tripSeconds = if (tripMin >= 1092) (tripMin * 60 + (rawTripSec % 60)) else rawTripSec
            }

            // Extended v3 dual-ENV packet parsing
            var envSrcActive = if (envValid) 2 else 0
            var envLwrValid = false
            var tempLwrC = 0f
            var pressLwrHpa = 0f
            var humLwrPct = 0
            var envDispValid = false
            var tempDispC = 0f
            var pressDispHpa = 0f
            var humDispPct = 0
            if (buf.remaining() >= 12) {
                envSrcActive = buf.get().toInt() and 0xFF
                val availMask = buf.get().toInt() and 0xFF
                envLwrValid = (availMask and 0x01) != 0
                envDispValid = (availMask and 0x02) != 0
                tempLwrC = buf.short.toInt() / 10.0f
                pressLwrHpa = (buf.short.toInt() and 0xFFFF) / 10.0f
                humLwrPct = buf.get().toInt() and 0xFF
                tempDispC = buf.short.toInt() / 10.0f
                pressDispHpa = (buf.short.toInt() and 0xFFFF) / 10.0f
                humDispPct = buf.get().toInt() and 0xFF
            }

            // Extended v4 RTC + GPS + Wi-Fi STA + Hall BT_BTN (14 bytes)
            var rtcHour = current.clockHour
            var rtcMin = current.clockMin
            var rtcSec = current.clockSec
            var rtcDate = current.rtcDate
            var rtcMonth = current.rtcMonth
            var rtcYear = current.rtcYear
            var rtcDow = current.rtcDow
            var gpsState = current.gpsState
            var gpsSats = current.gpsSats
            var wifiStaOn = current.wifiStaOn
            var wifiStaIpOk = current.wifiStaIpOk
            var wifiStaIp = current.wifiStaIp
            var btBtnPressed = current.btBtnPressed
            if (buf.remaining() >= 14) {
                rtcHour = buf.get().toInt() and 0xFF
                rtcMin = buf.get().toInt() and 0xFF
                rtcSec = buf.get().toInt() and 0xFF
                rtcDate = buf.get().toInt() and 0xFF
                rtcMonth = buf.get().toInt() and 0xFF
                rtcYear = buf.get().toInt() and 0xFF
                rtcDow = buf.get().toInt() and 0xFF
                val gpsFlags = buf.get().toInt() and 0xFF
                gpsState = gpsFlags and 0x03
                gpsSats = (gpsFlags shr 2) and 0x3F
                val wifiFlags = buf.get().toInt() and 0xFF
                wifiStaOn = (wifiFlags and 0x01) != 0
                wifiStaIpOk = (wifiFlags and 0x02) != 0
                val ip0 = buf.get().toInt() and 0xFF
                val ip1 = buf.get().toInt() and 0xFF
                val ip2 = buf.get().toInt() and 0xFF
                val ip3 = buf.get().toInt() and 0xFF
                wifiStaIp = if (wifiStaIpOk) "$ip0.$ip1.$ip2.$ip3" else ""
                btBtnPressed = (buf.get().toInt() and 0xFF) != 0
            }

            val newMaxSpeed = maxOf(current.maxSpeedKmh, speedKmh)

            _telemetryFlow.value = current.copy(
                isConnected = true,
                isLiveMode = true,
                lowerOnline = true,
                vescOnline = vescOnline,
                portalActive = portalActive,
                vescBtActive = vescBtActive,
                clockHour = rtcHour,
                clockMin = rtcMin,
                clockSec = rtcSec,
                rtcDate = rtcDate,
                rtcMonth = rtcMonth,
                rtcYear = rtcYear,
                rtcDow = rtcDow,
                gpsState = gpsState,
                gpsSats = gpsSats,
                wifiStaOn = wifiStaOn,
                wifiStaIpOk = wifiStaIpOk,
                wifiStaIp = wifiStaIp,
                btBtnPressed = btBtnPressed,
                latencyMs = displayLatency,
                speedKmh = speedKmh,
                maxSpeedKmh = newMaxSpeed,
                voltageV = voltageV,
                motorCurrentA = currentA,
                powerW = powerW,
                erpm = erpm,
                duty = duty,
                tempMosfetC = tempMosfetC,
                tempMotorC = tempMotorC,
                tempAmbientC = tempAmbientC,
                socPercent = batteryPct,
                rideMode = rideMode,
                faultCode = faultCode,
                tripDistanceKm = tripKm,
                totalOdoKm = odoKm,
                tripMinutes = tripMin,
                tripSeconds = tripSeconds,
                thrRaw = thrRaw,
                brkRaw = brkRaw,
                thrPct = thrPct,
                brkPct = brkPct,
                headlightOn = headlightOn,
                highBeamOn = highBeamOn,
                brakeActive = brakeActive,
                turnLeftOn = turnLeftOn,
                turnRightOn = turnRightOn,
                hornActive = hornActive,
                pasActive = pasActive,
                fieldWeakeningActive = fwActive,
                pressureHpa = pressureHpa,
                ambientLux = ambientLux,
                humidityPct = humidityPct,
                envValid = envValid,
                luxValid = luxValid,
                envSrcActive = envSrcActive,
                envLwrValid = envLwrValid,
                tempLwrC = tempLwrC,
                pressLwrHpa = pressLwrHpa,
                humLwrPct = humLwrPct,
                envDispValid = envDispValid,
                tempDispC = tempDispC,
                pressDispHpa = pressDispHpa,
                humDispPct = humDispPct,
                lowerCpuPct = cpuPct,
                lowerHeapFreeKb = heapFreeKb,
                lowerCanBusErr = canBusErr
            )
        } catch (e: Exception) {
            Log.e(TAG, "Error parsing telemetry packet", e)
        }
    }

    fun setRideMode(mode: Int) {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x01, mode.toByte()), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun toggleLight() {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x02, 0x02), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun toggleHazard() {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x03, 0x02), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun setTurnSignal(signal: Int) {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x04, signal.toByte()), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun resetTrip() {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x06, 0x00), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
        _telemetryFlow.value = _telemetryFlow.value.copy(
            maxSpeedKmh = 0.0f,
            tripDistanceKm = 0.0f,
            tripMinutes = 0,
            tripSeconds = 0
        )
    }

    fun toggleFieldWeakening() {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x08, 0x02), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun setFieldWeakening(active: Boolean) {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x08, if (active) 0x01 else 0x00), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun toggleHorn(active: Boolean) {
        val char = controlChar ?: return
        // Для вимкнення гудка — WRITE_TYPE_DEFAULT (гарантована доставка, щоб гудок не залип!)
        val wtype = if (active) BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
                    else BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        writeCharacteristic(char, byteArrayOf(0x05, if (active) 0x01 else 0x00), wtype)
            .enqueue()
    }

    fun sendPowerOff() {
        val char = controlChar ?: return
        writeCharacteristic(char, byteArrayOf(0x07, 0x01), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun writeSetting(key: Int, value: Long) {
        val char = settingsChar ?: return
        val bb = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(key.toByte())
        bb.putInt(value.toInt())
        writeCharacteristic(char, bb.array(), BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
            .enqueue()
    }

    fun syncRtcFromPhone() {
        val epochSec = System.currentTimeMillis() / 1000L
        Log.i(TAG, "Syncing bike RTC from phone UTC epoch=$epochSec")
        writeSetting(BikeSettings.KEY_RTC_EPOCH, epochSec)
    }

    private fun onSettingsDataReceived(data: Data) {
        val bytes = data.value ?: return
        if (bytes.size < 27) {
            Log.w(TAG, "Settings packet too short: ${bytes.size} bytes (expected at least 27)")
            return
        }
        try {
            val buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            val magic = buffer.get().toInt() and 0xFF
            if (magic != 0xEB) return
            val version = buffer.get().toInt() and 0xFF
            val thrSrc = buffer.get().toInt() and 0xFF
            val speedSrc = buffer.get().toInt() and 0xFF
            val vescBt = (buffer.get().toInt() and 0xFF) != 0
            val lowerBt = (buffer.get().toInt() and 0xFF) != 0
            val portal = (buffer.get().toInt() and 0xFF) != 0
            val autolight = (buffer.get().toInt() and 0xFF) != 0
            val autoThrFallback = (buffer.get().toInt() and 0xFF) != 0
            val pasMagnets = buffer.get().toInt() and 0xFF
            val wheelDiamMm = buffer.short.toInt() and 0xFFFF
            val motorPoles = buffer.get().toInt() and 0xFF
            val thrMin = buffer.short.toInt() and 0xFFFF
            val thrMax = buffer.short.toInt() and 0xFFFF
            val thrDb = buffer.short.toInt() and 0xFFFF
            val brkMin = buffer.short.toInt() and 0xFFFF
            val brkMax = buffer.short.toInt() and 0xFFFF
            val brkDb = buffer.short.toInt() and 0xFFFF
            val calibActive = (buffer.get().toInt() and 0xFF) != 0
            val hornActive = (buffer.get().toInt() and 0xFF) != 0
            val envSrc = if (buffer.remaining() >= 1) (buffer.get().toInt() and 0xFF) else 0
            val wifiSta = if (buffer.remaining() >= 1) ((buffer.get().toInt() and 0xFF) != 0) else false
            val reverseEn = if (buffer.remaining() >= 1) ((buffer.get().toInt() and 0xFF) != 0) else false
            val wifiStaKeep = if (buffer.remaining() >= 1) ((buffer.get().toInt() and 0xFF) != 0) else false

            _settingsFlow.value = BikeSettings(
                thrSrc = thrSrc,
                speedSrc = speedSrc,
                vescBtOn = vescBt,
                lowerBtOn = lowerBt,
                portalOn = portal,
                autolightOn = autolight,
                autoThrFallback = autoThrFallback,
                pasMagnets = pasMagnets,
                wheelDiamMm = wheelDiamMm,
                motorPoles = motorPoles,
                thrMin = thrMin,
                thrMax = thrMax,
                thrDeadband = thrDb,
                brkMin = brkMin,
                brkMax = brkMax,
                brkDeadband = brkDb,
                calibActive = calibActive,
                hornActive = hornActive,
                envSrc = envSrc,
                wifiStaOn = wifiSta,
                reverseEnabled = reverseEn,
                wifiStaKeep = wifiStaKeep
            )
            _telemetryFlow.value = _telemetryFlow.value.copy(
                portalActive = portal,
                vescBtActive = vescBt,
                wifiStaOn = wifiSta
            )
            Log.i(TAG, "Settings updated: thrSrc=$thrSrc, speedSrc=$speedSrc, autoFallback=$autoThrFallback")
        } catch (e: Exception) {
            Log.e(TAG, "Error parsing settings packet", e)
        }
    }

    private fun onLogsDataReceived(data: Data) {
        val bytes = data.value ?: return
        if (bytes.isEmpty()) return
        val opcode = bytes[0].toInt() and 0xFF
        val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        buf.position(1) // skip opcode

        when (opcode) {
            0x02 -> { // RSP_LOG_FILE: [0x02, idx_u8, total_u8, size_u32_LE, name_str_null_term]
                if (buf.remaining() >= 6) {
                    val idx = buf.get().toInt() and 0xFF
                    val total = buf.get().toInt() and 0xFF
                    val sizeBytes = buf.int.toLong() and 0xFFFFFFFFL
                    val nameBytes = ByteArray(buf.remaining())
                    buf.get(nameBytes)
                    val fn = String(nameBytes, Charsets.UTF_8).trimEnd('\u0000')
                    logEventsFlow.tryEmit(BleLogEvent.FileInfo(idx, total, sizeBytes, fn))
                }
            }
            0x03 -> { // RSP_LOG_LIST_END: [0x03, total_u8]
                val total = if (buf.remaining() >= 1) buf.get().toInt() and 0xFF else 0
                logEventsFlow.tryEmit(BleLogEvent.ListEnd(total))
            }
            0x05 -> { // RSP_LOG_SUMMARY: [0x05, BleRideLogSummary (56 bytes)]
                if (buf.remaining() >= 56) {
                    val nameArr = ByteArray(24)
                    buf.get(nameArr)
                    val fn = String(nameArr, Charsets.UTF_8).trimEnd('\u0000')
                    val durSec = buf.int
                    val samples = buf.int
                    val distM = buf.int.toLong() and 0xFFFFFFFFL
                    val energyDwh = buf.int.toLong() and 0xFFFFFFFFL
                    val maxSpdDkmh = buf.short.toInt() and 0xFFFF
                    val avgSpdDkmh = buf.short.toInt() and 0xFFFF
                    val maxCurrDa = buf.short.toInt() and 0xFFFF
                    val maxPwrW = buf.short.toInt() and 0xFFFF
                    val maxFetDc = buf.short.toInt()
                    val maxMotDc = buf.short.toInt()
                    val minVoltDv = buf.short.toInt() and 0xFFFF
                    val maxVoltDv = buf.short.toInt() and 0xFFFF

                    val distKm = distM / 1000.0
                    val energyWh = energyDwh / 10.0
                    val whKm = if (distKm > 0.05) energyWh / distKm else 0.0

                    val summary = BleRideLogSummary(
                        filename = fn,
                        durationSec = durSec,
                        sampleCount = samples,
                        distanceKm = distKm,
                        energyWh = energyWh,
                        whPerKm = whKm,
                        maxSpeedKmh = maxSpdDkmh / 10.0,
                        avgSpeedKmh = avgSpdDkmh / 10.0,
                        maxCurrentA = maxCurrDa / 10.0,
                        maxPowerW = maxPwrW.toDouble(),
                        maxTempFet = maxFetDc / 10.0,
                        maxTempMotor = maxMotDc / 10.0,
                        minVoltageV = minVoltDv / 100.0,
                        maxVoltageV = maxVoltDv / 100.0
                    )
                    logEventsFlow.tryEmit(BleLogEvent.Summary(summary))
                }
            }
            0x06 -> { // RSP_LOG_ERR: [0x06, err_code_u8]
                val code = if (buf.remaining() >= 1) buf.get().toInt() and 0xFF else 1
                logEventsFlow.tryEmit(BleLogEvent.Error(code))
            }
        }
    }

    fun requestLogList() {
        val char = logsChar ?: return
        writeCharacteristic(char, byteArrayOf(0x01), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }

    fun requestLogSummary(filename: String) {
        val char = logsChar ?: return
        val nameBytes = filename.toByteArray(Charsets.UTF_8)
        val buf = ByteBuffer.allocate(1 + nameBytes.size + 1)
        buf.put(0x04)
        buf.put(nameBytes)
        buf.put(0.toByte())
        writeCharacteristic(char, buf.array(), BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE)
            .enqueue()
    }
}
