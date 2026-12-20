package com.ebiketerm.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CloudDownload
import androidx.compose.material.icons.filled.Speed
import androidx.compose.material.icons.filled.TrendingUp
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.ebiketerm.companion.data.model.RideLog
import com.ebiketerm.companion.data.sync.LogSyncManager
import com.ebiketerm.companion.ui.theme.*

@Composable
fun LogsScreen(
    rideLogs: List<RideLog>,
    isSyncing: Boolean,
    syncStatus: String?,
    onSyncLogsClick: () -> Unit,
    modifier: Modifier = Modifier
) {
    val totalDistance = rideLogs.sumOf { it.distanceKm }
    val totalEnergy = rideLogs.sumOf { it.energyWh }
    val avgWhKm = if (totalDistance > 0.5) totalEnergy / totalDistance else 0.0
    val maxAllTimeSpeed = rideLogs.maxOfOrNull { it.maxSpeedKmh } ?: 0.0

    Column(
        modifier = modifier
            .fillMaxSize()
            .background(Color(0xFF03070D))
            .padding(16.dp)
    ) {
        // --- Top Summary Card ---
        Card(
            modifier = Modifier.fillMaxWidth(),
            colors = CardDefaults.cardColors(containerColor = Color(0xFF0A101D)),
            shape = RoundedCornerShape(12.dp)
        ) {
            Column(modifier = Modifier.padding(16.dp)) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column {
                        Text(
                            text = "АНАЛІТИКА ТА БЕКАП ЛОГІВ",
                            color = CyberCyan,
                            fontSize = 15.sp,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            text = "Синхронізовано сесій: ${rideLogs.size}",
                            color = Color(0xFFAAAAAA),
                            fontSize = 12.sp
                        )
                    }

                    Button(
                        onClick = onSyncLogsClick,
                        enabled = !isSyncing,
                        colors = ButtonDefaults.buttonColors(containerColor = CyberCyan),
                        contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp)
                    ) {
                        if (isSyncing) {
                            CircularProgressIndicator(
                                modifier = Modifier.size(16.dp),
                                color = Color.Black,
                                strokeWidth = 2.dp
                            )
                            Spacer(modifier = Modifier.width(6.dp))
                            Text("Синхронізація...", color = Color.Black, fontSize = 12.sp)
                        } else {
                            Icon(Icons.Default.CloudDownload, contentDescription = null, tint = Color.Black, modifier = Modifier.size(16.dp))
                            Spacer(modifier = Modifier.width(6.dp))
                            Text("Синхронізувати", color = Color.Black, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                        }
                    }
                }

                syncStatus?.let { status ->
                    Spacer(modifier = Modifier.height(8.dp))
                    Text(
                        text = status,
                        color = if (status.contains("Помилка", ignoreCase = true)) CyberRed else CyberGreen,
                        fontSize = 12.sp,
                        fontFamily = FontFamily.Monospace
                    )
                }

                Spacer(modifier = Modifier.height(14.dp))

                // Stats row
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    SummaryMetric(label = "ПРОБІГ В ЛОГАХ", value = "%.1f км".format(totalDistance))
                    SummaryMetric(label = "СЕРЕДНІЙ Wh/km", value = "%.1f".format(avgWhKm))
                    SummaryMetric(label = "МАКС. ШВИДКІСТЬ", value = "%.0f км/год".format(maxAllTimeSpeed))
                }
            }
        }

        Spacer(modifier = Modifier.height(14.dp))

        Text(
            text = "ЗБЕРЕЖЕНІ ПОЇЗДКИ (SD-КАРТА LOWER)",
            color = Color(0xFFAAAAAA),
            fontSize = 12.sp,
            fontWeight = FontWeight.Bold
        )

        Spacer(modifier = Modifier.height(8.dp))

        if (rideLogs.isEmpty()) {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f),
                contentAlignment = Alignment.Center
            ) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Text(
                        text = "Логів ще не завантажено",
                        color = Color(0xFF64748B),
                        fontSize = 14.sp
                    )
                    Spacer(modifier = Modifier.height(6.dp))
                    Text(
                        text = "Підключіться по Bluetooth до контролера та натисніть «Синхронізувати» (або через Wi-Fi)",
                        color = Color(0xFF475569),
                        fontSize = 12.sp
                    )
                }
            }
        } else {
            LazyColumn(
                modifier = Modifier.fillMaxSize(),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                items(rideLogs) { log ->
                    RideLogCard(log)
                }
            }
        }
    }
}

@Composable
fun SummaryMetric(label: String, value: String) {
    Column {
        Text(text = label, color = Color(0xFF718096), fontSize = 10.sp, fontWeight = FontWeight.SemiBold)
        Text(text = value, color = Color.White, fontSize = 14.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
    }
}

@Composable
fun RideLogCard(log: RideLog) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = Color(0xFF0D1424)),
        shape = RoundedCornerShape(10.dp)
    ) {
        Column(modifier = Modifier.padding(14.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Icon(
                        Icons.Default.TrendingUp,
                        contentDescription = null,
                        tint = CyberCyan,
                        modifier = Modifier.size(18.dp)
                    )
                    Spacer(modifier = Modifier.width(6.dp))
                    Text(
                        text = log.dateStr,
                        color = Color.White,
                        fontSize = 14.sp,
                        fontWeight = FontWeight.Bold
                    )
                }

                Text(
                    text = "${log.durationSec / 60} хв ${log.durationSec % 60} с",
                    color = Color(0xFFAAAAAA),
                    fontSize = 12.sp,
                    fontFamily = FontFamily.Monospace
                )
            }

            Spacer(modifier = Modifier.height(8.dp))

            // Main metrics
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Column {
                    Text(text = "Дистанція", color = Color(0xFF718096), fontSize = 11.sp)
                    Text(text = "%.2f км".format(log.distanceKm), color = CyberCyan, fontSize = 15.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
                }

                Column {
                    Text(text = "Споживання", color = Color(0xFF718096), fontSize = 11.sp)
                    Text(text = "%.1f Wh (%.1f Wh/km)".format(log.energyWh, log.whPerKm), color = Color.White, fontSize = 13.sp, fontFamily = FontFamily.Monospace)
                }

                Column {
                    Text(text = "Макс. шв.", color = Color(0xFF718096), fontSize = 11.sp)
                    Text(text = "%.1f км/год".format(log.maxSpeedKmh), color = CyberYellow, fontSize = 14.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
                }
            }

            Spacer(modifier = Modifier.height(6.dp))

            // Secondary metrics (Thermals & Power)
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = "FET: %.0f°C | Мотор: %.0f°C".format(log.maxTempFet, log.maxTempMotor),
                    color = Color(0xFF8892B0),
                    fontSize = 11.sp,
                    fontFamily = FontFamily.Monospace
                )
                Text(
                    text = "Пік: %.0f W (%.1f A)".format(log.maxPowerW, log.maxCurrentA),
                    color = Color(0xFF8892B0),
                    fontSize = 11.sp,
                    fontFamily = FontFamily.Monospace
                )
            }
        }
    }
}
