package com.ebiketerm.companion.data.repository

import android.content.ContentValues
import android.content.Context
import com.ebiketerm.companion.data.db.EbiketermDbHelper
import com.ebiketerm.companion.data.model.Vehicle

class VehicleRepository(context: Context) {
    private val dbHelper = EbiketermDbHelper.getInstance(context)

    fun getAllVehicles(): List<Vehicle> {
        val list = mutableListOf<Vehicle>()
        val db = dbHelper.readableDatabase
        val cursor = db.rawQuery("SELECT * FROM ${EbiketermDbHelper.TABLE_VEHICLES} ORDER BY is_primary DESC, name ASC", null)
        cursor.use {
            while (it.moveToNext()) {
                list.add(
                    Vehicle(
                        id = it.getString(it.getColumnIndexOrThrow("id")),
                        name = it.getString(it.getColumnIndexOrThrow("name")),
                        model = it.getString(it.getColumnIndexOrThrow("model")),
                        vescUuid = it.getString(it.getColumnIndexOrThrow("vesc_uuid")),
                        totalOdoKm = it.getDouble(it.getColumnIndexOrThrow("total_odo_km")),
                        batteryCells = it.getInt(it.getColumnIndexOrThrow("battery_cells")),
                        batteryMinV = it.getFloat(it.getColumnIndexOrThrow("battery_min_v")),
                        batteryMaxV = it.getFloat(it.getColumnIndexOrThrow("battery_max_v")),
                        lastSyncTime = it.getLong(it.getColumnIndexOrThrow("last_sync_time")),
                        isPrimary = it.getInt(it.getColumnIndexOrThrow("is_primary")) == 1
                    )
                )
            }
        }
        return list
    }

    fun getPrimaryVehicle(): Vehicle? {
        val list = getAllVehicles()
        return list.firstOrNull { it.isPrimary } ?: list.firstOrNull()
    }

    fun setPrimaryVehicle(id: String) {
        val db = dbHelper.writableDatabase
        db.beginTransaction()
        try {
            db.execSQL("UPDATE ${EbiketermDbHelper.TABLE_VEHICLES} SET is_primary = 0")
            db.execSQL("UPDATE ${EbiketermDbHelper.TABLE_VEHICLES} SET is_primary = 1 WHERE id = ?", arrayOf(id))
            db.setTransactionSuccessful()
        } finally {
            db.endTransaction()
        }
    }

    fun updateVehicleOdo(vehicleId: String, odoKm: Double) {
        val db = dbHelper.writableDatabase
        val cv = ContentValues().apply {
            put("total_odo_km", odoKm)
            put("last_sync_time", System.currentTimeMillis())
        }
        db.update(EbiketermDbHelper.TABLE_VEHICLES, cv, "id = ?", arrayOf(vehicleId))
    }

    fun saveVehicle(vehicle: Vehicle) {
        val db = dbHelper.writableDatabase
        val cv = ContentValues().apply {
            put("id", vehicle.id)
            put("name", vehicle.name)
            put("model", vehicle.model)
            put("vesc_uuid", vehicle.vescUuid)
            put("total_odo_km", vehicle.totalOdoKm)
            put("battery_cells", vehicle.batteryCells)
            put("battery_min_v", vehicle.batteryMinV)
            put("battery_max_v", vehicle.batteryMaxV)
            put("last_sync_time", vehicle.lastSyncTime)
            put("is_primary", if (vehicle.isPrimary) 1 else 0)
        }
        db.insertWithOnConflict(
            EbiketermDbHelper.TABLE_VEHICLES,
            null,
            cv,
            android.database.sqlite.SQLiteDatabase.CONFLICT_REPLACE
        )
    }
}
