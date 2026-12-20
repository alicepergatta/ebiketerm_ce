package com.ebiketerm.companion.ui.theme

import androidx.compose.material3.darkColorScheme
import androidx.compose.ui.graphics.Color

val DarkBackground = Color(0xFF070B12)
val DarkSurface = Color(0xFF101726)
val CyberCyan = Color(0xFF00E5FF)
val NeonGreen = Color(0xFF00E676)
val BrightOrange = Color(0xFFFF9100)
val DangerRed = Color(0xFFFF1744)
val AccentPurple = Color(0xFF7C4DFF)
val TextPrimary = Color(0xFFFFFFFF)
val TextSecondary = Color(0xFF8A99AD)

// Direct display palette aliases (matching display/main/ui.cpp)
val CyberGreen = Color(0xFF33CC55)
val CyberYellow = Color(0xFFE0B020)
val CyberRed = Color(0xFFFF5555)
val CyberOrange = Color(0xFFFF8C1A)
val CyberBlue = Color(0xFF0088FF)

val AppColorScheme = darkColorScheme(
    primary = CyberCyan,
    secondary = NeonGreen,
    tertiary = BrightOrange,
    background = DarkBackground,
    surface = DarkSurface,
    error = DangerRed,
    onPrimary = Color.Black,
    onBackground = TextPrimary,
    onSurface = TextPrimary
)
