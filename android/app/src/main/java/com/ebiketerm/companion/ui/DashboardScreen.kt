package com.ebiketerm.companion.ui

import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.ebiketerm.companion.model.VehicleTelemetry
import com.ebiketerm.companion.ui.theme.*
import kotlin.math.roundToInt

@Composable
fun DashboardScreen(
    telemetry: VehicleTelemetry,
    onModeSelect: (Int) -> Unit,
    onToggleLight: () -> Unit,
    onToggleHazard: () -> Unit,
    onHornChange: (Boolean) -> Unit = {},
    onPowerOff: () -> Unit = {},
    onToggleLiveMock: (() -> Unit)? = null,
    onToggleTurnLeft: () -> Unit = {},
    onToggleTurnRight: () -> Unit = {},
    onToggleFieldWeakening: () -> Unit = {},
    modifier: Modifier = Modifier
) {
    var activeSubScreen by remember { mutableStateOf(0) } // 0 = Dashboard, 1 = Stats (display mirror)
    var showPowerOffDialog by remember { mutableStateOf(false) }

    Box(
        modifier = modifier
            .fillMaxSize()
            .background(DarkBackground)
            .padding(horizontal = 14.dp, vertical = 10.dp)
    ) {
        Column(
            modifier = Modifier.fillMaxSize(),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.SpaceBetween
        ) {
            // ── Top Header: Clock, Links, Battery & Fault ──
            TopIndicatorsBar(
                t = telemetry,
                activeSubScreen = activeSubScreen,
                onToggleLiveMock = onToggleLiveMock,
                onPowerOffClick = { showPowerOffDialog = true },
                onScreenToggle = { activeSubScreen = it }
            )

            if (activeSubScreen == 0) {
                // ── Indicator Badges Row (Headlight, Brake, Horn, PAS, FW, Turn L/R) ──
                IndicatorsBadgesRow(
                    t = telemetry,
                    onToggleTurnLeft = onToggleTurnLeft,
                    onToggleTurnRight = onToggleTurnRight,
                    onToggleLight = onToggleLight,
                    onToggleFieldWeakening = onToggleFieldWeakening
                )

                // ── Center: Circular Speedometer & Power Arc ──
                CenterGaugeSection(telemetry)

                // ── Drive Mode Selector & Dynamic Output ──
                DriveModeSection(telemetry, onModeSelect)

                // ── Bottom Grid: Exact replica of display (TRIP, V, ODO, RPM) + Quick controls ──
                BottomDisplayGrid(
                    t = telemetry,
                    onToggleLight = onToggleLight,
                    onToggleHazard = onToggleHazard,
                    onHornChange = onHornChange,
                    onToggleTurnLeft = onToggleTurnLeft,
                    onToggleTurnRight = onToggleTurnRight,
                    onToggleFieldWeakening = onToggleFieldWeakening
                )
            } else {
                // ── Exact replica of display scr_stats (Статистика) ──
                StatsScreenDisplayMirror(telemetry)
            }
        }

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
                        text = "Зберегти статистику поїздки та вимкнути живлення велосипеда (скидання MOSFET Q2)?",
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
private fun TopIndicatorsBar(
    t: VehicleTelemetry,
    activeSubScreen: Int,
    onToggleLiveMock: (() -> Unit)?,
    onPowerOffClick: () -> Unit = {},
    onScreenToggle: (Int) -> Unit
) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(12.dp))
            .background(DarkSurface)
            .padding(horizontal = 10.dp, vertical = 7.dp),
        verticalArrangement = Arrangement.spacedBy(5.dp)
    ) {
        // ── Рядок 1: Годинник, перемикач екранів та батарея/замок ──
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            // Годинник (реальний RTC або --:--) + вкладки
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(
                    text = if (t.rtcValid) "%02d:%02d".format(t.clockHour, t.clockMin) else "--:--",
                    color = Color.White,
                    fontSize = 15.sp,
                    fontWeight = FontWeight.Bold,
                    fontFamily = FontFamily.Monospace
                )

                Surface(
                    color = if (activeSubScreen == 0) CyberCyan.copy(alpha = 0.2f) else Color.Transparent,
                    shape = RoundedCornerShape(4.dp),
                    modifier = Modifier.clickable { onScreenToggle(0) }
                ) {
                    Text(
                        text = "ГОЛОВНА",
                        color = if (activeSubScreen == 0) CyberCyan else Color(0xFF718096),
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Bold,
                        modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
                    )
                }

                Surface(
                    color = if (activeSubScreen == 1) CyberCyan.copy(alpha = 0.2f) else Color.Transparent,
                    shape = RoundedCornerShape(4.dp),
                    modifier = Modifier.clickable { onScreenToggle(1) }
                ) {
                    Text(
                        text = "СТАТИСТИКА",
                        color = if (activeSubScreen == 1) CyberCyan else Color(0xFF718096),
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Bold,
                        modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
                    )
                }
            }

            // Замок безпеки + Батарея (графічна, як на display) + PowerOff
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                Surface(
                    color = if (t.isBonded) CyberGreen.copy(alpha = 0.15f) else Color(0xFF64748B).copy(alpha = 0.15f),
                    shape = RoundedCornerShape(4.dp)
                ) {
                    Text(
                        text = if (t.isBonded) "🔒" else "🔓",
                        fontSize = 10.sp,
                        textAlign = TextAlign.Center,
                        modifier = Modifier.padding(horizontal = 4.dp, vertical = 2.dp)
                    )
                }

                DisplayBatteryWidget(socPercent = t.socPercent)

                Surface(
                    color = CyberRed.copy(alpha = 0.15f),
                    shape = RoundedCornerShape(4.dp),
                    modifier = Modifier.clickable { onPowerOffClick() }
                ) {
                    Icon(
                        imageVector = Icons.Default.PowerSettingsNew,
                        contentDescription = "Power Off",
                        tint = CyberRed,
                        modifier = Modifier
                            .size(18.dp)
                            .padding(2.dp)
                    )
                }
            }
        }

        // ── Рядок 2: Статус-бейджі підключення (LIVE / LINK OK / VESC / VESC BT / PORTAL) ──
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            // Live / Mock toggle chip
            val chipColor = when {
                t.isLiveMode && t.isConnected -> CyberGreen
                !t.isConnected -> Color(0xFF94A3B8)
                else -> CyberYellow
            }
            val chipText = when {
                t.isLiveMode && t.isConnected -> "LIVE %dms".format(t.latencyMs)
                !t.isConnected -> "OFFLINE"
                else -> "MOCK"
            }
            Surface(
                color = chipColor.copy(alpha = 0.2f),
                shape = RoundedCornerShape(4.dp),
                modifier = Modifier
                    .clickable { onToggleLiveMock?.invoke() }
            ) {
                Text(
                    text = chipText,
                    color = chipColor,
                    fontSize = 10.sp,
                    fontWeight = FontWeight.Bold,
                    maxLines = 1,
                    softWrap = false,
                    textAlign = TextAlign.Center,
                    modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
                )
            }

            // Link Lower
            Surface(
                color = if (t.lowerOnline) CyberGreen.copy(alpha = 0.15f) else CyberRed.copy(alpha = 0.15f),
                shape = RoundedCornerShape(4.dp)
            ) {
                Text(
                    text = if (t.lowerOnline) "LINK OK" else "LINK OFF",
                    color = if (t.lowerOnline) CyberGreen else CyberRed,
                    fontSize = 10.sp,
                    fontWeight = FontWeight.Bold,
                    maxLines = 1,
                    softWrap = false,
                    textAlign = TextAlign.Center,
                    modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
                )
            }

            // VESC
            Surface(
                color = if (t.vescOnline) CyberCyan.copy(alpha = 0.15f) else CyberRed.copy(alpha = 0.15f),
                shape = RoundedCornerShape(4.dp)
            ) {
                Text(
                    text = if (t.vescOnline) "VESC" else "NO VESC",
                    color = if (t.vescOnline) CyberCyan else CyberRed,
                    fontSize = 10.sp,
                    fontWeight = FontWeight.Bold,
                    maxLines = 1,
                    softWrap = false,
                    textAlign = TextAlign.Center,
                    modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
                )
            }

            // VESC BT Module (Active when powered on via PIN_BT_EN)
            if (t.vescBtActive) {
                Surface(
                    color = Color(0xFFA855F7).copy(alpha = 0.2f),
                    shape = RoundedCornerShape(4.dp)
                ) {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(3.dp),
                        modifier = Modifier.padding(horizontal = 5.dp, vertical = 2.dp)
                    ) {
                        Icon(
                            Icons.Default.Bluetooth,
                            contentDescription = "VESC BT",
                            tint = Color(0xFFA855F7),
                            modifier = Modifier.size(11.dp)
                        )
                        Text(
                            text = "VESC BT",
                            color = Color(0xFFA855F7),
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold,
                            maxLines = 1,
                            softWrap = false
                        )
                    }
                }
            }

            // Wi-Fi AP Portal (Active when web portal is running)
            if (t.portalActive) {
                Surface(
                    color = CyberCyan.copy(alpha = 0.2f),
                    shape = RoundedCornerShape(4.dp)
                ) {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(3.dp),
                        modifier = Modifier.padding(horizontal = 5.dp, vertical = 2.dp)
                    ) {
                        Icon(
                            Icons.Default.Wifi,
                            contentDescription = "Portal",
                            tint = CyberCyan,
                            modifier = Modifier.size(11.dp)
                        )
                        Text(
                            text = "PORTAL",
                            color = CyberCyan,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold,
                            maxLines = 1,
                            softWrap = false
                        )
                    }
                }
            } else if (t.wifiStaOn) {
                val staCol = if (t.wifiStaIpOk) Color.White else CyberYellow
                Surface(
                    color = staCol.copy(alpha = 0.18f),
                    shape = RoundedCornerShape(4.dp)
                ) {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(3.dp),
                        modifier = Modifier.padding(horizontal = 5.dp, vertical = 2.dp)
                    ) {
                        Icon(
                            Icons.Default.Wifi,
                            contentDescription = "Wi-Fi STA",
                            tint = staCol,
                            modifier = Modifier.size(11.dp)
                        )
                        val shortIp = if (t.wifiStaIpOk && t.wifiStaIp.isNotEmpty()) {
                            "." + t.wifiStaIp.substringAfterLast(".")
                        } else "STA"
                        Text(
                            text = shortIp,
                            color = staCol,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold,
                            maxLines = 1,
                            softWrap = false
                        )
                    }
                }
            }
        }

        // ── Рядок 3: Діагностична смужка навантаження системи ──
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(6.dp))
                .background(Color(0xFF070B14))
                .padding(horizontal = 8.dp, vertical = 3.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(
                text = "⚡ APP: ${"%.0f".format(t.appFps)} FPS · RAM: ${"%.0f".format(t.appFreeMemMb)}MB",
                color = Color(0xFF64748B),
                fontSize = 10.sp,
                fontFamily = FontFamily.Monospace,
                maxLines = 1,
                softWrap = false
            )
            val heapMb = t.lowerHeapFreeKb / 1024f
            Text(
                text = "LOW: CPU ${"%.0f".format(t.lowerCpuPct)}% · Heap: ${"%.1f".format(heapMb)}M",
                color = if (t.lowerCpuPct > 75f) CyberRed else CyberCyan,
                fontSize = 10.sp,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.Medium,
                maxLines = 1,
                softWrap = false
            )
        }

        // Fault Banner (if fault code != 0)
        if (t.faultCode != 0) {
            Surface(
                color = CyberRed.copy(alpha = 0.25f),
                border = ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(CyberRed)),
                shape = RoundedCornerShape(6.dp),
                modifier = Modifier.fillMaxWidth()
            ) {
                Row(
                    modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Icon(Icons.Default.Warning, contentDescription = null, tint = CyberRed, modifier = Modifier.size(16.dp))
                    Spacer(modifier = Modifier.width(6.dp))
                    Text(
                        text = "FAULT: ${t.faultString}",
                        color = CyberRed,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.Bold
                    )
                }
            }
        }
    }
}

@Composable
fun DisplayBatteryWidget(socPercent: Int) {
    val barColor = when {
        socPercent > 50 -> CyberGreen
        socPercent > 20 -> CyberYellow
        else -> CyberRed
    }
    Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(5.dp)
    ) {
        // Battery Body + Terminal Nub (exact replica of display ST7789 bar_bat + bat_nub)
        Row(verticalAlignment = Alignment.CenterVertically) {
            Box(
                modifier = Modifier
                    .width(42.dp)
                    .height(13.dp)
                    .clip(RoundedCornerShape(2.dp))
                    .background(Color(0xFF202020))
                    .border(1.dp, Color.White, RoundedCornerShape(2.dp))
                    .padding(1.dp)
            ) {
                Box(
                    modifier = Modifier
                        .fillMaxHeight()
                        .fillMaxWidth((socPercent / 100f).coerceIn(0f, 1f))
                        .clip(RoundedCornerShape(1.dp))
                        .background(barColor)
                )
            }
            Box(
                modifier = Modifier
                    .width(2.5.dp)
                    .height(6.dp)
                    .clip(RoundedCornerShape(topEnd = 1.dp, bottomEnd = 1.dp))
                    .background(Color.White)
            )
        }

        Text(
            text = "$socPercent%",
            color = Color.White,
            fontSize = 13.sp,
            fontWeight = FontWeight.Bold,
            fontFamily = FontFamily.Monospace
        )
    }
}

@Composable
private fun IndicatorsBadgesRow(
    t: VehicleTelemetry,
    onToggleTurnLeft: () -> Unit = {},
    onToggleTurnRight: () -> Unit = {},
    onToggleLight: () -> Unit = {},
    onToggleFieldWeakening: () -> Unit = {}
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 4.dp, vertical = 2.dp),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically
    ) {
        // Turn Left (Clickable)
        Box(modifier = Modifier.clickable { onToggleTurnLeft() }) {
            IndicatorIcon(Icons.Default.ArrowBack, t.turnLeftOn, CyberOrange)
        }

        // Headlight (Low/High - Clickable)
        Box(modifier = Modifier.clickable { onToggleLight() }) {
            IndicatorIcon(
                if (t.highBeamOn) Icons.Default.BrightnessHigh else Icons.Default.Lightbulb,
                t.headlightOn || t.highBeamOn,
                if (t.highBeamOn) CyberBlue else CyberYellow
            )
        }

        // Brake Active
        BadgeText("BRAKE", t.brakeActive, CyberRed)

        // PAS Active
        BadgeText("PAS", t.pasActive, CyberGreen)

        // Field Weakening (Clickable)
        Box(modifier = Modifier.clickable { onToggleFieldWeakening() }) {
            BadgeText("FW", t.fieldWeakeningActive, CyberBlue)
        }

        // Horn
        IndicatorIcon(Icons.Default.VolumeUp, t.hornActive, CyberOrange)

        // Turn Right (Clickable)
        Box(modifier = Modifier.clickable { onToggleTurnRight() }) {
            IndicatorIcon(Icons.Default.ArrowForward, t.turnRightOn, CyberOrange)
        }
    }
}

@Composable
private fun IndicatorIcon(icon: androidx.compose.ui.graphics.vector.ImageVector, active: Boolean, activeColor: Color) {
    Icon(
        imageVector = icon,
        contentDescription = null,
        tint = if (active) activeColor else Color(0xFF263238),
        modifier = Modifier.size(20.dp)
    )
}

@Composable
private fun BadgeText(text: String, active: Boolean, activeColor: Color) {
    Surface(
        color = if (active) activeColor.copy(alpha = 0.25f) else Color(0xFF111827),
        border = if (active) ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(activeColor)) else null,
        shape = RoundedCornerShape(4.dp)
    ) {
        Text(
            text = text,
            color = if (active) activeColor else Color(0xFF4B5563),
            fontSize = 10.sp,
            fontWeight = FontWeight.Bold,
            modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp)
        )
    }
}

@Composable
private fun CenterGaugeSection(t: VehicleTelemetry) {
    // Silky smooth 60 FPS physical gauge inertia across 20 Hz telemetry frames
    val animatedSpeed by animateFloatAsState(
        targetValue = t.speedKmh,
        animationSpec = spring(
            dampingRatio = Spring.DampingRatioNoBouncy,
            stiffness = 180f
        ),
        label = "speed"
    )

    val speedBrush = remember {
        Brush.sweepGradient(
            listOf(CyberCyan, CyberOrange, CyberRed)
        )
    }

    Box(
        contentAlignment = Alignment.Center,
        modifier = Modifier
            .size(220.dp)
            .padding(2.dp)
    ) {
        Canvas(modifier = Modifier.fillMaxSize()) {
            val strokeW = 14.dp.toPx()
            val diameter = size.minDimension - strokeW
            val arcSize = Size(diameter, diameter)
            val topLeft = Offset(strokeW / 2, strokeW / 2)

            // Background Arc (240 deg sweep)
            drawArc(
                color = Color(0xFF1E293B),
                startAngle = 150f,
                sweepAngle = 240f,
                useCenter = false,
                topLeft = topLeft,
                size = arcSize,
                style = Stroke(width = strokeW, cap = StrokeCap.Round)
            )

            // Active Speed Arc (0..80 km/h scale)
            val speedSweep = (animatedSpeed / 80f * 240f).coerceIn(0f, 240f)
            drawArc(
                brush = speedBrush,
                startAngle = 150f,
                sweepAngle = speedSweep,
                useCenter = false,
                topLeft = topLeft,
                size = arcSize,
                style = Stroke(width = strokeW, cap = StrokeCap.Round)
            )
        }

        // Speed, Unit and Power text in center
        Column(
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.Center
        ) {
            Text(
                text = "${animatedSpeed.roundToInt()}",
                color = Color.White,
                fontSize = 58.sp,
                fontWeight = FontWeight.Black,
                fontFamily = FontFamily.SansSerif
            )
            Text(
                text = "KM/H",
                color = CyberCyan,
                fontSize = 13.sp,
                fontWeight = FontWeight.Bold,
                letterSpacing = 2.sp
            )
            Spacer(modifier = Modifier.height(2.dp))
            Text(
                text = "%d W   %.1f A".format(t.powerW, t.motorCurrentA),
                color = if (t.powerW < 0) CyberGreen else CyberCyan,
                fontSize = 13.sp,
                fontWeight = FontWeight.Bold,
                fontFamily = FontFamily.Monospace
            )
        }
    }
}

@Composable
private fun DriveModeSection(t: VehicleTelemetry, onModeSelect: (Int) -> Unit) {
    val modes = listOf(
        0 to "N",
        1 to "1",
        2 to "2",
        3 to "3",
        4 to "4",
        5 to "5",
        6 to "R"
    )

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(10.dp))
            .background(DarkSurface)
            .padding(8.dp),
        horizontalAlignment = Alignment.CenterHorizontally
    ) {
        // Mode pills
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            modes.forEach { (modeIdx, label) ->
                val isSelected = t.rideMode == modeIdx
                val isRev = modeIdx == 6

                Surface(
                    color = when {
                        isSelected && isRev -> CyberOrange
                        isSelected -> CyberCyan
                        else -> Color(0xFF172033)
                    },
                    shape = RoundedCornerShape(6.dp),
                    modifier = Modifier
                        .weight(1f)
                        .padding(horizontal = 2.dp)
                        .clickable { onModeSelect(modeIdx) }
                ) {
                    Text(
                        text = label,
                        color = if (isSelected) Color(0xFF03070D) else Color(0xFFAAAAAA),
                        fontSize = 12.sp,
                        fontWeight = FontWeight.Bold,
                        textAlign = TextAlign.Center,
                        modifier = Modifier.padding(vertical = 6.dp)
                    )
                }
            }
        }
    }
}

@Composable
private fun BottomDisplayGrid(
    t: VehicleTelemetry,
    onToggleLight: () -> Unit,
    onToggleHazard: () -> Unit,
    onHornChange: (Boolean) -> Unit,
    onToggleTurnLeft: () -> Unit,
    onToggleTurnRight: () -> Unit,
    onToggleFieldWeakening: () -> Unit
) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = Color(0xFF070C16)),
        shape = RoundedCornerShape(10.dp),
        border = ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(Color(0xFF1E293B)))
    ) {
        Column(modifier = Modifier.padding(8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            // Row 1: TRIP and VOLT (exact replica of display ui.cpp)
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = "TRIP %.1f km".format(t.tripDistanceKm),
                    color = Color.White,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Bold,
                    fontFamily = FontFamily.Monospace
                )
                Text(
                    text = "%.1f V".format(t.voltageV),
                    color = CyberCyan,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Bold,
                    fontFamily = FontFamily.Monospace
                )
            }

            // Row 2: ODO and RPM (exact replica of display ui.cpp)
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = "ODO %.0f km".format(t.totalOdoKm),
                    color = Color(0xFFAAAAAA),
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Bold,
                    fontFamily = FontFamily.Monospace
                )
                Text(
                    text = "%d rpm".format(t.erpm),
                    color = Color(0xFFAAAAAA),
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Bold,
                    fontFamily = FontFamily.Monospace
                )
            }

            // Row 3: Поворотники та Аварійка (Turn Left / Hazard / Turn Right)
            val leftOnly = t.turnLeftOn && !t.turnRightOn
            val rightOnly = t.turnRightOn && !t.turnLeftOn
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                Button(
                    onClick = onToggleTurnLeft,
                    colors = ButtonDefaults.buttonColors(
                        containerColor = if (leftOnly) CyberOrange.copy(alpha = 0.35f) else Color(0xFF111827)
                    ),
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(6.dp),
                    contentPadding = PaddingValues(vertical = 4.dp, horizontal = 2.dp)
                ) {
                    Icon(
                        Icons.Default.ArrowBack,
                        contentDescription = null,
                        tint = if (leftOnly) CyberOrange else Color(0xFF718096),
                        modifier = Modifier.size(13.dp)
                    )
                    Spacer(modifier = Modifier.width(3.dp))
                    Text(
                        text = "ЛІВИЙ",
                        fontSize = 10.sp,
                        color = if (leftOnly) CyberOrange else Color.White,
                        fontWeight = FontWeight.Bold
                    )
                }

                Button(
                    onClick = onToggleHazard,
                    colors = ButtonDefaults.buttonColors(
                        containerColor = if (t.isHazardOn) CyberOrange.copy(alpha = 0.35f) else Color(0xFF111827)
                    ),
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(6.dp),
                    contentPadding = PaddingValues(vertical = 4.dp, horizontal = 2.dp)
                ) {
                    Icon(
                        Icons.Default.Warning,
                        contentDescription = null,
                        tint = if (t.isHazardOn) CyberOrange else Color(0xFF718096),
                        modifier = Modifier.size(13.dp)
                    )
                    Spacer(modifier = Modifier.width(3.dp))
                    Text(
                        text = "АВАРІЙКА",
                        fontSize = 10.sp,
                        color = if (t.isHazardOn) CyberOrange else Color.White,
                        fontWeight = FontWeight.Bold
                    )
                }

                Button(
                    onClick = onToggleTurnRight,
                    colors = ButtonDefaults.buttonColors(
                        containerColor = if (rightOnly) CyberOrange.copy(alpha = 0.35f) else Color(0xFF111827)
                    ),
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(6.dp),
                    contentPadding = PaddingValues(vertical = 4.dp, horizontal = 2.dp)
                ) {
                    Text(
                        text = "ПРАВИЙ",
                        fontSize = 10.sp,
                        color = if (rightOnly) CyberOrange else Color.White,
                        fontWeight = FontWeight.Bold
                    )
                    Spacer(modifier = Modifier.width(3.dp))
                    Icon(
                        Icons.Default.ArrowForward,
                        contentDescription = null,
                        tint = if (rightOnly) CyberOrange else Color(0xFF718096),
                        modifier = Modifier.size(13.dp)
                    )
                }
            }

            // Row 4: Фара / FW (Field Weakening) / Гудок
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                Button(
                    onClick = onToggleLight,
                    colors = ButtonDefaults.buttonColors(
                        containerColor = if (t.headlightOn) CyberYellow.copy(alpha = 0.25f) else Color(0xFF111827)
                    ),
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(6.dp),
                    contentPadding = PaddingValues(vertical = 4.dp, horizontal = 2.dp)
                ) {
                    Icon(
                        Icons.Default.Lightbulb,
                        contentDescription = null,
                        tint = if (t.headlightOn) CyberYellow else Color(0xFF718096),
                        modifier = Modifier.size(13.dp)
                    )
                    Spacer(modifier = Modifier.width(3.dp))
                    Text(
                        text = if (t.headlightOn) "ФАРА: ON" else "ФАРА: OFF",
                        fontSize = 10.sp,
                        color = Color.White
                    )
                }

                Button(
                    onClick = onToggleFieldWeakening,
                    colors = ButtonDefaults.buttonColors(
                        containerColor = if (t.fieldWeakeningActive) CyberBlue.copy(alpha = 0.35f) else Color(0xFF111827)
                    ),
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(6.dp),
                    contentPadding = PaddingValues(vertical = 4.dp, horizontal = 2.dp)
                ) {
                    Text(
                        text = "⚡ FW",
                        fontSize = 10.sp,
                        color = if (t.fieldWeakeningActive) CyberBlue else Color.White,
                        fontWeight = FontWeight.Bold
                    )
                }

                Surface(
                    modifier = Modifier
                        .weight(1f)
                        .height(36.dp)
                        .clip(RoundedCornerShape(6.dp))
                        .pointerInput(Unit) {
                            detectTapGestures(
                                onPress = {
                                    onHornChange(true)
                                    try {
                                        tryAwaitRelease()
                                    } finally {
                                        onHornChange(false)
                                    }
                                }
                            )
                        },
                    color = if (t.hornActive) CyberCyan.copy(alpha = 0.35f) else Color(0xFF111827),
                    shape = RoundedCornerShape(6.dp)
                ) {
                    Row(
                        modifier = Modifier
                            .fillMaxSize()
                            .padding(horizontal = 2.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.Center
                    ) {
                        Icon(
                            Icons.Default.VolumeUp,
                            contentDescription = null,
                            tint = if (t.hornActive) CyberCyan else Color(0xFF718096),
                            modifier = Modifier.size(13.dp)
                        )
                        Spacer(modifier = Modifier.width(3.dp))
                        Text(
                            text = "ГУДОК",
                            fontSize = 10.sp,
                            color = if (t.hornActive) CyberCyan else Color.White,
                            fontWeight = FontWeight.Bold
                        )
                    }
                }
            }
        }
    }
}

/**
 * Exact replica of scr_stats from display/main/ui.cpp!
 */
@Composable
private fun ColumnScope.StatsScreenDisplayMirror(t: VehicleTelemetry) {
    Card(
        modifier = Modifier
            .fillMaxWidth()
            .weight(1f),
        colors = CardDefaults.cardColors(containerColor = Color(0xFF070C16)),
        shape = RoundedCornerShape(12.dp),
        border = ButtonDefaults.outlinedButtonBorder.copy(brush = androidx.compose.ui.graphics.SolidColor(Color(0xFF1E293B)))
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(12.dp),
            verticalArrangement = Arrangement.SpaceBetween
        ) {
            Text(
                text = "СТАТИСТИКА ПОЇЗДКИ (DISPLAY SCR_STATS)",
                color = CyberCyan,
                fontSize = 12.sp,
                fontWeight = FontWeight.Bold
            )

            // Grid metrics
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                StatCell("TRIP", "%.1f km".format(t.tripDistanceKm))
                StatCell("ODO", "%.0f km".format(t.totalOdoKm))
                StatCell("MAX ШВ.", "%.0f km/h".format(t.maxSpeedKmh))
            }

            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                val totalSec = if (t.tripSeconds > 0) t.tripSeconds else (t.tripMinutes * 60)
                val timeStr = if (totalSec >= 3600) {
                    "%d:%02d:%02d".format(totalSec / 3600, (totalSec % 3600) / 60, totalSec % 60)
                } else {
                    "%d:%02d".format(totalSec / 60, totalSec % 60)
                }
                StatCell("ЧАС У РУСІ", timeStr)
                StatCell("FET / МОТОР", "%.0f / %.0f °C".format(t.tempMosfetC, t.tempMotorC))
                StatCell("НАПРУГА", "%.1f V".format(t.voltageV))
            }

            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                val badge = when (t.envSrcActive) {
                    1 -> " [D]"
                    2 -> " [L]"
                    3 -> " [M]"
                    else -> ""
                }
                val envVal = if (t.envValid) "%.1f°C  %d%%".format(t.tempAmbientC, t.humidityPct) else "NA"
                val envCol = if (t.envValid) Color.White else Color(0xFF94A3B8)
                StatCell("СЕРЕДОВИЩЕ$badge", envVal, envCol)

                val pressVal = if (t.envValid && t.pressureHpa > 300f) "%.1f hPa".format(t.pressureHpa) else "NA"
                val pressCol = if (t.envValid && t.pressureHpa > 300f) Color.White else Color(0xFF94A3B8)
                StatCell("АТМ. ТИСК", pressVal, pressCol)

                StatCell("ERPM / DUTY", "%d / %.0f%%".format(t.erpm, t.duty * 100f))
            }

            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                val dispVal = if (t.envDispValid) "%.1f°C %d%%".format(t.tempDispC, t.humDispPct) else "NA"
                val dispCol = if (t.envDispValid) CyberCyan else Color(0xFF64748B)
                StatCell("ENV КЕРМО (D)", dispVal, dispCol)

                val lwrVal = if (t.envLwrValid) "%.1f°C %d%%".format(t.tempLwrC, t.humLwrPct) else "NA"
                val lwrCol = if (t.envLwrValid) CyberGreen else Color(0xFF64748B)
                StatCell("ENV БОКС (L)", lwrVal, lwrCol)

                val luxVal = if (t.luxValid && t.ambientLux >= 0f) "%.0f lx".format(t.ambientLux) else "NA"
                val luxCol = if (t.luxValid && t.ambientLux >= 0f) Color.White else Color(0xFF94A3B8)
                StatCell("ОСВІТЛЕННЯ", luxVal, luxCol)
            }

            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                val rtcVal = if (t.rtcValid) "%02d:%02d:%02d".format(t.clockHour, t.clockMin, t.clockSec) else "--:--:--"
                StatCell("ЧАС (RTC)", rtcVal, Color.White)
                StatCell("ДАТА", t.rtcDateFormatted, Color.White)
                val gpsCol = when (t.gpsState) {
                    2 -> CyberGreen
                    1 -> CyberYellow
                    else -> Color(0xFF94A3B8)
                }
                StatCell("GPS", t.gpsStatusText, gpsCol)
            }

            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                StatCell("СТАТУС", t.faultString, if (t.faultCode == 0) CyberGreen else CyberRed)
                val wifiVal = when {
                    t.portalActive -> "AP Portal"
                    t.wifiStaOn && t.wifiStaIpOk -> t.wifiStaIp
                    t.wifiStaOn -> "STA..."
                    else -> "OFF"
                }
                val wifiCol = when {
                    t.portalActive -> CyberCyan
                    t.wifiStaOn && t.wifiStaIpOk -> Color.White
                    t.wifiStaOn -> CyberYellow
                    else -> Color(0xFF94A3B8)
                }
                StatCell("WI-FI", wifiVal, wifiCol)
                StatCell("CAN BUS ERR", "${t.lowerCanBusErr}", if (t.lowerCanBusErr > 0) CyberYellow else CyberGreen)
            }

            // Diagnostics ADC Row
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                StatCell("LOWER ГАЗ ADC", "${t.thrRaw} (%.0f%%)".format(t.thrPct), if (t.thrPct > 1f) CyberGreen else Color.White)
                StatCell("LOWER ГАЛЬМА ADC", "${t.brkRaw} (%.0f%%)".format(t.brkPct), if (t.brkPct > 1f) CyberRed else Color.White)
            }
        }
    }
}

@Composable
private fun StatCell(label: String, value: String, valueColor: Color = Color.White) {
    Column {
        Text(text = label, color = Color(0xFF718096), fontSize = 10.sp, fontWeight = FontWeight.SemiBold)
        Text(text = value, color = valueColor, fontSize = 13.sp, fontWeight = FontWeight.Bold, fontFamily = FontFamily.Monospace)
    }
}
