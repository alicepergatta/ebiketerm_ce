package com.ebiketerm.companion

import android.Manifest
import android.content.pm.PackageManager
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.view.Choreographer
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.content.ContextCompat
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Build
import androidx.compose.material.icons.filled.DirectionsBike
import androidx.compose.material.icons.filled.ListAlt
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Speed
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.lifecycleScope
import com.ebiketerm.companion.ble.BleAuthState
import com.ebiketerm.companion.ble.EbiketermBleManager
import com.ebiketerm.companion.ble.EbiketermBleScanner
import com.ebiketerm.companion.data.model.ServiceHistoryRecord
import com.ebiketerm.companion.data.model.ServiceItem
import com.ebiketerm.companion.data.model.Vehicle
import com.ebiketerm.companion.data.repository.RideLogRepository
import com.ebiketerm.companion.data.repository.ServiceRepository
import com.ebiketerm.companion.data.repository.VehicleRepository
import com.ebiketerm.companion.data.sync.LogSyncManager
import com.ebiketerm.companion.model.VehicleTelemetry
import com.ebiketerm.companion.ui.DashboardScreen
import com.ebiketerm.companion.ui.FleetScreen
import com.ebiketerm.companion.ui.LogsScreen
import com.ebiketerm.companion.ui.ServiceScreen
import com.ebiketerm.companion.ui.SettingsScreen
import com.ebiketerm.companion.ui.theme.CyberCyan
import com.ebiketerm.companion.ui.theme.DarkBackground
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import kotlin.random.Random

class FpsTracker : Choreographer.FrameCallback {
    private var frameCount = 0
    private var activeNanos = 0L
    private var lastFrameTime = 0L
    private var windowStart = System.nanoTime()
    private var running = false
    var currentFps by mutableStateOf(60f)
        private set

    fun start() {
        if (running) return
        running = true
        lastFrameTime = 0L
        windowStart = System.nanoTime()
        Choreographer.getInstance().postFrameCallback(this)
    }

    fun stop() {
        running = false
        Choreographer.getInstance().removeFrameCallback(this)
    }

    override fun doFrame(frameTimeNanos: Long) {
        if (!running) return
        if (lastFrameTime > 0L) {
            val delta = frameTimeNanos - lastFrameTime
            // If delta <= 34ms (active animation/scrolling), count towards active FPS
            if (delta <= 34_000_000L) {
                frameCount++
                activeNanos += delta
            }
        }
        lastFrameTime = frameTimeNanos

        val elapsed = frameTimeNanos - windowStart
        if (elapsed >= 1_000_000_000L) {
            currentFps = if (frameCount >= 2 && activeNanos > 0L) {
                (frameCount * 1_000_000_000.0f / activeNanos).coerceIn(30f, 60f)
            } else {
                60f
            }
            frameCount = 0
            activeNanos = 0L
            windowStart = frameTimeNanos
        }
        if (running) {
            Choreographer.getInstance().postFrameCallback(this)
        }
    }
}

class MainActivity : ComponentActivity() {

    private lateinit var vehicleRepo: VehicleRepository
    private lateinit var serviceRepo: ServiceRepository
    private lateinit var rideLogRepo: RideLogRepository
    private lateinit var syncManager: LogSyncManager
    private lateinit var bleManager: EbiketermBleManager
    private lateinit var bleScanner: EbiketermBleScanner
    private val fpsTracker = FpsTracker()

    private val blePermissionsLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) { grants ->
        if (grants.values.all { it } && ::bleScanner.isInitialized) {
            bleScanner.startScan()
        }
    }

    private fun requiredBlePermissions(): Array<String> {
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
        }
    }

    private fun hasBlePermissions(): Boolean {
        return requiredBlePermissions().all {
            ContextCompat.checkSelfPermission(this, it) == PackageManager.PERMISSION_GRANTED
        }
    }

    private fun ensureBlePermissionsAndScan() {
        if (hasBlePermissions()) {
            bleScanner.startScan()
        } else {
            blePermissionsLauncher.launch(requiredBlePermissions())
        }
    }

    private val btStateReceiver = object : android.content.BroadcastReceiver() {
        override fun onReceive(context: android.content.Context?, intent: android.content.Intent?) {
            if (intent?.action == android.bluetooth.BluetoothAdapter.ACTION_STATE_CHANGED) {
                val state = intent.getIntExtra(android.bluetooth.BluetoothAdapter.EXTRA_STATE, android.bluetooth.BluetoothAdapter.ERROR)
                when (state) {
                    android.bluetooth.BluetoothAdapter.STATE_ON -> {
                        android.util.Log.i("MainActivity", "Bluetooth turned ON: resetting and restarting BLE scan")
                        bleScanner.reset()
                        bleManager.disconnect().enqueue()
                        bleScanner.startScan()
                    }
                    android.bluetooth.BluetoothAdapter.STATE_TURNING_OFF, android.bluetooth.BluetoothAdapter.STATE_OFF -> {
                        android.util.Log.i("MainActivity", "Bluetooth turned OFF: stopping scan and disconnecting")
                        bleScanner.reset()
                        bleManager.disconnect().enqueue()
                    }
                }
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        // Keep screen awake continuously while riding
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        fpsTracker.start()
        bindToWifiIfAvailable()

        // Register Bluetooth adapter state changes for immediate auto-reconnect
        registerReceiver(btStateReceiver, android.content.IntentFilter(android.bluetooth.BluetoothAdapter.ACTION_STATE_CHANGED))

        // Initialize repositories
        vehicleRepo = VehicleRepository(this)
        serviceRepo = ServiceRepository(this)
        rideLogRepo = RideLogRepository(this)

        // Initialize BLE Companion Manager & Scanner
        bleManager = EbiketermBleManager(this)
        bleScanner = EbiketermBleScanner(this, bleManager)
        ensureBlePermissionsAndScan()

        syncManager = LogSyncManager(this, rideLogRepo, vehicleRepo, bleManager)

        setContent {
            var activeTab by remember { mutableStateOf(0) } // 0=Dash, 1=Service, 2=Logs, 3=Fleet
            var telemetry by remember { mutableStateOf(VehicleTelemetry(isConnected = false, isLiveMode = false)) }
            var forceMockMode by remember { mutableStateOf(false) }

            // DB States
            var vehicles by remember { mutableStateOf(vehicleRepo.getAllVehicles()) }
            var activeVehicle by remember { mutableStateOf(vehicleRepo.getPrimaryVehicle() ?: vehicles.first()) }
            var serviceItems by remember { mutableStateOf(serviceRepo.getServiceItems(activeVehicle.id)) }
            var serviceHistory by remember { mutableStateOf(serviceRepo.getServiceHistory(activeVehicle.id)) }
            var rideLogs by remember { mutableStateOf(rideLogRepo.getRideLogs(activeVehicle.id)) }

            var isSyncing by remember { mutableStateOf(false) }
            var syncStatus by remember { mutableStateOf<String?>(null) }

            // Function to refresh state for active vehicle
            fun refreshVehicleData(v: Vehicle) {
                activeVehicle = v
                lifecycleScope.launch {
                    val (items, hist, logs) = withContext(Dispatchers.IO) {
                        Triple(
                            serviceRepo.getServiceItems(v.id),
                            serviceRepo.getServiceHistory(v.id),
                            rideLogRepo.getRideLogs(v.id)
                        )
                    }
                    serviceItems = items
                    serviceHistory = hist
                    rideLogs = logs
                    telemetry = telemetry.copy(totalOdoKm = v.totalOdoKm.toFloat())
                }
            }

            // Direct reactive BLE Telemetry Stream (100% smooth, handles disconnect & ODO sync)
            LaunchedEffect(forceMockMode, activeVehicle.id) {
                var lastSavedOdo = activeVehicle.totalOdoKm
                if (!forceMockMode) {
                    bleManager.telemetryFlow.collect { bleTelem ->
                        val appFreeRamMb = (Runtime.getRuntime().freeMemory() + (Runtime.getRuntime().maxMemory() - Runtime.getRuntime().totalMemory())) / (1024f * 1024f)
                        if (bleTelem.isConnected) {
                            telemetry = bleTelem.copy(
                                appFps = fpsTracker.currentFps,
                                appFreeMemMb = appFreeRamMb
                            )
                            val liveOdo = bleTelem.totalOdoKm.toDouble()
                            if (liveOdo > lastSavedOdo + 0.05) {
                                lastSavedOdo = liveOdo
                                val vid = activeVehicle.id
                                withContext(Dispatchers.IO) {
                                    vehicleRepo.updateVehicleOdo(vid, liveOdo)
                                }
                                activeVehicle = activeVehicle.copy(totalOdoKm = liveOdo)
                            }
                        } else if (telemetry.isConnected) {
                            telemetry = bleTelem.copy(
                                isConnected = false,
                                isLiveMode = false,
                                lowerOnline = false,
                                vescOnline = false,
                                appFps = fpsTracker.currentFps,
                                appFreeMemMb = appFreeRamMb
                            )
                        }
                    }
                }
            }

            // Fallback / Disconnected / Mock Poller Loop
            LaunchedEffect(activeVehicle.id, forceMockMode) {
                var failCount = 0
                while (true) {
                    val appFreeRamMb = (Runtime.getRuntime().freeMemory() + (Runtime.getRuntime().maxMemory() - Runtime.getRuntime().totalMemory())) / (1024f * 1024f)

                    if (!forceMockMode) {
                        if (!bleManager.isConnected) {
                            if (hasBlePermissions()) {
                                bleScanner.startScan()
                            }

                            // Check HTTP Wi-Fi fallback if connected to Lower AP
                            val (latency, json) = fetchLiveTelemetry()
                            if (json != null && latency >= 0) {
                                failCount = 0
                                val envLwr = json.optJSONObject("env_lwr")
                                val envDisp = json.optJSONObject("env_disp")
                                val envValid = json.optBoolean("env_valid", false)
                                val luxVal = json.optDouble("lux", -1.0).toFloat()
                                val luxValid = json.optBoolean("lux_valid", luxVal >= 0f)
                                telemetry = telemetry.copy(
                                    isConnected = true,
                                    isLiveMode = true,
                                    lowerOnline = true,
                                    latencyMs = latency,
                                    appFps = fpsTracker.currentFps,
                                    appFreeMemMb = appFreeRamMb,
                                    speedKmh = json.optDouble("speed", json.optDouble("speed_kmh", 0.0)).toFloat(),
                                    voltageV = json.optDouble("voltage", json.optDouble("voltage_v", 41.6)).toFloat(),
                                    motorCurrentA = json.optDouble("current", json.optDouble("current_a", 0.0)).toFloat(),
                                    powerW = json.optDouble("power", json.optDouble("power_w", 0.0)).toInt(),
                                    erpm = json.optLong("erpm", 0L),
                                    duty = json.optDouble("duty", 0.0).toFloat(),
                                    tempMosfetC = json.optDouble("temp_fet", json.optDouble("temp_mosfet_c", 25.0)).toFloat(),
                                    tempMotorC = json.optDouble("temp_mot", json.optDouble("temp_motor_c", 25.0)).toFloat(),
                                    socPercent = json.optInt("soc", json.optInt("battery_pct", 85)),
                                    tripDistanceKm = json.optDouble("trip_km", 0.0).toFloat(),
                                    totalOdoKm = json.optDouble("total_odo", json.optDouble("odo_km", activeVehicle.totalOdoKm)).toFloat(),
                                    rideMode = json.optInt("mode", json.optInt("ride_mode", 1)),
                                    vescOnline = json.optBoolean("vesc_online", false),
                                    brakeActive = json.optBoolean("brake", json.optBoolean("brake_active", false)),
                                    thrRaw = json.optInt("thr_raw", 0),
                                    thrPct = json.optDouble("thr_pct", 0.0).toFloat(),
                                    brkRaw = json.optInt("brk_raw", 0),
                                    brkPct = json.optDouble("brk_pct", 0.0).toFloat(),
                                    headlightOn = json.optBoolean("light", json.optBoolean("light_on", false)),
                                    highBeamOn = json.optBoolean("high", json.optBoolean("high_beam", false)),
                                    turnLeftOn = json.optInt("turn", 0) in listOf(1, 3),
                                    turnRightOn = json.optInt("turn", 0) in listOf(2, 3),
                                    tempAmbientC = json.optDouble("bme_temp", 0.0).toFloat(),
                                    humidityPct = json.optDouble("bme_hum", 0.0).toInt(),
                                    pressureHpa = json.optDouble("bme_press", 0.0).toFloat(),
                                    envValid = envValid,
                                    envSrcActive = json.optInt("env_src_active", 0),
                                    envLwrValid = envLwr?.optBoolean("valid", false) ?: false,
                                    tempLwrC = envLwr?.optDouble("t", 0.0)?.toFloat() ?: 0f,
                                    pressLwrHpa = envLwr?.optDouble("p", 0.0)?.toFloat() ?: 0f,
                                    humLwrPct = envLwr?.optDouble("h", 0.0)?.toInt() ?: 0,
                                    envDispValid = envDisp?.optBoolean("valid", false) ?: false,
                                    tempDispC = envDisp?.optDouble("t", 0.0)?.toFloat() ?: 0f,
                                    pressDispHpa = envDisp?.optDouble("p", 0.0)?.toFloat() ?: 0f,
                                    humDispPct = envDisp?.optDouble("h", 0.0)?.toInt() ?: 0,
                                    ambientLux = luxVal,
                                    luxValid = luxValid,
                                    lowerCpuPct = json.optJSONObject("sys")?.optDouble("cpu", 0.0)?.toFloat() ?: 0f,
                                    lowerHeapFreeKb = ((json.optJSONObject("sys")?.optLong("heap", 0L) ?: 0L) / 1024).toInt(),
                                    lowerCanBusErr = json.optJSONObject("sys")?.optLong("can_bus_err", 0L) ?: 0L
                                )
                            } else {
                                failCount++
                                if (failCount > 2) {
                                    // Both BLE and Wi-Fi unreachable: clean static offline state
                                    telemetry = telemetry.copy(
                                        isConnected = false,
                                        isLiveMode = false,
                                        lowerOnline = false,
                                        vescOnline = false,
                                        latencyMs = 0L,
                                        appFps = fpsTracker.currentFps,
                                        appFreeMemMb = appFreeRamMb,
                                        speedKmh = 0.0f,
                                        powerW = 0,
                                        motorCurrentA = 0.0f,
                                        erpm = 0L,
                                        duty = 0.0f
                                    )
                                }
                            }
                            delay(300)
                        } else {
                            bleScanner.stopScan()
                            delay(1000)
                        }
                    } else {
                        // Force mock mode
                        val newTrip = telemetry.tripDistanceKm + 0.0003f
                        telemetry = telemetry.copy(
                            isConnected = true,
                            isLiveMode = false,
                            latencyMs = 0L,
                            appFps = fpsTracker.currentFps,
                            appFreeMemMb = appFreeRamMb,
                            speedKmh = (telemetry.speedKmh + (Random.nextFloat() * 1.5f - 0.7f)).coerceIn(0f, 68f),
                            powerW = (telemetry.powerW + (Random.nextInt(50) - 22)).coerceIn(-250, 1500),
                            motorCurrentA = (telemetry.powerW / 41.6f).coerceAtLeast(0f),
                            voltageV = 41.6f,
                            tripDistanceKm = newTrip,
                            totalOdoKm = (activeVehicle.totalOdoKm + newTrip).toFloat(),
                            erpm = (telemetry.speedKmh * 320).toLong()
                        )
                        delay(50)
                    }
                }
            }

            val authState by bleManager.authState.collectAsState()
            val settings by bleManager.settingsFlow.collectAsState()

            // Dialog for 6-digit PIN entry
            if (authState == BleAuthState.PIN_REQUIRED) {
                PinEntryDialog(
                    onSubmit = { pin -> bleManager.submitPin(pin) },
                    onDismiss = { bleManager.disconnect().enqueue() }
                )
            }

            // Alert for Moving Rejection
            if (authState == BleAuthState.REJECTED_MOVING) {
                AlertDialog(
                    onDismissRequest = { bleManager.dismissAuthError() },
                    containerColor = Color(0xFF1E1414),
                    title = { Text("Рух виявлено", color = Color(0xFFFF5555), fontWeight = FontWeight.Bold) },
                    text = { Text("Сполучення з велосипедом заборонено під час руху!\n\nЗупиніться до 0 км/год для безпечного підключення.", color = Color.White) },
                    confirmButton = {
                        Button(onClick = { bleManager.dismissAuthError() }, colors = ButtonDefaults.buttonColors(containerColor = Color(0xFFFF5555))) {
                            Text("Зрозуміло")
                        }
                    }
                )
            }

            // Alert for Blacklist
            if (authState == BleAuthState.BLACKLISTED) {
                AlertDialog(
                    onDismissRequest = { bleManager.dismissAuthError() },
                    containerColor = Color(0xFF1E1414),
                    title = { Text("Запит відхилено", color = Color(0xFFFFCC00), fontWeight = FontWeight.Bold) },
                    text = { Text("На дисплеї велосипеда вибрано 'Ігнорувати 5хв'. Спробуйте пізніше.", color = Color.White) },
                    confirmButton = {
                        Button(onClick = { bleManager.dismissAuthError() }) {
                            Text("Закрити")
                        }
                    }
                )
            }

            // Alert for PIN Failed / Cancelled
            if (authState == BleAuthState.FAILED) {
                AlertDialog(
                    onDismissRequest = { bleManager.dismissAuthError() },
                    containerColor = Color(0xFF1E1414),
                    title = { Text("Сполучення не виконано", color = Color(0xFFFF5555), fontWeight = FontWeight.Bold) },
                    text = { Text("Невірний PIN-код, вийшов час очікування або запит скасовано на дисплеї.", color = Color.White) },
                    confirmButton = {
                        Button(onClick = { bleManager.dismissAuthError() }) {
                            Text("Повторити")
                        }
                    }
                )
            }

            Scaffold(
                containerColor = DarkBackground,
                bottomBar = {
                    NavigationBar(
                        containerColor = Color(0xFF070B14),
                        tonalElevation = 4.dp
                    ) {
                        NavigationBarItem(
                            selected = activeTab == 0,
                            onClick = { activeTab = 0 },
                            icon = { Icon(Icons.Default.Speed, contentDescription = null, modifier = Modifier.size(20.dp)) },
                            label = { Text("Дашборд", fontSize = 11.sp) },
                            colors = NavigationBarItemDefaults.colors(
                                selectedIconColor = CyberCyan,
                                selectedTextColor = CyberCyan,
                                unselectedIconColor = Color(0xFF64748B),
                                unselectedTextColor = Color(0xFF64748B),
                                indicatorColor = Color(0xFF0F1A2E)
                            )
                        )

                        // Service Maintenance Tab
                        val overdueCount = serviceItems.count { it.isOverdue(telemetry.totalOdoKm.toDouble()) }
                        NavigationBarItem(
                            selected = activeTab == 1,
                            onClick = { activeTab = 1 },
                            icon = {
                                BadgedBox(
                                    badge = {
                                        if (overdueCount > 0) {
                                            Badge(containerColor = Color(0xFFFF5555)) {
                                                Text("$overdueCount")
                                            }
                                        }
                                    }
                                ) {
                                    Icon(Icons.Default.Build, contentDescription = null, modifier = Modifier.size(20.dp))
                                }
                            },
                            label = { Text("Сервіс", fontSize = 11.sp) },
                            colors = NavigationBarItemDefaults.colors(
                                selectedIconColor = CyberCyan,
                                selectedTextColor = CyberCyan,
                                unselectedIconColor = Color(0xFF64748B),
                                unselectedTextColor = Color(0xFF64748B),
                                indicatorColor = Color(0xFF0F1A2E)
                            )
                        )

                        // Ride Logs Backup & Analytics
                        NavigationBarItem(
                            selected = activeTab == 2,
                            onClick = { activeTab = 2 },
                            icon = { Icon(Icons.Default.ListAlt, contentDescription = null, modifier = Modifier.size(20.dp)) },
                            label = { Text("Логи", fontSize = 11.sp) },
                            colors = NavigationBarItemDefaults.colors(
                                selectedIconColor = CyberCyan,
                                selectedTextColor = CyberCyan,
                                unselectedIconColor = Color(0xFF64748B),
                                unselectedTextColor = Color(0xFF64748B),
                                indicatorColor = Color(0xFF0F1A2E)
                            )
                        )

                        // Multi-bike Fleet Manager
                        NavigationBarItem(
                            selected = activeTab == 3,
                            onClick = { activeTab = 3 },
                            icon = { Icon(Icons.Default.DirectionsBike, contentDescription = null, modifier = Modifier.size(20.dp)) },
                            label = { Text("Гараж", fontSize = 11.sp) },
                            colors = NavigationBarItemDefaults.colors(
                                selectedIconColor = CyberCyan,
                                selectedTextColor = CyberCyan,
                                unselectedIconColor = Color(0xFF64748B),
                                unselectedTextColor = Color(0xFF64748B),
                                indicatorColor = Color(0xFF0F1A2E)
                            )
                        )

                        // Settings & Controls Tab
                        NavigationBarItem(
                            selected = activeTab == 4,
                            onClick = { activeTab = 4 },
                            icon = { Icon(Icons.Default.Settings, contentDescription = null, modifier = Modifier.size(20.dp)) },
                            label = { Text("Опції", fontSize = 11.sp) },
                            colors = NavigationBarItemDefaults.colors(
                                selectedIconColor = CyberCyan,
                                selectedTextColor = CyberCyan,
                                unselectedIconColor = Color(0xFF64748B),
                                unselectedTextColor = Color(0xFF64748B),
                                indicatorColor = Color(0xFF0F1A2E)
                            )
                        )
                    }
                }
            ) { padding ->
                Surface(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(padding),
                    color = DarkBackground
                ) {
                    when (activeTab) {
                        0 -> DashboardScreen(
                            telemetry = telemetry,
                            onModeSelect = { newMode ->
                                telemetry = telemetry.copy(rideMode = newMode)
                                bleManager.setRideMode(newMode)
                            },
                            onToggleLight = {
                                telemetry = telemetry.copy(headlightOn = !telemetry.headlightOn)
                                bleManager.toggleLight()
                            },
                            onToggleHazard = {
                                val hazard = !(telemetry.turnLeftOn && telemetry.turnRightOn)
                                telemetry = telemetry.copy(turnLeftOn = hazard, turnRightOn = hazard)
                                bleManager.toggleHazard()
                            },
                            onToggleTurnLeft = {
                                val next = if (telemetry.turnLeftOn && !telemetry.turnRightOn) 0 else 1
                                telemetry = telemetry.copy(turnLeftOn = (next == 1), turnRightOn = false)
                                bleManager.setTurnSignal(next)
                            },
                            onToggleTurnRight = {
                                val next = if (telemetry.turnRightOn && !telemetry.turnLeftOn) 0 else 2
                                telemetry = telemetry.copy(turnRightOn = (next == 2), turnLeftOn = false)
                                bleManager.setTurnSignal(next)
                            },
                            onToggleFieldWeakening = {
                                bleManager.toggleFieldWeakening()
                            },
                            onHornChange = { active ->
                                telemetry = telemetry.copy(hornActive = active)
                                bleManager.toggleHorn(active)
                            },
                            onPowerOff = {
                                bleManager.sendPowerOff()
                            },
                            onToggleLiveMock = {
                                forceMockMode = !forceMockMode
                            }
                        )

                        1 -> ServiceScreen(
                            vehicle = activeVehicle,
                            serviceItems = serviceItems,
                            serviceHistory = serviceHistory,
                            currentOdo = telemetry.totalOdoKm.toDouble(),
                            onRecordService = { itemId, odo, notes, cost ->
                                lifecycleScope.launch {
                                    val vid = activeVehicle.id
                                    val (items, hist) = withContext(Dispatchers.IO) {
                                        serviceRepo.recordService(vid, itemId, odo, notes, cost)
                                        Pair(serviceRepo.getServiceItems(vid), serviceRepo.getServiceHistory(vid))
                                    }
                                    serviceItems = items
                                    serviceHistory = hist
                                }
                            }
                        )

                        2 -> LogsScreen(
                            rideLogs = rideLogs,
                            isSyncing = isSyncing,
                            syncStatus = syncStatus,
                            onSyncLogsClick = {
                                lifecycleScope.launch {
                                    isSyncing = true
                                    syncStatus = "Початок синхронізації логів..."
                                    val res = syncManager.syncLogsFromLower(activeVehicle.id) { progress ->
                                        syncStatus = progress
                                    }
                                    isSyncing = false
                                    if (res.errorMessage != null) {
                                        syncStatus = "Помилка: ${res.errorMessage}"
                                    } else {
                                        syncStatus = "Успішно! Знайдено ${res.totalFound}, імпортовано ${res.importedCount}, пропущено ${res.skippedCount}"
                                        rideLogs = withContext(Dispatchers.IO) {
                                            rideLogRepo.getRideLogs(activeVehicle.id)
                                        }
                                    }
                                }
                            }
                        )

                        3 -> FleetScreen(
                            vehicles = vehicles,
                            activeVehicleId = activeVehicle.id,
                            onSelectVehicle = { id ->
                                lifecycleScope.launch {
                                    val all = withContext(Dispatchers.IO) {
                                        vehicleRepo.setPrimaryVehicle(id)
                                        vehicleRepo.getAllVehicles()
                                    }
                                    vehicles = all
                                    val v = all.firstOrNull { it.id == id } ?: activeVehicle
                                    refreshVehicleData(v)
                                }
                            },
                            onAddVehicle = { name, model, uuid, cells ->
                                lifecycleScope.launch {
                                    val newId = "v_" + System.currentTimeMillis()
                                    val v = Vehicle(
                                        id = newId,
                                        name = name,
                                        model = model,
                                        vescUuid = uuid,
                                        batteryCells = cells,
                                        totalOdoKm = 0.0
                                    )
                                    vehicles = withContext(Dispatchers.IO) {
                                        vehicleRepo.saveVehicle(v)
                                        vehicleRepo.getAllVehicles()
                                    }
                                }
                            }
                        )

                        4 -> SettingsScreen(
                            settings = settings,
                            telemetry = telemetry,
                            onWriteSetting = { key, value ->
                                bleManager.writeSetting(key, value)
                            },
                            onSyncRtc = {
                                bleManager.syncRtcFromPhone()
                            },
                            onPowerOff = {
                                bleManager.sendPowerOff()
                            }
                        )
                    }
                }
            }
        }
    }

    private fun bindToWifiIfAvailable() {
        try {
            val cm = getSystemService(ConnectivityManager::class.java) ?: return
            val networks = cm.allNetworks
            var bound = false
            for (net in networks) {
                val caps = cm.getNetworkCapabilities(net)
                val lp = cm.getLinkProperties(net)
                val isPortalNet = lp?.linkAddresses?.any { it.address?.hostAddress?.startsWith("192.168.4.") == true } == true
                if (caps != null && caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) && isPortalNet) {
                    cm.bindProcessToNetwork(net)
                    bound = true
                    break
                }
            }
            if (!bound) {
                cm.bindProcessToNetwork(null)
            }
        } catch (_: Exception) {}
    }

    private suspend fun fetchLiveTelemetry(): Pair<Long, JSONObject?> = withContext(Dispatchers.IO) {
        val start = SystemClock.elapsedRealtime()
        var conn: HttpURLConnection? = null
        try {
            val url = URL("http://192.168.4.1/api/live")
            conn = (url.openConnection() as HttpURLConnection).apply {
                connectTimeout = 350
                readTimeout = 400
                requestMethod = "GET"
                useCaches = false
                setRequestProperty("Connection", "Keep-Alive")
            }
            if (conn.responseCode == 200) {
                val text = conn.inputStream.bufferedReader().use { it.readText() }
                val latency = SystemClock.elapsedRealtime() - start
                Pair(latency, JSONObject(text))
            } else {
                Pair(-1L, null)
            }
        } catch (e: Exception) {
            Pair(-1L, null)
        } finally {
            conn?.disconnect()
        }
    }

    override fun onResume() {
        super.onResume()
        fpsTracker.start()
        if (!bleManager.isConnected && hasBlePermissions()) {
            bleScanner.startScan()
        }
    }

    override fun onPause() {
        super.onPause()
        fpsTracker.stop()
    }

    override fun onStop() {
        super.onStop()
        bleScanner.stopScan()
    }

    override fun onDestroy() {
        super.onDestroy()
        fpsTracker.stop()
        try {
            unregisterReceiver(btStateReceiver)
        } catch (_: Exception) {}
        bleScanner.stopScan()
        bleManager.close()
    }
}

@Composable
fun PinEntryDialog(
    onSubmit: (String) -> Unit,
    onDismiss: () -> Unit
) {
    var pinText by remember { mutableStateOf("") }
    var isError by remember { mutableStateOf(false) }
    var timeLeft by remember { mutableStateOf(60) }

    LaunchedEffect(Unit) {
        while (timeLeft > 0) {
            delay(1000L)
            timeLeft--
        }
        onDismiss()
    }

    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = Color(0xFF141820),
        title = {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Text(
                    "Підтвердження сполучення",
                    color = CyberCyan,
                    fontWeight = FontWeight.Bold,
                    fontSize = 18.sp
                )
                Text(
                    "${timeLeft} с",
                    color = if (timeLeft < 10) Color(0xFFFF5555) else Color(0xFF94A3B8),
                    fontSize = 14.sp,
                    fontWeight = FontWeight.Bold
                )
            }
        },
        text = {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                LinearProgressIndicator(
                    progress = { timeLeft / 60f },
                    modifier = Modifier.fillMaxWidth().height(4.dp),
                    color = if (timeLeft < 10) Color(0xFFFF5555) else CyberCyan,
                    trackColor = Color(0xFF2A3340)
                )
                Spacer(modifier = Modifier.height(12.dp))
                Text(
                    "Введіть 6-значний PIN-код безпеки, показаний на дисплеї велосипеда:",
                    color = Color(0xFF94A3B8),
                    fontSize = 14.sp
                )
                Spacer(modifier = Modifier.height(16.dp))
                OutlinedTextField(
                    value = pinText,
                    onValueChange = {
                        if (it.length <= 6 && it.all { char -> char.isDigit() }) {
                            pinText = it
                            isError = false
                            if (it.length == 6) {
                                onSubmit(it)
                            }
                        }
                    },
                    singleLine = true,
                    isError = isError,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    textStyle = TextStyle(
                        color = Color.White,
                        fontSize = 24.sp,
                        fontWeight = FontWeight.Bold,
                        letterSpacing = 6.sp,
                        textAlign = TextAlign.Center
                    ),
                    colors = OutlinedTextFieldDefaults.colors(
                        focusedBorderColor = CyberCyan,
                        unfocusedBorderColor = Color(0xFF3A475A),
                        cursorColor = CyberCyan
                    ),
                    modifier = Modifier.fillMaxWidth()
                )
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    if (pinText.length == 6) {
                        onSubmit(pinText)
                    } else {
                        isError = true
                    }
                },
                colors = ButtonDefaults.buttonColors(containerColor = CyberCyan)
            ) {
                Text("Підтвердити", color = DarkBackground, fontWeight = FontWeight.Bold)
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text("Скасувати", color = Color(0xFF94A3B8))
            }
        }
    )
}
