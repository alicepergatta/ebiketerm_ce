package com.ebiketerm.companion.data.db

import android.content.ContentValues
import android.content.Context
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import com.ebiketerm.companion.data.model.RideLog
import com.ebiketerm.companion.data.model.ServiceCategory
import com.ebiketerm.companion.data.model.ServiceHistoryRecord
import com.ebiketerm.companion.data.model.ServiceItem
import com.ebiketerm.companion.data.model.Vehicle

class EbiketermDbHelper private constructor(context: Context) : SQLiteOpenHelper(context.applicationContext, DATABASE_NAME, null, DATABASE_VERSION) {

    companion object {
        @Volatile
        private var INSTANCE: EbiketermDbHelper? = null

        fun getInstance(context: Context): EbiketermDbHelper {
            return INSTANCE ?: synchronized(this) {
                INSTANCE ?: EbiketermDbHelper(context.applicationContext).also { INSTANCE = it }
            }
        }

        const val DATABASE_NAME = "ebiketerm.db"
        const val DATABASE_VERSION = 1

        const val TABLE_VEHICLES = "vehicles"
        const val TABLE_SERVICE_ITEMS = "service_items"
        const val TABLE_SERVICE_HISTORY = "service_history"
        const val TABLE_RIDE_LOGS = "ride_logs"

        const val DEFAULT_VEHICLE_ID = "v_ebike_alpha_1"
        const val VESC_UUID_CURRENT = "3A:00:59:00:18:51:34:30:37:35:37:39"
    }

    override fun onCreate(db: SQLiteDatabase) {
        db.execSQL(
            """
            CREATE TABLE $TABLE_VEHICLES (
                id TEXT PRIMARY KEY,
                name TEXT NOT NULL,
                model TEXT NOT NULL,
                vesc_uuid TEXT DEFAULT '',
                total_odo_km REAL DEFAULT 0.0,
                battery_cells INTEGER DEFAULT 14,
                battery_min_v REAL DEFAULT 3.0,
                battery_max_v REAL DEFAULT 4.2,
                last_sync_time INTEGER DEFAULT 0,
                is_primary INTEGER DEFAULT 0
            )
            """.trimIndent()
        )

        db.execSQL(
            """
            CREATE TABLE $TABLE_SERVICE_ITEMS (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                vehicle_id TEXT NOT NULL,
                category TEXT NOT NULL,
                title TEXT NOT NULL,
                description TEXT DEFAULT '',
                interval_km REAL NOT NULL,
                last_service_odo_km REAL DEFAULT 0.0,
                last_service_date INTEGER DEFAULT 0,
                warning_threshold_pct REAL DEFAULT 0.85,
                FOREIGN KEY(vehicle_id) REFERENCES $TABLE_VEHICLES(id) ON DELETE CASCADE
            )
            """.trimIndent()
        )

        db.execSQL(
            """
            CREATE TABLE $TABLE_SERVICE_HISTORY (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                vehicle_id TEXT NOT NULL,
                service_item_id INTEGER NOT NULL,
                service_title TEXT NOT NULL,
                odo_km REAL NOT NULL,
                date INTEGER NOT NULL,
                notes TEXT DEFAULT '',
                cost_uah REAL DEFAULT 0.0,
                FOREIGN KEY(vehicle_id) REFERENCES $TABLE_VEHICLES(id) ON DELETE CASCADE
            )
            """.trimIndent()
        )

        db.execSQL(
            """
            CREATE TABLE $TABLE_RIDE_LOGS (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                vehicle_id TEXT NOT NULL,
                filename TEXT NOT NULL UNIQUE,
                date_str TEXT NOT NULL,
                duration_sec INTEGER DEFAULT 0,
                distance_km REAL DEFAULT 0.0,
                energy_wh REAL DEFAULT 0.0,
                wh_per_km REAL DEFAULT 0.0,
                max_speed_kmh REAL DEFAULT 0.0,
                avg_speed_kmh REAL DEFAULT 0.0,
                max_current_a REAL DEFAULT 0.0,
                max_power_w REAL DEFAULT 0.0,
                max_temp_fet REAL DEFAULT 0.0,
                max_temp_motor REAL DEFAULT 0.0,
                min_voltage_v REAL DEFAULT 0.0,
                max_voltage_v REAL DEFAULT 0.0,
                sample_count INTEGER DEFAULT 0,
                imported_at INTEGER DEFAULT 0,
                FOREIGN KEY(vehicle_id) REFERENCES $TABLE_VEHICLES(id) ON DELETE CASCADE
            )
            """.trimIndent()
        )

        // Seed initial default vehicle
        seedDefaultData(db)
    }

    override fun onConfigure(db: SQLiteDatabase) {
        super.onConfigure(db)
        db.enableWriteAheadLogging()
        db.setForeignKeyConstraintsEnabled(true)
    }

    override fun onUpgrade(db: SQLiteDatabase, oldVersion: Int, newVersion: Int) {
        // Безпечна міграція без знищення історії обслуговування та логів користувача
        android.util.Log.w("EbiketermDbHelper", "DB upgrade $oldVersion -> $newVersion (preserving tables)")
    }

    private fun seedDefaultData(db: SQLiteDatabase) {
        val now = System.currentTimeMillis()

        // 1. Primary Vehicle
        val cvVehicle = ContentValues().apply {
            put("id", DEFAULT_VEHICLE_ID)
            put("name", "ebiketerm #1 (Flipsky 75100)")
            put("model", "Enduro Custom 14S Li-ion")
            put("vesc_uuid", VESC_UUID_CURRENT)
            put("total_odo_km", 142.5)
            put("battery_cells", 14)
            put("battery_min_v", 3.0f)
            put("battery_max_v", 4.2f)
            put("last_sync_time", now)
            put("is_primary", 1)
        }
        db.insert(TABLE_VEHICLES, null, cvVehicle)

        // 2. Secondary Vehicle (Demonstrates commercial fleet / multi-bike capability)
        val cvVehicle2 = ContentValues().apply {
            put("id", "v_ebike_city_2")
            put("name", "City Cruiser #2")
            put("model", "Hardtail Commuter 10S")
            put("vesc_uuid", "1B:2C:3D:4E:5F:6A:7B:8C:9D:0E:1F:20")
            put("total_odo_km", 850.0)
            put("battery_cells", 10)
            put("battery_min_v", 3.0f)
            put("battery_max_v", 4.2f)
            put("last_sync_time", now - 86400000)
            put("is_primary", 0)
        }
        db.insert(TABLE_VEHICLES, null, cvVehicle2)

        // Standard maintenance items for primary vehicle
        val items = listOf(
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.CHAIN,
                title = "Чистка та змащування ланцюга",
                description = "Очистити від піску, нанести сухе парафінове мастило",
                intervalKm = 200.0,
                lastServiceOdoKm = 10.0,
                lastServiceDate = now - 5L * 86400000L
            ),
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.CHAIN,
                title = "Знос ланцюга (0.75% калібр)",
                description = "Перевірка калібром; заміна для збереження зірок касети",
                intervalKm = 1500.0,
                lastServiceOdoKm = 0.0,
                lastServiceDate = now - 30L * 86400000L
            ),
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.BRAKES,
                title = "Передні гальмівні колодки",
                description = "Товщина феродо > 1 мм, огляд ротора",
                intervalKm = 1000.0,
                lastServiceOdoKm = 0.0,
                lastServiceDate = now - 20L * 86400000L
            ),
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.BRAKES,
                title = "Задні гальмівні колодки",
                description = "Контроль зносу з урахуванням рекуперативного гальма",
                intervalKm = 1200.0,
                lastServiceOdoKm = 0.0,
                lastServiceDate = now - 20L * 86400000L
            ),
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.SUSPENSION,
                title = "Вилка: Мале ТО штанів",
                description = "Заміна масла в штанях (50 мотогодин), чистка поролонових кілець і пильників",
                intervalKm = 1000.0,
                lastServiceOdoKm = 0.0,
                lastServiceDate = now - 15L * 86400000L
            ),
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.SUSPENSION,
                title = "Вилка/Амортизатор: Повне ТО демпфера",
                description = "Заміна гідравлічного масла у демпфері та ремкомплекту O-ring",
                intervalKm = 3000.0,
                lastServiceOdoKm = 0.0,
                lastServiceDate = now - 60L * 86400000L
            ),
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.BRAKES,
                title = "Гідравліка: Прокачка гальм",
                description = "Заміна мінерального масла / DOT, видалення бульбашок повітря",
                intervalKm = 2500.0,
                lastServiceOdoKm = 0.0,
                lastServiceDate = now - 40L * 86400000L
            ),
            ServiceItem(
                vehicleId = DEFAULT_VEHICLE_ID,
                category = ServiceCategory.TIRES,
                title = "Тиск та стан покришок",
                description = "Перевірка тиску за манометром (2.2-2.8 bar) та огляд бічних кордів",
                intervalKm = 250.0,
                lastServiceOdoKm = 50.0,
                lastServiceDate = now - 3L * 86400000L
            )
        )

        for (item in items) {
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
            db.insert(TABLE_SERVICE_ITEMS, null, cv)
        }
    }
}
