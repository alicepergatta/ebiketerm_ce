package com.ebiketerm.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.ebiketerm.companion.data.model.ServiceCategory
import com.ebiketerm.companion.data.model.ServiceHistoryRecord
import com.ebiketerm.companion.data.model.ServiceItem
import com.ebiketerm.companion.data.model.Vehicle
import com.ebiketerm.companion.ui.theme.*
import java.text.SimpleDateFormat
import java.util.*

@Composable
fun ServiceScreen(
    vehicle: Vehicle,
    serviceItems: List<ServiceItem>,
    serviceHistory: List<ServiceHistoryRecord>,
    currentOdo: Double,
    onRecordService: (Long, Double, String, Double) -> Unit,
    modifier: Modifier = Modifier
) {
    var selectedCategory by remember { mutableStateOf<ServiceCategory?>(null) }
    var serviceDialogItem by remember { mutableStateOf<ServiceItem?>(null) }

    val overdueCount = serviceItems.count { it.isOverdue(currentOdo) }
    val warningCount = serviceItems.count { it.isWarning(currentOdo) }

    val filteredItems = if (selectedCategory == null) {
        serviceItems
    } else {
        serviceItems.filter { it.category == selectedCategory }
    }

    Column(
        modifier = modifier
            .fillMaxSize()
            .background(Color(0xFF03070D))
            .padding(16.dp)
    ) {
        // --- Header Card ---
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
                            text = vehicle.name,
                            color = CyberCyan,
                            fontSize = 18.sp,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            text = "Поточний ODO: %.1f км".format(currentOdo),
                            color = Color(0xFFAAAAAA),
                            fontSize = 14.sp,
                            fontFamily = FontFamily.Monospace
                        )
                    }

                    // Alert Badges
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        if (overdueCount > 0) {
                            Surface(
                                color = CyberRed.copy(alpha = 0.2f),
                                border = ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(CyberRed)),
                                shape = RoundedCornerShape(6.dp)
                            ) {
                                Text(
                                    text = "УВАГА: $overdueCount",
                                    color = CyberRed,
                                    fontSize = 12.sp,
                                    fontWeight = FontWeight.Bold,
                                    modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp)
                                )
                            }
                        } else {
                            Surface(
                                color = CyberGreen.copy(alpha = 0.2f),
                                shape = RoundedCornerShape(6.dp)
                            ) {
                                Text(
                                    text = "ВСЕ В НОРМІ",
                                    color = CyberGreen,
                                    fontSize = 12.sp,
                                    fontWeight = FontWeight.Bold,
                                    modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp)
                                )
                            }
                        }
                    }
                }
            }
        }

        Spacer(modifier = Modifier.height(12.dp))

        // --- Category Filters ---
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            FilterChip(
                selected = selectedCategory == null,
                onClick = { selectedCategory = null },
                label = { Text("ВСІ (${serviceItems.size})", fontSize = 11.sp) },
                colors = FilterChipDefaults.filterChipColors(
                    selectedContainerColor = CyberCyan.copy(alpha = 0.25f),
                    selectedLabelColor = CyberCyan,
                    labelColor = Color(0xFF888888)
                )
            )
            FilterChip(
                selected = selectedCategory == ServiceCategory.CHAIN,
                onClick = { selectedCategory = ServiceCategory.CHAIN },
                label = { Text("ЛАНЦЮГ", fontSize = 11.sp) },
                colors = FilterChipDefaults.filterChipColors(
                    selectedContainerColor = CyberCyan.copy(alpha = 0.25f),
                    selectedLabelColor = CyberCyan,
                    labelColor = Color(0xFF888888)
                )
            )
            FilterChip(
                selected = selectedCategory == ServiceCategory.BRAKES,
                onClick = { selectedCategory = ServiceCategory.BRAKES },
                label = { Text("ГАЛЬМА", fontSize = 11.sp) },
                colors = FilterChipDefaults.filterChipColors(
                    selectedContainerColor = CyberCyan.copy(alpha = 0.25f),
                    selectedLabelColor = CyberCyan,
                    labelColor = Color(0xFF888888)
                )
            )
            FilterChip(
                selected = selectedCategory == ServiceCategory.SUSPENSION,
                onClick = { selectedCategory = ServiceCategory.SUSPENSION },
                label = { Text("ВИЛКА", fontSize = 11.sp) },
                colors = FilterChipDefaults.filterChipColors(
                    selectedContainerColor = CyberCyan.copy(alpha = 0.25f),
                    selectedLabelColor = CyberCyan,
                    labelColor = Color(0xFF888888)
                )
            )
        }

        Spacer(modifier = Modifier.height(8.dp))

        // --- Service Items List ---
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            items(filteredItems) { item ->
                ServiceItemCard(
                    item = item,
                    currentOdo = currentOdo,
                    onServiceClick = { serviceDialogItem = item }
                )
            }

            // History header & items
            if (serviceHistory.isNotEmpty()) {
                item {
                    Spacer(modifier = Modifier.height(16.dp))
                    Text(
                        text = "ІСТОРІЯ ОБСЛУГОВУВАННЯ",
                        color = Color(0xFFAAAAAA),
                        fontSize = 13.sp,
                        fontWeight = FontWeight.Bold
                    )
                }

                items(serviceHistory.take(5)) { record ->
                    HistoryRecordCard(record)
                }
            }
        }
    }

    // --- Service Record Dialog ---
    serviceDialogItem?.let { item ->
        RecordServiceDialog(
            item = item,
            currentOdo = currentOdo,
            onDismiss = { serviceDialogItem = null },
            onConfirm = { notes, cost ->
                onRecordService(item.id, currentOdo, notes, cost)
                serviceDialogItem = null
            }
        )
    }
}

@Composable
fun ServiceItemCard(
    item: ServiceItem,
    currentOdo: Double,
    onServiceClick: () -> Unit
) {
    val progress = item.progress(currentOdo)
    val remaining = item.remainingKm(currentOdo)
    val current = item.currentKm(currentOdo)
    val isOverdue = item.isOverdue(currentOdo)
    val isWarning = item.isWarning(currentOdo)

    val progressColor = when {
        isOverdue -> CyberRed
        isWarning -> CyberYellow
        else -> CyberGreen
    }

    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = Color(0xFF0D1424)),
        shape = RoundedCornerShape(10.dp),
        border = if (isOverdue) ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(CyberRed)) else null
    ) {
        Column(modifier = Modifier.padding(14.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = item.title,
                        color = Color.White,
                        fontSize = 15.sp,
                        fontWeight = FontWeight.Bold
                    )
                    Text(
                        text = item.description,
                        color = Color(0xFF8892B0),
                        fontSize = 12.sp
                    )
                }

                if (isOverdue) {
                    Surface(
                        color = CyberRed.copy(alpha = 0.2f),
                        shape = RoundedCornerShape(4.dp)
                    ) {
                        Text(
                            text = "ПОТРІБНЕ ТО!",
                            color = CyberRed,
                            fontSize = 11.sp,
                            fontWeight = FontWeight.Bold,
                            modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
                        )
                    }
                }
            }

            Spacer(modifier = Modifier.height(10.dp))

            // Progress bar
            LinearProgressIndicator(
                progress = progress.coerceIn(0f, 1f),
                modifier = Modifier
                    .fillMaxWidth()
                    .height(6.dp)
                    .clip(RoundedCornerShape(3.dp)),
                color = progressColor,
                trackColor = Color(0xFF1E293B)
            )

            Spacer(modifier = Modifier.height(8.dp))

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Text(
                    text = "%.0f / %.0f км (%.0f%%)".format(current, item.intervalKm, progress * 100),
                    color = Color(0xFFAAAAAA),
                    fontSize = 12.sp,
                    fontFamily = FontFamily.Monospace
                )

                TextButton(
                    onClick = onServiceClick,
                    contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                ) {
                    Icon(
                        Icons.Default.Build,
                        contentDescription = null,
                        tint = CyberCyan,
                        modifier = Modifier.size(14.dp)
                    )
                    Spacer(modifier = Modifier.width(4.dp))
                    Text(
                        text = "Виконано",
                        color = CyberCyan,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                }
            }
        }
    }
}

@Composable
fun HistoryRecordCard(record: ServiceHistoryRecord) {
    val dateStr = SimpleDateFormat("dd.MM.yyyy", Locale.getDefault()).format(Date(record.date))
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = Color(0xFF090D18)),
        shape = RoundedCornerShape(8.dp)
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(10.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Column {
                Text(text = record.serviceTitle, color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
                if (record.notes.isNotEmpty()) {
                    Text(text = record.notes, color = Color(0xFF718096), fontSize = 11.sp)
                }
            }
            Column(horizontalAlignment = Alignment.End) {
                Text(text = "ODO: %.1f км".format(record.odoKm), color = CyberCyan, fontSize = 12.sp, fontFamily = FontFamily.Monospace)
                Text(text = dateStr, color = Color(0xFF718096), fontSize = 11.sp)
            }
        }
    }
}

@Composable
fun RecordServiceDialog(
    item: ServiceItem,
    currentOdo: Double,
    onDismiss: () -> Unit,
    onConfirm: (notes: String, cost: Double) -> Unit
) {
    var notes by remember { mutableStateOf("") }
    var costStr by remember { mutableStateOf("") }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = {
            Text(text = "Зафіксувати ТО", color = CyberCyan, fontWeight = FontWeight.Bold)
        },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(text = item.title, color = Color.White, fontWeight = FontWeight.SemiBold)
                Text(
                    text = "Поточний пробіг: %.1f км (буде збережено як точка відліку)".format(currentOdo),
                    color = Color(0xFFAAAAAA),
                    fontSize = 13.sp
                )
                OutlinedTextField(
                    value = notes,
                    onValueChange = { notes = it },
                    label = { Text("Нотатки (напр. мастило Squirt / колодки D03S)") },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true
                )
                OutlinedTextField(
                    value = costStr,
                    onValueChange = { costStr = it },
                    label = { Text("Вартість (₴ грн, необов'язково)") },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true
                )
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    val cost = costStr.toDoubleOrNull() ?: 0.0
                    onConfirm(notes, cost)
                },
                colors = ButtonDefaults.buttonColors(containerColor = CyberCyan)
            ) {
                Text("Підтвердити", color = Color(0xFF03070D), fontWeight = FontWeight.Bold)
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text("Скасувати", color = Color(0xFFAAAAAA))
            }
        },
        containerColor = Color(0xFF0F172A)
    )
}
