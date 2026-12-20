package com.ebiketerm.companion.data.repository

import android.content.ContentValues
import android.content.Context
import com.ebiketerm.companion.data.db.EbiketermDbHelper
import com.ebiketerm.companion.data.model.RideLog

class RideLogRepository(context: Context) {
    private val dbHelper = EbiketermDbHelper.getInstance(context)

    fun getRideLogs(vehicleId: String): List<RideLog> {
        val list = mutableListOf<RideLog>()
        val db = dbHelper.readableDatabase
        val cursor = db.rawQuery(
            "SELECT * FROM ${EbiketermDbHelper.TABLE_RIDE_LOGS} WHERE vehicle_id = ? ORDER BY filename DESC",
            arrayOf(vehicleId)
        )
        cursor.use {
            while (it.moveToNext()) {
                list.add(
                    RideLog(
                        id = it.getLong(it.getColumnIndexOrThrow("id")),
                        vehicleId = it.getString(it.getColumnIndexOrThrow("vehicle_id")),
                        filename = it.getString(it.getColumnIndexOrThrow("filename")),
                        dateStr = it.getString(it.getColumnIndexOrThrow("date_str")),
                        durationSec = it.getInt(it.getColumnIndexOrThrow("duration_sec")),
                        distanceKm = it.getDouble(it.getColumnIndexOrThrow("distance_km")),
                        energyWh = it.getDouble(it.getColumnIndexOrThrow("energy_wh")),
                        whPerKm = it.getDouble(it.getColumnIndexOrThrow("wh_per_km")),
                        maxSpeedKmh = it.getDouble(it.getColumnIndexOrThrow("max_speed_kmh")),
                        avgSpeedKmh = it.getDouble(it.getColumnIndexOrThrow("avg_speed_kmh")),
                        maxCurrentA = it.getDouble(it.getColumnIndexOrThrow("max_current_a")),
                        maxPowerW = it.getDouble(it.getColumnIndexOrThrow("max_power_w")),
                        maxTempFet = it.getDouble(it.getColumnIndexOrThrow("max_temp_fet")),
                        maxTempMotor = it.getDouble(it.getColumnIndexOrThrow("max_temp_motor")),
                        minVoltageV = it.getDouble(it.getColumnIndexOrThrow("min_voltage_v")),
                        maxVoltageV = it.getDouble(it.getColumnIndexOrThrow("max_voltage_v")),
                        sampleCount = it.getInt(it.getColumnIndexOrThrow("sample_count")),
                        importedAt = it.getLong(it.getColumnIndexOrThrow("imported_at"))
                    )
                )
            }
        }
        return list
    }

    fun isLogImported(filename: String): Boolean {
        val db = dbHelper.readableDatabase
        val cursor = db.rawQuery(
            "SELECT id FROM ${EbiketermDbHelper.TABLE_RIDE_LOGS} WHERE filename = ?",
            arrayOf(filename)
        )
        cursor.use {
            return it.moveToFirst()
        }
    }

    fun saveRideLog(log: RideLog): Long {
        val db = dbHelper.writableDatabase
        val cv = ContentValues().apply {
            put("vehicle_id", log.vehicleId)
            put("filename", log.filename)
            put("date_str", log.dateStr)
            put("duration_sec", log.durationSec)
            put("distance_km", log.distanceKm)
            put("energy_wh", log.energyWh)
            put("wh_per_km", log.whPerKm)
            put("max_speed_kmh", log.maxSpeedKmh)
            put("avg_speed_kmh", log.avgSpeedKmh)
            put("max_current_a", log.maxCurrentA)
            put("max_power_w", log.maxPowerW)
            put("max_temp_fet", log.maxTempFet)
            put("max_temp_motor", log.maxTempMotor)
            put("min_voltage_v", log.minVoltageV)
            put("max_voltage_v", log.maxVoltageV)
            put("sample_count", log.sampleCount)
            put("imported_at", log.importedAt)
        }
        return db.insertWithOnConflict(
            EbiketermDbHelper.TABLE_RIDE_LOGS,
            null,
            cv,
            android.database.sqlite.SQLiteDatabase.CONFLICT_REPLACE
        )
    }
}
