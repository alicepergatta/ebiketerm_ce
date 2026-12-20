package com.ebiketerm.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.DirectionsBike
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.ebiketerm.companion.data.model.Vehicle
import com.ebiketerm.companion.ui.theme.*
import java.text.SimpleDateFormat
import java.util.*

@Composable
fun FleetScreen(
    vehicles: List<Vehicle>,
    activeVehicleId: String,
    onSelectVehicle: (String) -> Unit,
    onAddVehicle: (String, String, String, Int) -> Unit,
    modifier: Modifier = Modifier
) {
    var showAddDialog by remember { mutableStateOf(false) }

    val totalFleetOdo = vehicles.sumOf { it.totalOdoKm }

    Column(
        modifier = modifier
            .fillMaxSize()
            .background(Color(0xFF03070D))
            .padding(16.dp)
    ) {
        // --- Fleet Overview Card ---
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
                            text = "КОМЕРЦІЙНИЙ ГАРАЖ / ПАРК",
                            color = CyberCyan,
                            fontSize = 15.sp,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            text = "У парку: ${vehicles.size} од. транспорту",
                            color = Color(0xFFAAAAAA),
                            fontSize = 12.sp
                        )
                    }

                    Button(
                        onClick = { showAddDialog = true },
                        colors = ButtonDefaults.buttonColors(containerColor = CyberCyan),
                        contentPadding = PaddingValues(horizontal = 10.dp, vertical = 6.dp)
                    ) {
                        Icon(Icons.Default.Add, contentDescription = null, tint = Color.Black, modifier = Modifier.size(16.dp))
                        Spacer(modifier = Modifier.width(4.dp))
                        Text("Додати", color = Color.Black, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                    }
                }

                Spacer(modifier = Modifier.height(12.dp))

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Column {
                        Text(text = "ЗАГАЛЬНИЙ ПРОБІГ ПАРКУ", color = Color(0xFF718096), fontSize = 10.sp, fontWeight = FontWeight.SemiBold)
                        Text(text = "%.1f км".format(totalFleetOdo), color = Color.White, fontSize = 15.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
                    }

                    Column {
                        Text(text = "АКТИВНИЙ ТРАНСПОРТ", color = Color(0xFF718096), fontSize = 10.sp, fontWeight = FontWeight.SemiBold)
                        val activeName = vehicles.firstOrNull { it.id == activeVehicleId }?.name ?: "—"
                        Text(text = activeName, color = CyberGreen, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                    }
                }
            }
        }

        Spacer(modifier = Modifier.height(14.dp))

        Text(
            text = "ТРАНСПОРТНІ ЗАСОБИ В СИСТЕМІ",
            color = Color(0xFFAAAAAA),
            fontSize = 12.sp,
            fontWeight = FontWeight.Bold
        )

        Spacer(modifier = Modifier.height(8.dp))

        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            items(vehicles) { v ->
                VehicleCard(
                    vehicle = v,
                    isActive = v.id == activeVehicleId,
                    onSelect = { onSelectVehicle(v.id) }
                )
            }
        }
    }

    if (showAddDialog) {
        AddVehicleDialog(
            onDismiss = { showAddDialog = false },
            onConfirm = { name, model, uuid, cells ->
                onAddVehicle(name, model, uuid, cells)
                showAddDialog = false
            }
        )
    }
}

@Composable
fun VehicleCard(
    vehicle: Vehicle,
    isActive: Boolean,
    onSelect: () -> Unit
) {
    val dateStr = SimpleDateFormat("dd.MM.yyyy HH:mm", Locale.getDefault()).format(Date(vehicle.lastSyncTime))

    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = if (isActive) Color(0xFF0F1A2E) else Color(0xFF0D1424)),
        shape = RoundedCornerShape(10.dp),
        border = if (isActive) ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(CyberCyan)) else null
    ) {
        Column(modifier = Modifier.padding(14.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Icon(
                        Icons.Default.DirectionsBike,
                        contentDescription = null,
                        tint = if (isActive) CyberCyan else Color(0xFF718096),
                        modifier = Modifier.size(20.dp)
                    )
                    Spacer(modifier = Modifier.width(8.dp))
                    Column {
                        Text(
                            text = vehicle.name,
                            color = Color.White,
                            fontSize = 15.sp,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            text = vehicle.model,
                            color = Color(0xFF8892B0),
                            fontSize = 12.sp
                        )
                    }
                }

                if (isActive) {
                    Surface(
                        color = CyberGreen.copy(alpha = 0.2f),
                        shape = RoundedCornerShape(4.dp)
                    ) {
                        Text(
                            text = "АКТИВНИЙ",
                            color = CyberGreen,
                            fontSize = 11.sp,
                            fontWeight = FontWeight.Bold,
                            modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
                        )
                    }
                } else {
                    OutlinedButton(
                        onClick = onSelect,
                        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                    ) {
                        Text("Вибрати", color = CyberCyan, fontSize = 11.sp)
                    }
                }
            }

            Spacer(modifier = Modifier.height(10.dp))

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Column {
                    Text(text = "Одометр", color = Color(0xFF718096), fontSize = 11.sp)
                    Text(text = "%.1f км".format(vehicle.totalOdoKm), color = Color.White, fontSize = 14.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
                }

                Column {
                    Text(text = "Батарея", color = Color(0xFF718096), fontSize = 11.sp)
                    Text(text = "${vehicle.batteryCells}S (%.1fV max)".format(vehicle.totalMaxVoltage), color = Color.White, fontSize = 13.sp, fontFamily = FontFamily.Monospace)
                }

                Column(horizontalAlignment = Alignment.End) {
                    Text(text = "VESC UUID", color = Color(0xFF718096), fontSize = 11.sp)
                    val shortUuid = if (vehicle.vescUuid.length > 12) vehicle.vescUuid.take(11) + "…" else vehicle.vescUuid
                    Text(text = if (shortUuid.isEmpty()) "не прив'язано" else shortUuid, color = CyberCyan, fontSize = 11.sp, fontFamily = FontFamily.Monospace)
                }
            }
        }
    }
}

@Composable
fun AddVehicleDialog(
    onDismiss: () -> Unit,
    onConfirm: (name: String, model: String, uuid: String, cells: Int) -> Unit
) {
    var name by remember { mutableStateOf("") }
    var model by remember { mutableStateOf("") }
    var uuid by remember { mutableStateOf("") }
    var cellsStr by remember { mutableStateOf("14") }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Додати транспортний засіб", color = CyberCyan, fontWeight = FontWeight.Bold) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it },
                    label = { Text("Назва (напр. Stealth Cruiser)") },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true
                )
                OutlinedTextField(
                    value = model,
                    onValueChange = { model = it },
                    label = { Text("Модель / Конфігурація") },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true
                )
                OutlinedTextField(
                    value = uuid,
                    onValueChange = { uuid = it },
                    label = { Text("VESC UUID (необов'язково)") },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true
                )
                OutlinedTextField(
                    value = cellsStr,
                    onValueChange = { cellsStr = it },
                    label = { Text("Кількість банок (S, напр. 10, 13, 14, 20)") },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true
                )
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    if (name.isNotBlank()) {
                        val cells = cellsStr.toIntOrNull() ?: 14
                        onConfirm(name, model, uuid, cells)
                    }
                },
                colors = ButtonDefaults.buttonColors(containerColor = CyberCyan)
            ) {
                Text("Зберегти", color = Color.Black, fontWeight = FontWeight.Bold)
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
