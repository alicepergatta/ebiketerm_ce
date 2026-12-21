**ENG** | [УКР](../UNDERGLOW_SPEC.md)

# 🌈 Addressable Frame Underglow Specification & Integration Plan (WS2812)

This document defines the architecture, CAN protocol, operating modes, and hardware test plan for addressable frame underglow / marker LED strips in **ebiketerm**.

> [!NOTE]
> **Current status (2026-12):** base WS2812 drivers (`GPIO11/12` on Lower, `GPIO8` on Display), NVS/web-portal RGB color persistence, and the 8×8 matrix stub (`ws2812_matrix_tick`) are already implemented. Dynamic modes (`Breathe` / `Reactive` / `Rainbow` / `Charging`) and bytes `b[4..7]` in `0x104` are on the roadmap.

---

## 1. Hardware Architecture

* **Strip Controller:** Lower Board — direct hardware timing via ESP32 RMT peripheral.
* **LED Type:** WS2812B / SK6812 (5V addressable RGB LEDs, standard 800 kHz timing).
* **Mounting:** underside of the downtube and/or chainstays, aimed downward onto the road surface.
* **Power:** 5V rail from the onboard DC-DC converter sized with adequate current margin (~60 mA per LED at 100% full white).
* **Handlebar Mirroring:** the Display's onboard LED (`GPIO 8` WS2812) mirrors the strip's color and status right in the rider's line of sight.

---

## 2. Operating Modes & Vehicle Safety Integration

Addressable underglow serves both an aesthetic role ("neon") and an active visibility/safety function on the road.

### 2.1. Base Modes (Ambient & Markers)
1. **Custom Static:** solid color chosen by the rider in the web portal or via Serial CLI (`ws2812 <R> <G> <B>`), saved in NVS.
2. **Breathing:** smooth sinusoidal brightness modulation of the chosen color (0.5–1.0 Hz).
3. **Dynamic Reactive (Speed / Power Reactive):**
   * During acceleration, color shifts smoothly from calm cyan to deep orange/red proportional to motor current or power.
   * Synchronized to pedal cadence (PAS) — smooth light pulses traveling along the frame.

### 2.2. High-Priority Safety & Signal Overrides
Any ambient mode is instantly overridden by safety events with highest priority:
1. **Brake Light Mirroring (Emergency Brake Strobe / Solid Red):**
   * Pressing any brake lever (`EBT_IND_BRAKE` or `brake_pm > 0`) immediately flashes the entire frame strip bright red (optionally starting with a brief 3-pulse strobe).
2. **Running Turn Signals:**
   * Engaging a turn signal (`EBT_IND_TURN_L` / `EBT_IND_TURN_R`) sweeps an amber wave (`#FF8C1A`) front-to-back on the active side or full strip, synchronized with the display turn indicators.
3. **Hazard Mode:**
   * Synchronous amber or red pulsing while hazard lights are active.
4. **Charging Gauge:**
   * While plugged in to charge, the strip acts as a full-frame progress bar: filling smoothly in green from bottom bracket to headtube according to battery SOC (0–100%).

---

## 3. CAN Bus Protocol

To synchronize Lower (which drives the strip) with Display (which renders the status icon), unused bytes in the existing `0x104 DASH_INDIC` frame are allocated:

### `0x104 DASH_INDIC` Frame Layout (8 bytes):
| Byte | Field | Description |
|---|---|---|
| `b[0]` | `ind_flags` | Indicator bitmask (`HEAD`, `BRAKE`, `TURN_L`, `TURN_R`, `HORN`, `PAS`, `FW`) |
| `b[1]` | `pas_level` | Pedal assist level |
| `b[2]` | `fault_code` | System fault code (0 = OK) |
| `b[3]` | `link` | Link flags (`VESC_OK`, `PORTAL_ON`, `REV_EN`) |
| `b[4]` | `underglow_mode` | **Underglow mode:** `0` = Off, `1` = Static, `2` = Breathe, `3` = Reactive, `4` = Rainbow |
| `b[5]` | `ws2812_r` | Red channel (0..255) |
| `b[6]` | `ws2812_g` | Green channel (0..255) |
| `b[7]` | `ws2812_b` | Blue channel (0..255) |

> [!TIP]
> This avoids allocating a new CAN ID and carries full underglow status along with dashboard indicators at 20–30 Hz.

---

## 4. Display UI Representation

* **Icon:** pixel-art bicycle silhouette with a neon tube beneath the frame and light rays onto the road (`22×14 px`).
* **Placement:** left column at `y=117` (symmetrical to the Horn icon on the right).
* **Color Sync:** badge tint tracks the live WS2812 color (Neon Magenta, Cyan, Gold, etc.).

---

## 5. Step-by-Step Hardware Rollout Plan

After PCB assembly and installation:
1. **Power & RMT Signal Test:**
   * Verify 5V rail stability under worst-case load (100% white).
   * Scope the WS2812 data waveform (no ringing, clean 3.3V or level-shifted 5V amplitude).
2. **Basic Color Calibration:**
   * Run `ws2812 <r> <g> <b>` via console and verify RGB channel order/accuracy.
3. **Safety Override Priority Test:**
   * Verify instant brake response (< 20 ms switch latency).
   * Verify phase lock between frame running turn signals and display indicators.
4. **Night Road Test:**
   * Evaluate contrast and readability of the display icon both at night and in sunlight.
