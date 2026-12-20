package com.ebiketerm.companion.data.sync

import android.content.Context
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.util.Log
import com.ebiketerm.companion.ble.BleAuthState
import com.ebiketerm.companion.ble.BleLogEvent
import com.ebiketerm.companion.ble.BleRideLogSummary
import com.ebiketerm.companion.ble.EbiketermBleManager
import com.ebiketerm.companion.data.model.RideLog
import com.ebiketerm.companion.data.repository.RideLogRepository
import com.ebiketerm.companion.data.repository.VehicleRepository
import kotlinx.coroutines.*
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.HttpURLConnection
import java.net.URL
import kotlin.math.max
import kotlin.math.min

class LogSyncManager(
    private val context: Context,
    private val rideLogRepository: RideLogRepository,
    private val vehicleRepository: VehicleRepository,
    private val bleManager: EbiketermBleManager? = null
) {
    companion object {
        private const val TAG = "LogSyncManager"
        const val LOWER_PORTAL_BASE = "http://192.168.4.1"
    }

    data class SyncResult(
        val totalFound: Int = 0,
        val importedCount: Int = 0,
        val skippedCount: Int = 0,
        val errorMessage: String? = null
    )

    private fun bindToWifiIfAvailable() {
        try {
            val cm = context.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return
            val wifiNet = cm.allNetworks.firstOrNull { net ->
                val caps = cm.getNetworkCapabilities(net)
                val lp = cm.getLinkProperties(net)
                val isPortalNet = lp?.linkAddresses?.any { it.address?.hostAddress?.startsWith("192.168.4.") == true } == true
                caps != null && caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) && isPortalNet
            }
            cm.bindProcessToNetwork(wifiNet)
        } catch (e: Exception) {
            Log.w(TAG, "Could not bind process to Wi-Fi", e)
        }
    }

    private suspend fun reportProgress(onProgress: ((String) -> Unit)?, msg: String) {
        if (onProgress != null) {
            withContext(Dispatchers.Main) { onProgress(msg) }
        }
    }

    suspend fun syncLogsFromLower(
        vehicleId: String,
        onProgress: ((String) -> Unit)? = null
    ): SyncResult {
        return if (bleManager != null && bleManager.connectionState.value && bleManager.authState.value == BleAuthState.AUTHORIZED) {
            syncLogsOverBle(vehicleId, onProgress)
        } else {
            reportProgress(onProgress, "Bluetooth не підключено, спроба через Wi-Fi 192.168.4.1...")
            syncLogsOverWifi(vehicleId, onProgress)
        }
    }

    /**
     * Syncs ride logs directly from Lower via BLE (Bluetooth Low Energy).
     */
    private suspend fun syncLogsOverBle(
        vehicleId: String,
        onProgress: ((String) -> Unit)?
    ): SyncResult = withContext(Dispatchers.IO) {
        val ble = bleManager ?: return@withContext SyncResult(errorMessage = "BLE не підключено")
        reportProgress(onProgress, "Отримання списку логів по Bluetooth...")

        val files = mutableListOf<BleLogEvent.FileInfo>()

        // 1. Collect file list from BLE
        try {
            withTimeout(5000) {
                val collectJob = launch {
                    ble.logEventsFlow.collect { event ->
                        when (event) {
                            is BleLogEvent.FileInfo -> {
                                files.add(event)
                            }
                            is BleLogEvent.ListEnd -> {
                                cancel()
                            }
                            is BleLogEvent.Error -> {
                                cancel()
                            }
                            else -> {}
                        }
                    }
                }
                delay(100)
                ble.requestLogList()
                collectJob.join()
            }
        } catch (_: Exception) { }

        if (files.isEmpty()) {
            return@withContext SyncResult(errorMessage = "Файлів .csv на SD-карті не знайдено (або відсутня відповідь)")
        }

        var imported = 0
        var skipped = 0

        val toProcess = files.sortedByDescending { it.filename }.take(30)
        val unimportedCount = toProcess.count { !rideLogRepository.isLogImported(it.filename) }

        toProcess.forEach { fileInfo ->
            if (rideLogRepository.isLogImported(fileInfo.filename)) {
                skipped++
                return@forEach
            }

            reportProgress(onProgress, "Завантаження ${imported + 1}/$unimportedCount: ${fileInfo.filename}...")

            var summaryResult: BleRideLogSummary? = null
            try {
                withTimeout(4000) {
                    val summaryJob = launch {
                        ble.logEventsFlow.collect { event ->
                            if (event is BleLogEvent.Summary && event.summary.filename == fileInfo.filename) {
                                summaryResult = event.summary
                                cancel()
                            } else if (event is BleLogEvent.Error) {
                                cancel()
                            }
                        }
                    }
                    delay(50)
                    ble.requestLogSummary(fileInfo.filename)
                    summaryJob.join()
                }
            } catch (_: Exception) { }

            val s = summaryResult
            if (s != null && s.sampleCount > 0) {
                val dateStr = formatFilenameToDate(s.filename)
                val log = RideLog(
                    vehicleId = vehicleId,
                    filename = s.filename,
                    dateStr = dateStr,
                    durationSec = s.durationSec,
                    distanceKm = (s.distanceKm * 100.0).toLong() / 100.0,
                    energyWh = (s.energyWh * 10.0).toLong() / 10.0,
                    whPerKm = (s.whPerKm * 10.0).toLong() / 10.0,
                    maxSpeedKmh = (s.maxSpeedKmh * 10.0).toLong() / 10.0,
                    avgSpeedKmh = (s.avgSpeedKmh * 10.0).toLong() / 10.0,
                    maxCurrentA = (s.maxCurrentA * 10.0).toLong() / 10.0,
                    maxPowerW = s.maxPowerW,
                    maxTempFet = s.maxTempFet,
                    maxTempMotor = s.maxTempMotor,
                    minVoltageV = s.minVoltageV,
                    maxVoltageV = s.maxVoltageV,
                    sampleCount = s.sampleCount
                )
                rideLogRepository.saveRideLog(log)
                imported++
            } else {
                skipped++
            }
        }

        SyncResult(
            totalFound = files.size,
            importedCount = imported,
            skippedCount = skipped
        )
    }

    /**
     * Discovers all CSV files on Lower SD card by querying /logs over Wi-Fi,
     * checks which ones haven't been imported yet, downloads and parses them.
     */
    private suspend fun syncLogsOverWifi(
        vehicleId: String,
        onProgress: ((String) -> Unit)?
    ): SyncResult = withContext(Dispatchers.IO) {
        bindToWifiIfAvailable()

        try {
            reportProgress(onProgress, "Підключення до $LOWER_PORTAL_BASE/logs...")
            val url = URL("$LOWER_PORTAL_BASE/logs")
            val conn = (url.openConnection() as HttpURLConnection).apply {
                connectTimeout = 4000
                readTimeout = 6000
                requestMethod = "GET"
            }

            if (conn.responseCode != 200) {
                return@withContext SyncResult(errorMessage = "HTTP ${conn.responseCode} від Lower")
            }

            val html = conn.inputStream.bufferedReader().use { it.readText() }
            conn.disconnect()

            val regex = Regex("""/dl\?f=([A-Za-z0-9._-]+\.csv)""")
            val matches = regex.findAll(html)
            val filenames = matches.map { it.groupValues[1] }.distinct().toList()

            if (filenames.isEmpty()) {
                return@withContext SyncResult(errorMessage = "Файлів .csv на SD-карті не знайдено")
            }

            var imported = 0
            var skipped = 0

            val toProcess = filenames.sortedDescending().take(30)
            val unimportedCount = toProcess.count { !rideLogRepository.isLogImported(it) }

            for (fn in toProcess) {
                if (rideLogRepository.isLogImported(fn)) {
                    skipped++
                    continue
                }

                reportProgress(onProgress, "Завантаження Wi-Fi ${imported + 1}/$unimportedCount: $fn...")
                val log = downloadAndParseCsv(vehicleId, fn)
                if (log != null && log.sampleCount > 0) {
                    rideLogRepository.saveRideLog(log)
                    imported++
                } else {
                    skipped++
                }
            }

            SyncResult(
                totalFound = filenames.size,
                importedCount = imported,
                skippedCount = skipped
            )
        } catch (e: Exception) {
            Log.e(TAG, "Sync error", e)
            SyncResult(errorMessage = e.message ?: "Помилка зв'язку з 192.168.4.1")
        }
    }

    private fun downloadAndParseCsv(vehicleId: String, filename: String): RideLog? {
        return try {
            val url = URL("$LOWER_PORTAL_BASE/dl?f=$filename")
            val conn = (url.openConnection() as HttpURLConnection).apply {
                connectTimeout = 4000
                readTimeout = 6000
                requestMethod = "GET"
            }

            if (conn.responseCode != 200) return null

            val reader = BufferedReader(InputStreamReader(conn.inputStream))
            val log = parseCsvReader(vehicleId, filename, reader)
            conn.disconnect()
            log
        } catch (e: Exception) {
            Log.e(TAG, "Failed to download $filename", e)
            null
        }
    }

    fun parseCsvReader(vehicleId: String, filename: String, reader: BufferedReader): RideLog {
        var headerSeen = false
        var colSpeed = 1
        var colVolt = 2
        var colCurr = 3
        var colPower = 4
        var colFet = 6
        var colMot = 7
        var colWh = 8

        var sampleCount = 0
        var maxSpeed = 0.0
        var speedSum = 0.0
        var movingSamples = 0
        var maxCurrent = 0.0
        var maxPower = 0.0
        var maxTempFet = 0.0
        var maxTempMotor = 0.0
        var minVolt = 999.0
        var maxVolt = 0.0
        var distanceKm = 0.0
        var startWh = -1.0
        var lastWh = 0.0

        reader.forEachLine { line ->
            val parts = line.split(",")
            if (parts.size < 5) return@forEachLine

            if (!headerSeen) {
                if (line.contains("speed", ignoreCase = true) || line.contains("voltage", ignoreCase = true)) {
                    headerSeen = true
                    parts.forEachIndexed { i, name ->
                        val n = name.trim().lowercase()
                        when {
                            n == "speed" -> colSpeed = i
                            n == "voltage" -> colVolt = i
                            n == "current" -> colCurr = i
                            n == "power" -> colPower = i
                            n == "t_fet" -> colFet = i
                            n == "t_mot" -> colMot = i
                            n == "wh" -> colWh = i
                        }
                    }
                    return@forEachLine
                }
            }

            try {
                val speed = parts.getOrNull(colSpeed)?.toDoubleOrNull() ?: 0.0
                val volt = parts.getOrNull(colVolt)?.toDoubleOrNull() ?: 0.0
                val curr = parts.getOrNull(colCurr)?.toDoubleOrNull() ?: 0.0
                val power = parts.getOrNull(colPower)?.toDoubleOrNull() ?: 0.0
                val fet = parts.getOrNull(colFet)?.toDoubleOrNull() ?: 0.0
                val mot = parts.getOrNull(colMot)?.toDoubleOrNull() ?: 0.0
                val wh = parts.getOrNull(colWh)?.toDoubleOrNull() ?: 0.0

                sampleCount++
                maxSpeed = max(maxSpeed, speed)
                if (speed > 1.0) {
                    speedSum += speed
                    movingSamples++
                }
                distanceKm += (speed / 3600.0)

                maxCurrent = max(maxCurrent, curr)
                maxPower = max(maxPower, power)
                maxTempFet = max(maxTempFet, fet)
                maxTempMotor = max(maxTempMotor, mot)
                if (volt > 10.0) {
                    minVolt = min(minVolt, volt)
                    maxVolt = max(maxVolt, volt)
                }

                if (startWh < 0) startWh = wh
                lastWh = wh
            } catch (_: Exception) { }
        }

        val totalWh = if (lastWh >= startWh && startWh >= 0) lastWh - startWh else 0.0
        val avgSpeed = if (movingSamples > 0) speedSum / movingSamples else 0.0
        val whPerKm = if (distanceKm > 0.1) totalWh / distanceKm else 0.0

        val dateStr = formatFilenameToDate(filename)

        return RideLog(
            vehicleId = vehicleId,
            filename = filename,
            dateStr = dateStr,
            durationSec = sampleCount,
            distanceKm = (distanceKm * 100.0).toLong() / 100.0,
            energyWh = (totalWh * 10.0).toLong() / 10.0,
            whPerKm = (whPerKm * 10.0).toLong() / 10.0,
            maxSpeedKmh = (maxSpeed * 10.0).toLong() / 10.0,
            avgSpeedKmh = (avgSpeed * 10.0).toLong() / 10.0,
            maxCurrentA = (maxCurrent * 10.0).toLong() / 10.0,
            maxPowerW = maxPower,
            maxTempFet = maxTempFet,
            maxTempMotor = maxTempMotor,
            minVoltageV = if (minVolt > 500) 0.0 else minVolt,
            maxVoltageV = maxVolt,
            sampleCount = sampleCount
        )
    }

    private fun formatFilenameToDate(filename: String): String {
        val clean = filename.removeSuffix(".csv")
        val parts = clean.split("_")
        if (parts.size >= 2 && parts[0].length == 8 && parts[1].length == 6) {
            val y = parts[0].substring(0, 4)
            val m = parts[0].substring(4, 6)
            val d = parts[0].substring(6, 8)
            val h = parts[1].substring(0, 2)
            val min = parts[1].substring(2, 4)
            return "$d.$m.$y $h:$min"
        }
        return filename
    }
}
