package com.ebiketerm.companion.data.repository

import android.content.ContentValues
import android.content.Context
import com.ebiketerm.companion.data.db.EbiketermDbHelper
import com.ebiketerm.companion.data.model.ServiceCategory
import com.ebiketerm.companion.data.model.ServiceHistoryRecord
import com.ebiketerm.companion.data.model.ServiceItem

class ServiceRepository(context: Context) {
    private val dbHelper = EbiketermDbHelper.getInstance(context)

    fun getServiceItems(vehicleId: String): List<ServiceItem> {
        val list = mutableListOf<ServiceItem>()
        val db = dbHelper.readableDatabase
        val cursor = db.rawQuery(
            "SELECT * FROM ${EbiketermDbHelper.TABLE_SERVICE_ITEMS} WHERE vehicle_id = ? ORDER BY id ASC",
            arrayOf(vehicleId)
        )
        cursor.use {
            while (it.moveToNext()) {
                val catStr = it.getString(it.getColumnIndexOrThrow("category"))
                val category = try { ServiceCategory.valueOf(catStr) } catch (_: Exception) { ServiceCategory.GENERAL }
                list.add(
                    ServiceItem(
                        id = it.getLong(it.getColumnIndexOrThrow("id")),
                        vehicleId = it.getString(it.getColumnIndexOrThrow("vehicle_id")),
                        category = category,
                        title = it.getString(it.getColumnIndexOrThrow("title")),
                        description = it.getString(it.getColumnIndexOrThrow("description")),
                        intervalKm = it.getDouble(it.getColumnIndexOrThrow("interval_km")),
                        lastServiceOdoKm = it.getDouble(it.getColumnIndexOrThrow("last_service_odo_km")),
                        lastServiceDate = it.getLong(it.getColumnIndexOrThrow("last_service_date")),
                        warningThresholdPct = it.getFloat(it.getColumnIndexOrThrow("warning_threshold_pct"))
                    )
                )
            }
        }
        return list
    }

    fun recordService(
        vehicleId: String,
        serviceItemId: Long,
        currentOdo: Double,
        notes: String = "",
        costUah: Double = 0.0
    ) {
        val db = dbHelper.writableDatabase
        db.beginTransaction()
        try {
            // 1. Get current item title
            var title = "Сервісне обслуговування"
            val cursor = db.rawQuery(
                "SELECT title FROM ${EbiketermDbHelper.TABLE_SERVICE_ITEMS} WHERE id = ?",
                arrayOf(serviceItemId.toString())
            )
            cursor.use {
                if (it.moveToFirst()) {
                    title = it.getString(0)
                }
            }

            // 2. Update service item last service ODO & date
            val now = System.currentTimeMillis()
            val cvItem = ContentValues().apply {
                put("last_service_odo_km", currentOdo)
                put("last_service_date", now)
            }
            db.update(EbiketermDbHelper.TABLE_SERVICE_ITEMS, cvItem, "id = ?", arrayOf(serviceItemId.toString()))

            // 3. Add to service history
            val cvHistory = ContentValues().apply {
                put("vehicle_id", vehicleId)
                put("service_item_id", serviceItemId)
                put("service_title", title)
                put("odo_km", currentOdo)
                put("date", now)
                put("notes", notes)
                put("cost_uah", costUah)
            }
            db.insert(EbiketermDbHelper.TABLE_SERVICE_HISTORY, null, cvHistory)

            db.setTransactionSuccessful()
        } finally {
            db.endTransaction()
        }
    }

    fun getServiceHistory(vehicleId: String): List<ServiceHistoryRecord> {
        val list = mutableListOf<ServiceHistoryRecord>()
        val db = dbHelper.readableDatabase
        val cursor = db.rawQuery(
            "SELECT * FROM ${EbiketermDbHelper.TABLE_SERVICE_HISTORY} WHERE vehicle_id = ? ORDER BY date DESC",
            arrayOf(vehicleId)
        )
        cursor.use {
            while (it.moveToNext()) {
                list.add(
                    ServiceHistoryRecord(
                        id = it.getLong(it.getColumnIndexOrThrow("id")),
                        vehicleId = it.getString(it.getColumnIndexOrThrow("vehicle_id")),
                        serviceItemId = it.getLong(it.getColumnIndexOrThrow("service_item_id")),
                        serviceTitle = it.getString(it.getColumnIndexOrThrow("service_title")),
                        odoKm = it.getDouble(it.getColumnIndexOrThrow("odo_km")),
                        date = it.getLong(it.getColumnIndexOrThrow("date")),
                        notes = it.getString(it.getColumnIndexOrThrow("notes")),
                        costUah = it.getDouble(it.getColumnIndexOrThrow("cost_uah"))
                    )
                )
            }
        }
        return list
    }

    fun addCustomServiceItem(item: ServiceItem): Long {
        val db = dbHelper.writableDatabase
        val cv = ContentValues().apply {
            put("vehicle_id", item.vehicleId)
            put("category", item.category.name)
            put("title", item.title)
            put("description", item.description)
            put("interval_km", item.intervalKm)
            put("last_service_odo_km", item.lastServiceOdoKm)
            put("last_service_date", item.lastServiceDate)
            put("warning_threshold_pct", item.warningThresholdPct)
        }
        return db.insert(EbiketermDbHelper.TABLE_SERVICE_ITEMS, null, cv)
    }
}
