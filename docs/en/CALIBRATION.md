**ENG** | [УКР](../CALIBRATION.md)

# Throttle & Electronic Brake Calibration Guide (ebiketerm)

This guide covers calibrating the analog Hall-effect throttle and regenerative electronic brake sensors in **ebiketerm**.

---

## 1. Architecture & Signal Sources

The analog control input source is selectable from the display menu (`Thr/Brk source`):

| Source (`thr_src`) | Description | Where Sensors Connect |
|---|---|---|
| **`display`** (0) | Levers wired to handlebar / Display board | ESP32-C6 (GPIO3 throttle, GPIO2 brake) |
| **`main`** (1) | Levers wired to Lower controller (LOWER) | ESP32-S3 (GPIO1 throttle, GPIO4 brake) |
| **`off`** (2) | Drive disabled (safe debug mode) | — |

### Hardware ADC Pins:
* **DISPLAY Board (ESP32-C6):**
  * Throttle: `GPIO3` (ADC1, `ADC_CHANNEL_3`, 0..3.3V)
  * Brake: `GPIO2` (ADC1, `ADC_CHANNEL_2`, 0..3.3V)
* **LOWER Board (ESP32-S3):**
  * Throttle: `GPIO1` (`PIN_SPARE1`, ADC1, `ADC_CHANNEL_0`, 0..3.3V)
  * Brake: `GPIO4` (`PIN_SPARE2`, ADC1, `ADC_CHANNEL_3`, 0..3.3V)

---

## 2. Opening the Calibration Screen

1. From the main dashboard, short-press **`MODE`** until you reach **SETUP (Settings)**.
2. Use **`+`** (up) and **`-`** (down) to select:
   ```text
   > Thr/Brk calib
   ```
3. Short-press **`MODE`** to enter.
4. The top line displays the active source:
   * `SRC: DISPLAY (GPIO3/2)` — when Display is selected in settings.
   * `SRC: MAIN / LOWER (CAN)` — when Lower is selected.

---

## 3. Calibration Screen Layout

<p align="center">
  <img src="../images/ui_setup.png" alt="SETUP menu" width="172" />
  &nbsp;&nbsp;
  <img src="../images/ui_calib.png" alt="Throttle/Brake calibration screen" width="172" />
</p>

```text
┌──────────────────────────────────────┐
│       CALIBRATION                    │
│       SRC: DISPLAY (GPIO3/2)         │
├──────────────────┬───────────────────┤
│    THROTTLE      │      BRAKE        │
│   RAW: 1845      │   RAW:  820       │  <- Live raw ADC readings (0..4095)
│   OUT:  45 %     │   OUT:    0 %     │  <- Computed output (0..100%)
│                  │                   │
│   ┌──┐ -M 2000   │   ┌──┐ -M 2600    │  <- Maximum marker (full travel)
│   │██│           │   │  │            │
│   │██│ -DB 1740  │   │  │ -DB  840   │  <- Deadband marker (activation threshold)
│   │  │ -0 1700   │   │  │ -0   800   │  <- Minimum marker (released)
│   └──┘           │   └──┘            │
├──────────────────┴───────────────────┤
│ > 1. THROTTLE: MIN <                 │  <- Active wizard step
│ Min: 1700 (Raw: 1845)                │  <- Current parameters
│ [+] Capture      [-] -10             │  <- Action hints
│ [MODE]: Next step  [Hold]: Exit      │
└──────────────────────────────────────┘
```

* **Left bar (Green):** live throttle monitor.
* **Right bar (Red):** live brake monitor.
* **Indicator bars:** fill in real time from 0% to 100%. Below the deadband threshold, output is strictly 0% (no unintended motor twitching).

---

## 4. Step-by-Step Calibration Procedure

Short-pressing **`MODE`** advances through the 7 wizard steps:

### Step 1: THROTTLE — MINIMUM (Released Position)
1. Release the throttle completely.
2. Press **`+`** (PLUS) → captures the current raw ADC reading as `MIN`.
3. *(Optional)* Press **`-`** (MINUS) to nudge the value down by 10 for margin.

### Step 2: THROTTLE — DEADBAND
1. Use **`+`** (+5) and **`-`** (-5) to adjust the deadband width (default: 40 ADC counts).
2. The `-DB` tick on the bar shows the threshold above which motor response begins, preventing accidental starts from ADC noise or temperature drift.

### Step 3: THROTTLE — MAXIMUM (Full Travel)
1. Hold the throttle at full travel.
2. Press **`+`** (PLUS) → captures the current reading as `MAX`.
3. Sweep the throttle and verify the bar fills smoothly from 0% to 100%.

### Step 4: BRAKE — MINIMUM (Released Position)
1. Release the brake lever completely.
2. Press **`+`** (PLUS) to capture `MIN`.

### Step 5: BRAKE — DEADBAND
1. Use **`+`** and **`-`** to set the deadband (default: 40 ADC counts).

### Step 6: BRAKE — MAXIMUM (Full Travel)
1. Squeeze the brake lever to full travel.
2. Press **`+`** (PLUS) to capture `MAX`.

### Step 7: SAVE & EXIT
1. The screen displays: `▶ 7. SAVE & EXIT ◀`.
2. Press **`MODE`** or **`+`**.
3. **What happens on save:**
   * If **DISPLAY** is selected: parameters are saved to Display's non-volatile NVS storage.
   * If **LOWER** is selected: Display transmits all 6 parameters over CAN to Lower, and LOWER saves them to its Flash NVS.
   * The screen returns to the Settings menu automatically.

> **Quick exit without saving:** at any time, hold **`MODE`** (>0.6 s) to close the screen without applying changes.

---

## 5. Safety: Brake Override, Open-Circuit Protection & Alternatives

The 500 Hz drive loop includes multiple layers of protection:
* **Brake Override:** if the brake sensor is pressed past **>5% travel** (`raw > min + 200`), throttle is **immediately forced to 0**. Even if a throttle sticks, squeezing the electronic brake cuts drive completely and applies smooth regenerative braking to the VESC.
* **Open-Circuit / Disconnected Sensor Protection:** ADC inputs enable internal pull-down resistors and clamp out-of-range readings so an unplugged connector cannot trigger unintended throttle or braking.
* **Fallback ADC Auto-Switch (`Auto Thr Fallback`):** if `auto_thr_fallback` is enabled in Dev Menu / Android and Lower's local ADC is calibrated, losing CAN from Display (>500 ms) allows Lower to automatically fall back to local levers on CN4.
* **CLI & Android Calibration:** `min/max/deadband` values can also be read and set directly via the USB CLI (`calib`) or in the **Android Companion App** settings (BLE GATT v4).
