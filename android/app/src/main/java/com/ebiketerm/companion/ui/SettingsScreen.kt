package com.ebiketerm.companion.ui

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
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
import com.ebiketerm.companion.BuildConfig
import com.ebiketerm.companion.model.BikeSettings
import com.ebiketerm.companion.model.VehicleTelemetry
import com.ebiketerm.companion.ui.theme.*

@Composable
fun SettingsScreen(
    settings: BikeSettings,
    telemetry: VehicleTelemetry,
    onWriteSetting: (Int, Long) -> Unit,
    onSyncRtc: () -> Unit = {},
    onPowerOff: () -> Unit,
    modifier: Modifier = Modifier
) {
    val scrollState = rememberScrollState()

    var showBleWarningDialog by remember { mutableStateOf(false) }
    var showPowerOffDialog by remember { mutableStateOf(false) }
    var devMenuExpanded by remember { mutableStateOf(false) }

    // Calibration edit states
    var thrMinState by remember(settings.thrMin) { mutableStateOf(settings.thrMin.toString()) }
    var thrMaxState by remember(settings.thrMax) { mutableStateOf(settings.thrMax.toString()) }
    var thrDbState by remember(settings.thrDeadband) { mutableStateOf(settings.thrDeadband.toString()) }
    var brkMinState by remember(settings.brkMin) { mutableStateOf(settings.brkMin.toString()) }
    var brkMaxState by remember(settings.brkMax) { mutableStateOf(settings.brkMax.toString()) }
    var brkDbState by remember(settings.brkDeadband) { mutableStateOf(settings.brkDeadband.toString()) }

    Box(
        modifier = modifier
            .fillMaxSize()
            .background(DarkBackground)
            .padding(14.dp)
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .verticalScroll(scrollState),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            // Header
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Text(
                    text = "НАЛАШТУВАННЯ",
                    color = Color.White,
                    fontSize = 18.sp,
                    fontWeight = FontWeight.Bold,
                    fontFamily = FontFamily.Monospace
                )
                Surface(
                    color = if (telemetry.isConnected) CyberGreen.copy(alpha = 0.15f) else Color(0xFF64748B).copy(alpha = 0.15f),
                    shape = RoundedCornerShape(6.dp)
                ) {
                    Text(
                        text = if (telemetry.isConnected) "BLE СИНХРОНІЗОВАНО" else "ОФЛАЙН",
                        color = if (telemetry.isConnected) CyberGreen else Color(0xFF94A3B8),
                        fontSize = 10.sp,
                        fontWeight = FontWeight.Bold,
                        modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp)
                    )
                }
            }

            // ── 1. БЕЗДРОТОВІ ІНТЕРФЕЙСИ (ВГОРІ) ──
            SettingsCard(title = "Бездротові інтерфейси") {
                // VESC BT
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text("VESC Bluetooth", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                        Text("Живлення зовнішнього BT-модуля VESC (PIN_BT_EN)", color = Color(0xFF94A3B8), fontSize = 11.sp)
                    }
                    Switch(
                        checked = settings.vescBtOn,
                        onCheckedChange = {
                            onWriteSetting(BikeSettings.KEY_VESC_BT, if (it) 1L else 0L)
                        },
                        colors = SwitchDefaults.colors(checkedThumbColor = CyberCyan)
                    )
                }

                Divider(color = Color(0xFF1E293B))

                // Wi-Fi Captive Portal (grayed out while Home Wi-Fi STA is active or moving)
                val portalBlockedBySpeed = telemetry.speedKmh > 1.0f
                val portalBlockedBySta = telemetry.wifiStaOn
                val portalBlocked = portalBlockedBySpeed || portalBlockedBySta
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            "Wi-Fi Точка доступу (Портал)",
                            color = if (portalBlockedBySta) Color(0xFF64748B) else Color.White,
                            fontSize = 13.sp,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            text = when {
                                portalBlockedBySta -> "Заблоковано: активний Wi-Fi STA (Dev)"
                                portalBlockedBySpeed -> "Заблоковано на швидкості (безпека)"
                                else -> "Веб-інтерфейс налаштувань контролера"
                            },
                            color = when {
                                portalBlockedBySta -> Color(0xFF64748B)
                                portalBlockedBySpeed -> CyberRed
                                else -> Color(0xFF94A3B8)
                            },
                            fontSize = 11.sp
                        )
                    }
                    Switch(
                        checked = settings.portalOn && !portalBlockedBySta,
                        enabled = !portalBlocked,
                        onCheckedChange = {
                            onWriteSetting(BikeSettings.KEY_PORTAL, if (it) 1L else 0L)
                        },
                        colors = SwitchDefaults.colors(checkedThumbColor = CyberCyan)
                    )
                }

                Divider(color = Color(0xFF1E293B))

                // LOWER BLE (with strict warning dialog)
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text("Bluetooth контролера (Lower BLE)", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                        Text("BLE зв'язок із цим Android додатком", color = Color(0xFF94A3B8), fontSize = 11.sp)
                    }
                    Switch(
                        checked = settings.lowerBtOn,
                        onCheckedChange = { wantOn ->
                            if (!wantOn) {
                                showBleWarningDialog = true
                            } else {
                                onWriteSetting(BikeSettings.KEY_LOWER_BT, 1L)
                            }
                        },
                        colors = SwitchDefaults.colors(checkedThumbColor = CyberGreen)
                    )
                }
            }

            // ── 2. ОСВІТЛЕННЯ ТА БЕЗПЕКА ──
            SettingsCard(title = "Освітлення та безпека") {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text("Автоматичне світло", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                        Text("Вмикає фару за датчиком освітленості VEML7700", color = Color(0xFF94A3B8), fontSize = 11.sp)
                    }
                    Switch(
                        checked = settings.autolightOn,
                        onCheckedChange = {
                            onWriteSetting(BikeSettings.KEY_AUTOLIGHT, if (it) 1L else 0L)
                        },
                        colors = SwitchDefaults.colors(checkedThumbColor = CyberYellow)
                    )
                }

                Divider(color = Color(0xFF1E293B))

                // Джерело ENV-сенсора (BME280)
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Column {
                        Text("Джерело ENV (BME280)", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                        Text("Авто: пріоритет керма (D) → бокс (L); Середнє: (D+L)/2", color = Color(0xFF94A3B8), fontSize = 11.sp)
                    }
                    val envModes = listOf(
                        0 to "Авто",
                        1 to "Екран",
                        2 to "Низ",
                        3 to "Середнє"
                    )
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        envModes.forEach { (id, label) ->
                            val selected = settings.envSrc == id
                            Surface(
                                modifier = Modifier
                                    .weight(1f)
                                    .clip(RoundedCornerShape(8.dp))
                                    .clickable {
                                        onWriteSetting(BikeSettings.KEY_ENV_SRC, id.toLong())
                                    },
                                color = if (selected) CyberCyan.copy(alpha = 0.2f) else Color(0xFF0F172A),
                                border = ButtonDefaults.outlinedButtonBorder.copy(
                                    brush = androidx.compose.ui.graphics.SolidColor(
                                        if (selected) CyberCyan else Color(0xFF1E293B)
                                    )
                                )
                            ) {
                                Box(
                                    modifier = Modifier.padding(vertical = 8.dp, horizontal = 4.dp),
                                    contentAlignment = Alignment.Center
                                ) {
                                    Text(
                                        text = label,
                                        color = if (selected) CyberCyan else Color.White,
                                        fontSize = 11.sp,
                                        fontWeight = FontWeight.Bold,
                                        maxLines = 1
                                    )
                                }
                            }
                        }
                    }
                }
            }

            // ── 3. ДЖЕРЕЛО ГАЗ / ГАЛЬМА (ЗНИЗУ) ──
            SettingsCard(title = "Джерело газ / гальма") {
                val sources = listOf(
                    Triple(0, "Display (CAN)", "Газ та гальмо підімкнено до екрана на кермі"),
                    Triple(1, "ADC at Lower", "Газ та гальмо підімкнено до нижнього контролера (CN4)"),
                    Triple(2, "Вимкнено / at VESC", "Тяга вимкнена або підімкнено напряму до VESC")
                )
                sources.forEach { (srcId, title, desc) ->
                    val isSelected = settings.thrSrc == srcId
                    Surface(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(8.dp))
                            .clickable {
                                onWriteSetting(BikeSettings.KEY_THR_SRC, srcId.toLong())
                            },
                        color = if (isSelected) CyberCyan.copy(alpha = 0.15f) else Color(0xFF0F172A),
                        border = ButtonDefaults.outlinedButtonBorder.copy(
                            brush = androidx.compose.ui.graphics.SolidColor(
                                if (isSelected) CyberCyan else Color(0xFF1E293B)
                            )
                        )
                    ) {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(10.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(10.dp)
                        ) {
                            RadioButton(
                                selected = isSelected,
                                onClick = { onWriteSetting(BikeSettings.KEY_THR_SRC, srcId.toLong()) },
                                colors = RadioButtonDefaults.colors(selectedColor = CyberCyan)
                            )
                            Column {
                                Text(text = title, color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                                Text(text = desc, color = Color(0xFF94A3B8), fontSize = 11.sp)
                            }
                        }
                    }
                }
            }

            // ── 4. КАЛІБРУВАННЯ АЦП НА НИЗУ (ЗНИЗУ) ──
            SettingsCard(title = "Калібрування АЦП (Lower ADC)") {
                // Inhibit / Calib toggle
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text("Режим калібрування", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                        Text("Блокує мотор і примушує MODE N", color = Color(0xFF94A3B8), fontSize = 11.sp)
                    }
                    Switch(
                        checked = settings.calibActive,
                        onCheckedChange = {
                            onWriteSetting(BikeSettings.KEY_CALIB_ACTIVE, if (it) 1L else 0L)
                        },
                        colors = SwitchDefaults.colors(checkedThumbColor = CyberYellow, checkedTrackColor = CyberYellow.copy(alpha = 0.3f))
                    )
                }

                Divider(color = Color(0xFF1E293B))

                // Live Raw Display
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(10.dp)
                ) {
                    Surface(
                        modifier = Modifier.weight(1f),
                        color = Color(0xFF0F172A),
                        shape = RoundedCornerShape(8.dp)
                    ) {
                        Column(modifier = Modifier.padding(8.dp)) {
                            Text("ГАЗ RAW", color = CyberCyan, fontSize = 11.sp, fontWeight = FontWeight.Bold)
                            Text("${telemetry.thrRaw}", color = Color.White, fontSize = 16.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
                            Text("${telemetry.thrPct}% (12b ADC)", color = Color(0xFF94A3B8), fontSize = 10.sp)
                        }
                    }
                    Surface(
                        modifier = Modifier.weight(1f),
                        color = Color(0xFF0F172A),
                        shape = RoundedCornerShape(8.dp)
                    ) {
                        Column(modifier = Modifier.padding(8.dp)) {
                            Text("ГАЛЬМО RAW", color = CyberOrange, fontSize = 11.sp, fontWeight = FontWeight.Bold)
                            Text("${telemetry.brkRaw}", color = Color.White, fontSize = 16.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
                            Text("${telemetry.brkPct}% (12b ADC)", color = Color(0xFF94A3B8), fontSize = 10.sp)
                        }
                    }
                }

                // Min / Max / DB Values
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text("Калібрувальні межі (Min / Max / Deadband):", color = Color(0xFF94A3B8), fontSize = 11.sp)
                    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        OutlinedTextField(
                            value = thrMinState,
                            onValueChange = { if (it.all { c -> c.isDigit() }) thrMinState = it },
                            label = { Text("Газ Min", fontSize = 10.sp) },
                            modifier = Modifier.weight(1f),
                            textStyle = LocalTextStyle.current.copy(fontSize = 12.sp, fontFamily = FontFamily.Monospace)
                        )
                        OutlinedTextField(
                            value = thrMaxState,
                            onValueChange = { if (it.all { c -> c.isDigit() }) thrMaxState = it },
                            label = { Text("Газ Max", fontSize = 10.sp) },
                            modifier = Modifier.weight(1f),
                            textStyle = LocalTextStyle.current.copy(fontSize = 12.sp, fontFamily = FontFamily.Monospace)
                        )
                        OutlinedTextField(
                            value = thrDbState,
                            onValueChange = { if (it.all { c -> c.isDigit() }) thrDbState = it },
                            label = { Text("Газ DB", fontSize = 10.sp) },
                            modifier = Modifier.weight(1f),
                            textStyle = LocalTextStyle.current.copy(fontSize = 12.sp, fontFamily = FontFamily.Monospace)
                        )
                    }

                    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        OutlinedTextField(
                            value = brkMinState,
                            onValueChange = { if (it.all { c -> c.isDigit() }) brkMinState = it },
                            label = { Text("Гальмо Min", fontSize = 10.sp) },
                            modifier = Modifier.weight(1f),
                            textStyle = LocalTextStyle.current.copy(fontSize = 12.sp, fontFamily = FontFamily.Monospace)
                        )
                        OutlinedTextField(
                            value = brkMaxState,
                            onValueChange = { if (it.all { c -> c.isDigit() }) brkMaxState = it },
                            label = { Text("Гальмо Max", fontSize = 10.sp) },
                            modifier = Modifier.weight(1f),
                            textStyle = LocalTextStyle.current.copy(fontSize = 12.sp, fontFamily = FontFamily.Monospace)
                        )
                        OutlinedTextField(
                            value = brkDbState,
                            onValueChange = { if (it.all { c -> c.isDigit() }) brkDbState = it },
                            label = { Text("Гальмо DB", fontSize = 10.sp) },
                            modifier = Modifier.weight(1f),
                            textStyle = LocalTextStyle.current.copy(fontSize = 12.sp, fontFamily = FontFamily.Monospace)
                        )
                    }

                    Button(
                        onClick = {
                            thrMinState.toLongOrNull()?.let { onWriteSetting(BikeSettings.KEY_LOWER_THR_MIN, it.coerceIn(0L, 4095L)) }
                            thrMaxState.toLongOrNull()?.let { onWriteSetting(BikeSettings.KEY_LOWER_THR_MAX, it.coerceIn(0L, 4095L)) }
                            thrDbState.toLongOrNull()?.let  { onWriteSetting(BikeSettings.KEY_LOWER_THR_DB,  it.coerceIn(0L, 1000L)) }
                            brkMinState.toLongOrNull()?.let { onWriteSetting(BikeSettings.KEY_LOWER_BRK_MIN, it.coerceIn(0L, 4095L)) }
                            brkMaxState.toLongOrNull()?.let { onWriteSetting(BikeSettings.KEY_LOWER_BRK_MAX, it.coerceIn(0L, 4095L)) }
                            brkDbState.toLongOrNull()?.let  { onWriteSetting(BikeSettings.KEY_LOWER_BRK_DB,  it.coerceIn(0L, 1000L)) }
                            onWriteSetting(BikeSettings.KEY_LOWER_CALIB_SAVE, 1L)
                        },
                        modifier = Modifier.fillMaxWidth(),
                        colors = ButtonDefaults.buttonColors(containerColor = CyberCyan.copy(alpha = 0.2f)),
                        shape = RoundedCornerShape(8.dp)
                    ) {
                        Icon(Icons.Default.Save, contentDescription = null, tint = CyberCyan, modifier = Modifier.size(16.dp))
                        Spacer(modifier = Modifier.width(6.dp))
                        Text("Зберегти калібрування в NVS", color = CyberCyan, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                    }
                }
            }

            // ── 5. РОЗРОБНИЦЬКЕ МЕНЮ (DEV MENU) ──
            SettingsCard(title = "Dev Menu (Розширені)") {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clickable { devMenuExpanded = !devMenuExpanded },
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text(
                        text = if (devMenuExpanded) "Приховати параметри dev menu" else "Показати параметри dev menu",
                        color = CyberCyan,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.Bold
                    )
                    Icon(
                        imageVector = if (devMenuExpanded) Icons.Default.ExpandLess else Icons.Default.ExpandMore,
                        contentDescription = null,
                        tint = CyberCyan
                    )
                }

                AnimatedVisibility(visible = devMenuExpanded) {
                    Column(verticalArrangement = Arrangement.spacedBy(10.dp), modifier = Modifier.padding(top = 8.dp)) {
                        // Авто-перехід на Lower ADC при таймауті CAN
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text("Авто-перехід на Lower ADC", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                                Text("Автоматично перемикає джерело газу на АЦП низу при зникненні CAN від дисплея (>500мс)", color = Color(0xFF94A3B8), fontSize = 11.sp)
                            }
                            Switch(
                                checked = settings.autoThrFallback,
                                onCheckedChange = {
                                    onWriteSetting(BikeSettings.KEY_AUTO_THR_FALLBACK, if (it) 1L else 0L)
                                },
                                colors = SwitchDefaults.colors(checkedThumbColor = CyberCyan)
                            )
                        }

                        Divider(color = Color(0xFF1E293B))

                        // Джерело швидкості
                        Text("Джерело спідометра:", color = Color.White, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                        Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            listOf(1 to "VESC", 2 to "Датчик", 3 to "Гібрид").forEach { (id, label) ->
                                val sel = settings.speedSrc == id
                                Button(
                                    onClick = { onWriteSetting(BikeSettings.KEY_SPEED_SRC, id.toLong()) },
                                    colors = ButtonDefaults.buttonColors(
                                        containerColor = if (sel) CyberCyan.copy(alpha = 0.25f) else Color(0xFF0F172A)
                                    ),
                                    modifier = Modifier.weight(1f),
                                    shape = RoundedCornerShape(6.dp),
                                    contentPadding = PaddingValues(vertical = 4.dp)
                                ) {
                                    Text(label, fontSize = 11.sp, color = if (sel) CyberCyan else Color.White)
                                }
                            }
                        }

                        Divider(color = Color(0xFF1E293B))

                        // PAS Magnets
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Text("Магнітів на диску PAS: ${settings.pasMagnets}", color = Color.White, fontSize = 12.sp)
                            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                                Button(
                                    onClick = {
                                        if (settings.pasMagnets > 4) onWriteSetting(BikeSettings.KEY_PAS_PULSES_PER_REV, (settings.pasMagnets - 1).toLong())
                                    },
                                    contentPadding = PaddingValues(horizontal = 10.dp, vertical = 2.dp)
                                ) { Text("-") }
                                Button(
                                    onClick = {
                                        if (settings.pasMagnets < 36) onWriteSetting(BikeSettings.KEY_PAS_PULSES_PER_REV, (settings.pasMagnets + 1).toLong())
                                    },
                                    contentPadding = PaddingValues(horizontal = 10.dp, vertical = 2.dp)
                                ) { Text("+") }
                            }
                        }

                        Divider(color = Color(0xFF1E293B))

                        // Режим заднього ходу (MODE R)
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text("Задній хід (MODE R)", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                                Text("Дозволяє вмикати реверс при повній зупинці (<= 0.8 км/год)", color = Color(0xFF94A3B8), fontSize = 11.sp)
                            }
                            Switch(
                                checked = settings.reverseEnabled,
                                onCheckedChange = {
                                    onWriteSetting(BikeSettings.KEY_REVERSE_EN, if (it) 1L else 0L)
                                },
                                colors = SwitchDefaults.colors(checkedThumbColor = CyberOrange, checkedTrackColor = CyberOrange.copy(alpha = 0.3f))
                            )
                        }

                        Divider(color = Color(0xFF1E293B))

                        // Домашній Wi-Fi STA (Dev-дебаг / OTA / TCP :23) — джерело істини = telemetry.wifiStaOn
                        val staActive = telemetry.wifiStaOn
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text("Домашній Wi-Fi (STA / Dev)", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                                Text(
                                    text = when {
                                        staActive && telemetry.wifiStaIpOk -> "IP: ${telemetry.wifiStaIp} (HTTP /ota, /api/gps, TCP :23)"
                                        staActive -> "Підключення до домашнього роутера..."
                                        else -> "Dev-дебаг та OTA (під час руху — на свій страх і ризик)"
                                    },
                                    color = if (staActive && telemetry.wifiStaIpOk) Color.White else Color(0xFF94A3B8),
                                    fontSize = 11.sp
                                )
                            }
                            Switch(
                                checked = staActive,
                                onCheckedChange = {
                                    onWriteSetting(BikeSettings.KEY_WIFI_STA, if (it) 1L else 0L)
                                },
                                colors = SwitchDefaults.colors(checkedThumbColor = Color.White)
                            )
                        }

                        // Keep STA after reboot
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text("Зберігати Wi-Fi STA після ребуту", color = Color.White, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                                Text("Автоматично підіймати STA при ввімкненні велосипеда", color = Color(0xFF94A3B8), fontSize = 11.sp)
                            }
                            Switch(
                                checked = settings.wifiStaKeep,
                                onCheckedChange = {
                                    onWriteSetting(BikeSettings.KEY_WIFI_STA_KEEP, if (it) 1L else 0L)
                                },
                                colors = SwitchDefaults.colors(checkedThumbColor = CyberCyan)
                            )
                        }

                        Divider(color = Color(0xFF1E293B))

                        // Синхронізація RTC з телефона + статус датчика Холла (BT_BTN)
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text("Годинник велосипеда (RTC)", color = Color.White, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                                val rtcStr = if (telemetry.rtcValid) {
                                    "${telemetry.rtcDateFormatted} %02d:%02d:%02d".format(telemetry.clockHour, telemetry.clockMin, telemetry.clockSec)
                                } else "Нема даних RTC"
                                Text(rtcStr, color = Color(0xFF94A3B8), fontSize = 11.sp, fontFamily = FontFamily.Monospace)
                            }
                            Button(
                                onClick = onSyncRtc,
                                colors = ButtonDefaults.buttonColors(containerColor = CyberCyan.copy(alpha = 0.25f)),
                                shape = RoundedCornerShape(6.dp),
                                contentPadding = PaddingValues(horizontal = 10.dp, vertical = 4.dp)
                            ) {
                                Text("Синхр. RTC", color = CyberCyan, fontSize = 11.sp, fontWeight = FontWeight.Bold)
                            }
                        }

                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Text("Датчик Холла / кнопка BT (GPIO2):", color = Color(0xFF94A3B8), fontSize = 11.sp)
                            Text(
                                text = if (telemetry.btBtnPressed) "НАТИСНУТО (0)" else "ОЧІКУВАННЯ (1)",
                                color = if (telemetry.btBtnPressed) CyberGreen else Color(0xFF64748B),
                                fontSize = 11.sp,
                                fontWeight = FontWeight.Bold,
                                fontFamily = FontFamily.Monospace
                            )
                        }
                    }
                }
            }

            // ── 6. КЕРУВАННЯ ЖИВЛЕННЯМ (POWER OFF) ──
            SettingsCard(title = "Керування живленням") {
                Text(
                    text = "Завершення поїздки та знеструмлення системи (скидає MOSFET Q2 / IGN_EN_LWR):",
                    color = Color(0xFF94A3B8),
                    fontSize = 11.sp
                )
                Button(
                    onClick = { showPowerOffDialog = true },
                    modifier = Modifier.fillMaxWidth(),
                    colors = ButtonDefaults.buttonColors(containerColor = CyberRed.copy(alpha = 0.25f)),
                    shape = RoundedCornerShape(8.dp)
                ) {
                    Icon(Icons.Default.PowerSettingsNew, contentDescription = null, tint = CyberRed, modifier = Modifier.size(18.dp))
                    Spacer(modifier = Modifier.width(8.dp))
                    Text("ВИМКНУТИ ВЕЛОСИПЕД (POWER OFF)", color = CyberRed, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                }
            }

            // Версія застосунку
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 8.dp),
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                Text(
                    text = "ebiketerm Companion v${BuildConfig.VERSION_NAME}",
                    color = Color(0xFF64748B),
                    fontSize = 11.sp,
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold
                )
                Text(
                    text = "Build: ${BuildConfig.EBT_BUILD_TAG} (code ${BuildConfig.EBT_BUILD_NUM})",
                    color = Color(0xFF475569),
                    fontSize = 10.sp,
                    fontFamily = FontFamily.Monospace
                )
            }

            Spacer(modifier = Modifier.height(16.dp))
        }

        // Warning Dialog: BLE Turn Off
        if (showBleWarningDialog) {
            AlertDialog(
                onDismissRequest = { showBleWarningDialog = false },
                title = {
                    Text(
                        text = "БУДЕ ВТРАЧЕНО ЗВ'ЯЗОК, ЗНАЄШ ЩО РОБИШ?",
                        color = CyberOrange,
                        fontWeight = FontWeight.Bold,
                        fontSize = 15.sp
                    )
                },
                text = {
                    Text(
                        text = "Ви дійсно хочете вимкнути Bluetooth на нижній платі?\n\nЗв'язок із цим Android-застосунком буде негайно розірвано. Повторно увімкнути можна буде лише з екрана Display або затиснувши кнопку на платі на 3 секунди.",
                        color = Color.White,
                        fontSize = 13.sp
                    )
                },
                confirmButton = {
                    Button(
                        onClick = {
                            showBleWarningDialog = false
                            onWriteSetting(BikeSettings.KEY_LOWER_BT, 0L)
                        },
                        colors = ButtonDefaults.buttonColors(containerColor = CyberRed)
                    ) {
                        Text("Так, вимкнути BLE")
                    }
                },
                dismissButton = {
                    OutlinedButton(onClick = { showBleWarningDialog = false }) {
                        Text("Скасувати", color = Color.White)
                    }
                },
                containerColor = Color(0xFF0F172A)
            )
        }

        // Confirmation Dialog: Power Off
        if (showPowerOffDialog) {
            AlertDialog(
                onDismissRequest = { showPowerOffDialog = false },
                title = {
                    Text(
                        text = "Вимкнення велосипеда",
                        color = CyberRed,
                        fontWeight = FontWeight.Bold,
                        fontSize = 16.sp
                    )
                },
                text = {
                    Text(
                        text = "Зберегти статистику поїздки в NVS та знеструмити нижню плату і VESC?\n\nВелосипед повністю вимкнеться.",
                        color = Color.White,
                        fontSize = 13.sp
                    )
                },
                confirmButton = {
                    Button(
                        onClick = {
                            showPowerOffDialog = false
                            onPowerOff()
                        },
                        colors = ButtonDefaults.buttonColors(containerColor = CyberRed)
                    ) {
                        Text("Вимкнути")
                    }
                },
                dismissButton = {
                    OutlinedButton(onClick = { showPowerOffDialog = false }) {
                        Text("Скасувати", color = Color.White)
                    }
                },
                containerColor = Color(0xFF0F172A)
            )
        }
    }
}

@Composable
private fun SettingsCard(
    title: String,
    content: @Composable ColumnScope.() -> Unit
) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = Color(0xFF070C16)),
        shape = RoundedCornerShape(12.dp),
        border = ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(Color(0xFF1E293B)))
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            Text(
                text = title.uppercase(),
                color = CyberCyan,
                fontSize = 12.sp,
                fontWeight = FontWeight.Bold,
                fontFamily = FontFamily.Monospace
            )
            content()
        }
    }
}
