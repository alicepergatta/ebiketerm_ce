**ENG** | [УКР](../QUICK_START.md)

# Quick Start Guide — Getting Started with ebiketerm

Step-by-step guide for your first **ebiketerm** setup on an electric bicycle or electric scooter powered by a **VESC** controller: from choosing boards and flashing firmware to configuring VESC, pairing the Android app, and tuning for your ride.

---

## 1. Recommended Quick-Start Hardware

For the easiest start without designing a custom PCB, two off-the-shelf development boards are recommended:

| Node | Recommended Board | Why This Board |
|---|---|---|
| **Lower (VCU)** | **`ESP32-S3-N16R8-CAM`** | 16 MB Flash + 8 MB Octal PSRAM, **built-in MicroSD slot** (`GPIO 38/39/40`), onboard RGB WS2812 (`GPIO48`), and dual USB-C. The camera does not need to be connected — it is not used. |
| **Display (HMI)** | **[Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm)** | Compact ready-to-use module with a bright 1.47" IPS screen (172×320, ST7789), USB-C, and onboard RGB LED. |

<p align="center">
  <img src="../images/esp32_s3_n16r8_cam.jpg" alt="ESP32-S3-N16R8-CAM pinout" width="46%" />
  &nbsp;&nbsp;
  <img src="../images/waveshare_esp32_c6_lcd_147.jpg" alt="Waveshare ESP32-C6-LCD-1.47" width="46%" />
</p>

> **Alternative Display:** the CAN protocol (`0x100..0x20E`) is completely open — you are not locked into the Waveshare ESP32-C6-LCD-1.47 and can build your own display using any MCU and screen (OLED, E-Ink, 1602, VFD, etc.).

### What Else You Need for a Basic Setup
- **2× 3.3 V CAN transceivers** — e.g., **`SN65HVD230`** modules (one for Lower, one for Display).
- **CAN bus termination:** **120 Ω** termination resistors must only be present at the **two physical ends** of the bus (for example, VESC + Display). Desolder the 120 Ω resistor on any intermediate SN65HVD230 module.
- **5 V DC-DC power supply** from the bike/scooter battery to power Lower and Display.
- **3 tactile buttons** for the display (`MODE`, `+`, `-` — pulling the respective GPIOs to `GND`).
- **Throttle** (Hall-effect sensor, 0.8–4.2 V; power the sensor from +3.3 V or use a voltage divider so the ADC input stays ≤ 3.3 V) and, optionally, an analog electronic brake lever.

Full schematics, connectors, and pinouts for both boards: **[docs/en/pinout.md](pinout.md)**.

### Minimal Wiring for First Boot

| Connection | Lower (`ESP32-S3-N16R8-CAM`) | Display (`ESP32-C6-LCD-1.47`) |
|---|---|---|
| CAN TX / RX → `SN65HVD230` | `GPIO17` (TX) / `GPIO18` (RX) | `GPIO18` (TX) / `GPIO19` (RX) |
| Buttons `MODE` / `+` / `-` (to `GND`) | — | `GPIO0` / `GPIO20` / `GPIO23` |
| Throttle / Brake (12-bit ADC) | Fallback (`main`): `GPIO1` / `GPIO4` | Primary (`display`): `GPIO3` / `GPIO2` |
| BLE control button/Hall (`LOWER_BT_EN`) | `GPIO2` (active `LOW`, optional) | — |
| MicroSD (onboard slot) | `CLK=39`, `CMD=38`, `D0=40` | — |

> **Warning for ESP32-C6:** `GPIO12` and `GPIO13` are native USB (`D−/D+`). Do not connect peripherals to them!

---

## 2. Building & Flashing the Boards

### Option A — Build from Source (ESP-IDF ≥ 5.5)

```bash
# Activate ESP-IDF environment (export.sh on Linux/macOS or export.ps1 on Windows)

# 1. Flash Lower (ESP32-S3-N16R8-CAM)
cd lower
idf.py set-target esp32s3
idf.py -p <PORT_LOWER> build flash

# 2. Flash Display (Waveshare ESP32-C6-LCD-1.47)
cd ../display
idf.py set-target esp32c6
idf.py -p <PORT_DISPLAY> build flash
```

### Option B — TUI Flasher (`tools/flash_bike.py`)

For quick flashing, dual-board log monitoring, and CLI console access, use the included script (details in [docs/en/FLASHER_TUI_GUIDE.md](FLASHER_TUI_GUIDE.md)):

```bash
python3 tools/flash_bike.py --split
```

> **Update tip:** after the initial flash, update only the app partition (`0x20000`) or use the **`/ota`** web interface (Lower can update both itself and Display over CAN). This preserves NVS settings, odometer (`ODO`), and lever calibration.

---

## 3. VESC Configuration (VESC Tool)

The system is tested on **VESC FW 6.02** (6.05 is also supported). Before connecting to the CAN bus, configure the controller in **VESC Tool**:

1. **Motor Setup:**
   - Run the standard *Motor Setup Wizard (FOC)*, configure motor and battery current limits, thermal cutoffs, and ERPM/Duty limits.
   - Verify the motor spins smoothly in the correct direction.
2. **Control Mode (`App Settings → General`):**
   - **App to Use:** set to **`No App`**.
   > ⚠️ **Critical!** Leaving `ADC` or `PPM` enabled causes VESC to receive commands from both its local input and Lower over CAN simultaneously — resulting in jerking, current conflicts, and unsafe behavior.
   - **Timeout (`Timeout msec`):** set to `500–1000` ms, `Timeout Brake Current = 0 A` — guarantees drive cutoff if the CAN link drops.
3. **CAN Bus Settings (`App Settings → General`):**
   - **VESC ID:** set to **`91`** *(default `VESC_NODE_ID` in [`lower/main/config.h`](../../lower/main/config.h)). If you need another ID, change `VESC_NODE_ID` in `lower/main/config.h` and rebuild Lower. Do not use ID `100` — it is reserved for Lower's `VESC_OWN_CAN_ID`.*
   - **CAN Baud Rate:** **`500K`** (500 kbps).
   - **CAN Status Message Mode:** **`CAN_STATUS_1_2_3_4_5`**.
   - **CAN Status Rate (Hz):** `STATUS 1` — **50 Hz** (ERPM, current, duty); `STATUS 2..5` — **5–10 Hz** (voltage, temperatures, Wh/Ah).
4. Click **Write App Configuration** (`A↓`) and reboot the VESC.
5. **Link check:** power up Lower + Display + VESC. Battery voltage should appear on the main dashboard, and on the `STATS` screen (short press `MODE`) the `STATUS` line should show green **`OK`** (without `E100: NO VESC`).
6. *(Recommended)* Bind your controller in Lower's memory (**VESC Bind**): click the bind button in the web portal or run `vesc bind` in the USB/Telnet console. Lower will store the VESC UUID and operating limits in NVS.

---

## 4. Pairing the Android App (`ebiketerm Companion`)

The mobile app lives in [`android/`](../../android/) (Kotlin + Jetpack Compose + Nordic BLE) and lets you view live telemetry, edit settings, sync the RTC clock in one tap, and download ride SD logs over Wi-Fi.

### Installation
Build the APK in Android Studio or with Gradle:
```bash
cd android
./gradlew assembleDebug
```
Install the resulting APK (`android/app/build/outputs/apk/debug/`) on your phone and grant **Bluetooth / Nearby devices** permissions (plus Location on Android < 12).

### Pairing Steps (BLE GATT v4)

> 🔒 **Safety requirement:** the vehicle must be **completely stationary** (`speed == 0 km/h`), otherwise Lower automatically rejects pairing requests.

1. **Enable Bluetooth on Lower** using any of the three methods:
   - **From Display:** `MODE` (open `Settings`) → **`Lower BT`** → **`ON`**.
   - **Hardware (button or magnetic Hall sensor on `GPIO2`):** hold for **`3 seconds`** to toggle BLE.
   - **Via CLI / Telnet:** run `bt on`.
   - *ESP32-S3 onboard indicator:* the onboard RGB LED glows soft **cyan/blue** (waiting for connection).
2. **Open `ebiketerm Companion`** on your phone. The app scans automatically and finds **`ebiketerm`**.
3. **Tap connect** — Lower enters pairing mode (**60 s** timeout, S3 onboard LED blinks **yellow**). Confirm pairing in one of two ways:
   - **Method 1 (via Display):** a modal dialog appears on Display showing a **6-digit PIN** (`XXX XXX`). Enter this PIN in the Android app.
   - **Method 2 (headless / without Display):** while the pairing request is active, hold the button/magnet on `GPIO2` (`LOWER_BT_EN`) for **0.5 seconds** — Lower approves pairing without entering a PIN.

<p align="center">
  <img src="../images/ui_bt_pin.png" alt="BLE Pairing PIN screen" width="172" />
</p>
4. **Done!** The S3 onboard LED turns **green**, and the auth token is saved in NVS (up to **4** paired devices are supported). Future connections happen automatically without a PIN.
5. **Right after pairing**, tap **RTC Sync** in the app to set accurate UTC time on the DS3231 clock.

*To clear all paired devices:* hold the button/Hall sensor on `GPIO2` for **8 seconds** or run `bt clear` in CLI/Telnet.

---

## 5. Tuning for an E-Bike or E-Scooter

All core parameters are easiest to configure via the **built-in Wi-Fi Web Portal** (most complete set of options) or via the **Android Companion App**.

### Opening the Web Portal
1. On Display, go to `Settings` → **`WiFi Portal`** → **`ON`**.
2. Connect from your phone or laptop to the Wi-Fi network **`me0west7`** (default passphrase: `ride8420` — change it in the web form after first login).
3. The Captive Portal opens automatically, or navigate in your browser to **`http://192.168.4.1/`**.

### Step 5.1 — Motor, Wheel & Speedometer Parameters

| Parameter | What to Enter | E-Scooter (typical) | E-Bike (typical) |
|---|---|---|---|
| **Wheel Diameter** (`wheel_diam_mm`) | Outer loaded tire diameter, mm *(or `circumference_mm / 3.1416`)* | 8.5": `215` · 10": `250–255` · 11": `275–285` | 26": `665` · 27.5": `700` · 29": `735–745` |
| **Motor Poles** (`motor_poles`) | Rotor magnet count (`2 × pole pairs`, same as VESC Tool) | Hub motor: usually **`30`** (15 pairs) | Direct Drive (DD): **`46`** · Geared hub: `16–20` · High-pole: `88–102` |
| **Gear Ratio** (`gear_ratio`) | Rotor revolutions per 1 wheel revolution | Direct drive: **`1.0`** | Direct drive: **`1.0`** · Geared / mid-drive: actual ratio (e.g. `5.0`) |
| **Speedometer Source** (`Speed src`) | Source for speed calculation | **`VESC`** *(rotor always spins with wheel)* | **DD:** `VESC` · **Geared hub (freewheel clutch):** **`Sensor`** or **`Hybrid`** *(requires wheel Hall sensor on `GPIO14`)* |

> **Why does a geared e-bike hub motor need a wheel sensor?** Because of the internal freewheel clutch, the rotor stops (`ERPM = 0`) when coasting or pedaling without throttle, so `VESC` mode would read `0 km/h`. In `Hybrid` or `Sensor` mode, speed and distance remain accurate at all times.

### Step 5.2 — Battery
Enter your pack parameters in the web portal:
- **Series cell count (`battery_cells`):** e.g. `10` (36V), `13` (48V), `14` (52V), `16` (60V), `20` (72V).
- **Single-cell voltage (`battery_min_v` / `battery_max_v`):**
  - **Li-Ion (NMC/NCA):** `3.0–3.2 V` min / `4.2 V` max.
  - **LiFePO4:** `2.5–2.8 V` min / `3.65 V` max.

### Step 5.3 — Throttle & Electronic Brake Calibration
1. On Display, select `Settings` → **`Throttle src`**:
   - **`display`** — if levers are wired to the Display board (`GPIO3` throttle, `GPIO2` brake);
   - **`main`** — if levers are wired to Lower (`GPIO1` throttle, `GPIO4` brake).
2. Open `Settings` → **`Calib ADC`** and complete the 7-step wizard (min / deadband / max for throttle and brake → save). Detailed instructions: **[docs/en/CALIBRATION.md](CALIBRATION.md)**.
3. If you do not have an analog brake lever, simply step through the brake pages unchanged — the internal pull-down holds it at zero.

<p align="center">
  <img src="../images/ui_setup.png" alt="SETUP menu" width="160" />
  &nbsp;&nbsp;
  <img src="../images/ui_calib.png" alt="Throttle/Brake calibration" width="160" />
</p>

### Step 5.4 — Ride Modes (`MODE N, 1..5, R`)
Configure limits for each of the 5 modes in the web portal (`current_scale`, `max_duty`, `max_speed`, `erpm_limit`, plus `fw_current` / `fw_duty_start` for Field Weakening):
- **For an e-scooter:** it is convenient to set `MODE 1` as a pedestrian mode (`15–20 km/h`, `current_scale 0.25–0.35`) and lower `tune_ramp` for smoother launches without spinning the front tire.
- **For an e-bike with PAS:** connect the PAS sensor to `GPIO13`, open `Settings → PAS calib`, and turn the pedals one full revolution to save the exact disc magnet count (`4..36`).
- **Reverse (`MODE R`):** optionally enable `Reverse` in the web portal or Android App (engages only at a complete stop).
- **Time Zone (`TZ / DST`):** set your base UTC offset (for example, `+120 min` for Kyiv) and `DST = auto`.

---

## 6. Handlebar Button Controls (Cheat Sheet)

| Button | Short Press | Long Hold (> 0.6 s) |
|---|---|---|
| **`MODE`** | Cycle screens: `Dashboard` → `STATS` → `Settings` | On `Dash`/`STATS`: **Power Off** · In menus: **exit to Dashboard** |
| **`+` (PLUS)** | Ride mode up (`MODE +1`) / in menus: cursor up | Toggle **Headlight** ON/OFF |
| **`-` (MINUS)** | Ride mode down (`MODE −1`) / in menus: cursor down | On `Dash`: **Field Weakening** · On `STATS 2/2`: **Reset Trip** |

---

## 7. First Bench Test (Safety Checklist)

1. Lift the driven wheel off the ground (work stand / block).
2. Make sure `MODE 1` (lowest power) or `MODE N` is active.
3. Verify **`VESC OK`** status and a realistic battery voltage on screen.
4. Gently apply throttle — the wheel should spin up smoothly, displayed speed should climb, and pulling the electronic brake should immediately zero drive current and engage regeneration (negative watts shown in green).
5. Click "Save & disable portal" in the web UI before riding so the Wi-Fi AP does not keep SD logging paused.
