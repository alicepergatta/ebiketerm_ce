package com.ebiketerm.companion.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.ParcelUuid
import android.util.Log
import java.util.concurrent.atomic.AtomicBoolean

class EbiketermBleScanner(
    private val context: Context,
    private val bleManager: EbiketermBleManager
) {
    companion object {
        private const val TAG = "EbiketermBleScanner"
    }

    private val bluetoothManager = context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
    private val adapter: BluetoothAdapter? get() = bluetoothManager?.adapter
    private val isScanning = AtomicBoolean(false)
    private val isConnecting = AtomicBoolean(false)
    @Volatile private var lastScanStartMs = 0L
    @Volatile private var nextAllowedScanMs = 0L

    private fun isAuthBlocked(): Boolean {
        val st = bleManager.authState.value
        return st == BleAuthState.REJECTED_MOVING || st == BleAuthState.BLACKLISTED || st == BleAuthState.FAILED
    }

    private val scanCallback = object : ScanCallback() {
        @SuppressLint("MissingPermission")
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            if (isConnecting.get() || bleManager.isConnected || isAuthBlocked()) {
                stopScan()
                return
            }

            val dev = result.device
            val name = dev.name ?: result.scanRecord?.deviceName
            val hasService = result.scanRecord?.serviceUuids?.any {
                it.uuid == EbiketermBleManager.SERVICE_UUID
            } == true

            if (name == "ebiketerm" || hasService) {
                if (!isConnecting.compareAndSet(false, true)) return
                Log.i(TAG, "Found ebiketerm device: ${dev.address} ($name), connecting directly (autoConnect=false)...")
                stopScan()
                bleManager.connect(dev)
                    .retry(3, 200)
                    .useAutoConnect(false)
                    .timeout(8000)
                    .done {
                        isConnecting.set(false)
                    }
                    .fail { _, status ->
                        isConnecting.set(false)
                        nextAllowedScanMs = System.currentTimeMillis() + 3000L
                        Log.w(TAG, "BLE connect failed: status=$status; backoff 3s")
                    }
                    .enqueue()
            }
        }

        override fun onScanFailed(errorCode: Int) {
            Log.e(TAG, "BLE scan failed: code=$errorCode")
            isScanning.set(false)
            isConnecting.set(false)
            nextAllowedScanMs = System.currentTimeMillis() + 3000L
        }
    }

    @SuppressLint("MissingPermission")
    fun startScan() {
        if (adapter?.isEnabled != true || isAuthBlocked()) {
            isScanning.set(false)
            return
        }

        val now = System.currentTimeMillis()
        if (now < nextAllowedScanMs) return

        val scanner = adapter?.bluetoothLeScanner
        if (scanner == null || bleManager.isConnected || isConnecting.get()) return

        if (isScanning.get()) {
            // Periodically cycle scanning after 10s to prevent Android throttle
            if (now - lastScanStartMs > 10000) {
                stopScan()
            } else {
                return
            }
        }

        try {
            val settings = ScanSettings.Builder()
                .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
                .build()

            if (!isScanning.compareAndSet(false, true)) return
            lastScanStartMs = now
            // Scan without strict filters for broad compatibility across Android versions/MIUI
            scanner.startScan(null, settings, scanCallback)
            Log.i(TAG, "Started scanning for ebiketerm...")
        } catch (e: Exception) {
            Log.e(TAG, "Error starting BLE scan", e)
            isScanning.set(false)
        }
    }

    @SuppressLint("MissingPermission")
    fun stopScan() {
        if (!isScanning.compareAndSet(true, false)) return
        try {
            adapter?.bluetoothLeScanner?.stopScan(scanCallback)
            Log.i(TAG, "Stopped BLE scan")
        } catch (e: Exception) {
            Log.e(TAG, "Error stopping BLE scan", e)
        }
    }

    fun reset() {
        stopScan()
        isConnecting.set(false)
        isScanning.set(false)
        nextAllowedScanMs = 0L
    }
}
