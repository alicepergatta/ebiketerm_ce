**ENG** | [УКР](../STATUS.md)

# ebiketerm — Project Technical Status

Dual-board dashboard and Vehicle Control Unit (VCU) system for electric bicycles and scooters on a shared **500 kbps CAN bus**.
This document is the current technical brief for the system. For full pinouts see [docs/en/pinout.md](pinout.md); for the CAN catalog see [docs/en/can_message_catalog.md](can_message_catalog.md).

---

## 1. Build & Flashing

- **ESP-IDF v5.5.1.** Two independent firmwares (`lower/` **`ESP32-S3-N16R8`** and `display/` **`ESP32-C6`**) + shared components `proto/ebiketerm_proto/` and `edition/ebt_edition/` + mobile app `android/` (Kotlin / Jetpack Compose).
- **Shared headers (`proto/`):** after editing `proto/ebiketerm_proto/*.h`, always rebuild **both** boards (`lower` and `display`). If strange behavior appears on Windows after header edits, run `idf.py fullclean` (with VS Code closed so `kconfserver` does not lock `build/config.env`).
- **`CONFIG_FREERTOS_HZ = 1000` on both boards:** the drive loop and `DRIVE_CMD` transmission run at 500 Hz (2 ms period).
- **ESP32-C6 (Display): GPIO12 / GPIO13 = native USB (D−/D+). Do not use.**
- **Preserving NVS when flashing:** on an already-flashed board, flash only the app partition (`0x20000`) or update over the air (`/ota`) to keep odometer (`ODO`), ADC calibration, hardware revision, and VESC binding intact.
- **Local build pipeline:** `scripts/build_and_publish.ps1` (uses `$env:IDF_PATH` or `-IdfPath`).

---

## 2. Architecture

Two boards + VESC on a single **500 kbps CAN bus** (120 Ω terminators at the two physical ends).

- **LOWER (`ESP32-S3-N16R8`)** — VCU / executor. Chosen specifically with generous compute and memory headroom (16 MB Flash + 8 MB PSRAM): VESC bus master, 500 Hz drive loop, sensors, GPS, RTC, SD logging, lighting/signals, Wi-Fi AP Captive Portal / Wi-Fi STA + HTTP + Telnet `:23`, NimBLE GATT v4, and OTA manager (including pushing Display firmware over CAN).
- **DISPLAY (reference — [Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm), [Wiki](https://docs.waveshare.com/wiki/ESP32-C6-LCD-1.47))** — HMI on 172×320 ST7789 + LVGL 8.4 (`LV_MEM_SIZE = 128 KB` in `display/main/lv_conf.h` and `sdkconfig.defaults`), buttons, local 12-bit throttle/brake ADC, handlebar I2C sensors (`VEML7700` + `BME280`), and `IGN_LATCH` power self-hold. The protocol is open — you can build a custom display on **VFD**, **1602**, **OLED/E-Ink**, and any MCU.
- **VESC** — FW 6.02, **App to Use = No App** (Lower over CAN is the sole current command source). VESC uses 29-bit extended IDs; ebiketerm frames use 11-bit standard IDs.
- **Edition layer (`edition/ebt_edition/`):** default builds use Community Edition (`[CE]`); supports external overlay components via `EBT_OVERLAY_DIR` without forking core.

### Lower Core Affinity (Critical — Do Not Violate)
Wi-Fi runs on Core 0 at high priority, so all real-time CAN and drive control tasks are strictly pinned to **Core 1**:

| Core 1 (real-time, no Wi-Fi / I2C) | Core 0 (peripherals, Wi-Fi, BLE, I2C, SD) |
|---|---|
| `can_rx` (prio 12) | `portal` / Wi-Fi AP & STA / HTTP / DNS / Telnet `:23` |
| `drive_ctrl` (prio 11, 500 Hz) | `bme280` (1 Hz + RTC cache poll), `bmi160` |
| `can_health` (prio 10), `dash_tx` (prio 8) | `gps`, `sd_log`, `vesc_id`, `scr_watch`, `ble_server` |
| — | `turn_blink` (20 Hz), `speed_task` (40 Hz), `ota_mgr` |

- `twai_transmit` in the drive loop uses timeout `0` (never blocks the 2 ms tick).
- DS3231 RTC reads are handled inside `bme280_task` on Core 0 (1 Hz `rtc_get_cached()` under a spinlock) so `dashboard_tx` on Core 1, BLE, and SD never block on I2C transactions.

---

## 3. Pinout (Summary; Full — [docs/en/pinout.md](pinout.md))

### LOWER (`ESP32-S3-N16R8`, matching [schematic](../schematic/Main%20PCB%28new%2C%20lower%29.png) rev 1.9 / [commutation PCB](../schematic/Commutation%20PCB%2BLight%20SW.png) rev 1.9)

| Subsystem | Signal(s) | GPIO | Notes |
|---|---|---|---|
| Power (self-latch) | `IGN_EN_LWR` | `5` | DC-DC / VESC IGN self-hold |
| CAN (TWAI) | `TX` / `RX` | `17` / `18` | SN65HVD230 *(HW 1.1: `18`/`17`)* |
| I2C0 | `SDA` / `SCL` | `15` / `16` | `DS3231`, `BME280`, `BMI160` |
| Motion sensors | `SPD_SENS` / `PAS_SENS` | `14` / `13` | Wheel Hall / PAS via optocouplers |
| Headlight | `HEADLOW` / `HEADHIGH` | `7` / `6` | Low / high beam |
| Signals | `TURN_L` / `TURN_R` / `STOP` / `HORN` | `41` / `42` / `47` / `8` | Turn signals, brake light, horn |
| WS2812 LEDs | `WLED1` / `WLED2` / `BOARD_RGB` | `11` / `12` / `48` | External strips + onboard RGB |
| Bluetooth | `LOWER_BT_EN` / `VESC_BT_EN` | `2` / `21` | TI DRV5033 Hall (`0.5s`/`3s`) / VESC BT power |
| GPS (UART1) | `RX` / `TX` | `9` / `10` | NMEA 9600 baud |
| SDMMC (1-bit) | `CLK` / `CMD` / `D0` | `39` / `38` / `40` | Onboard MicroSD slot |
| Fallback ADC (`main`) | `SPARE1` (throttle) / `SPARE2` (brake) | `1` / `4` | ADC1_CH0 / ADC1_CH3 (CN4) |

### DISPLAY ([Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm), matching [schematic](../schematic/C6-LCD-147%20miniterm.png) rev 1.9)

| Subsystem | Signal(s) | GPIO | Notes |
|---|---|---|---|
| LCD ST7789 (SPI) | `MOSI` / `SCLK` / `CS` / `DC` / `RST` / `BL` | `6` / `7` / `14` / `15` / `21` / `22` | 172×320, 20 kHz backlight PWM |
| CAN (TWAI) | `TX` / `RX` | `18` / `19` | SN65HVD230 |
| I2C (handlebar) | `SDA` / `SCL` | `5` / `4` | `VEML7700` + `BME280` *(HW 1.1: `1`/`4`)* |
| Buttons | `MODE` / `PLUS` / `MINUS` | `0` / `20` / `23` | Internal pull-up |
| Power (self-latch) | `DISP_IGN_LATCH` | `1` | `IGN_EN_DISP` optocoupler *(HW 1.1: `5`)* |
| Levers | Throttle / Brake (12-bit ADC) | `3` / `2` | ADC1_CH3 / ADC1_CH2 |
| RGB LED | `DISP_RGB_LED` | `8` | Onboard/handlebar WS2812 |
| USB (native) | `D−` / `D+` | `12` / `13` | **Do not use!** |

---

## 4. CAN Protocol (Summary; Full — [docs/en/can_message_catalog.md](can_message_catalog.md))

| Direction | CAN ID | Purpose |
|---|---|---|
| **LOWER → DISPLAY** | `0x100..0x106` | `PRIMARY`, `BATTERY`, `TEMPS`, `TRIP`, `INDIC`, `TIME` (local + GPS), `MOTOR` |
| **LOWER → DISPLAY** | `0x107..0x10B` | `LOWER_VER`, `DASH_ENV` (`[D]/[L]/[M]`), `CALIB_TELE`, `PULSE_TELE`, `WIFI_IP` |
| **LOWER → DISPLAY** | `0x10E`, `0x1E0..0x1E2` | `LOWER_HB` (heartbeat), CAN OTA (`0x1E0..0x1E1`), CAN screenshot & remote control (`0x1E2`) |
| **DISPLAY → LOWER** | `0x201..0x203` | `USER_CMD`, `DRIVE_CMD` (500 Hz, 12-bit throttle+brake), `SETTINGS_WR` |
| **DISPLAY → LOWER** | `0x205..0x207` | `DISP_SENSORS` (`VEML7700` lux), `DISP_ENV` (`Display BME280`), `SCREEN_VER` |
| **DISPLAY → LOWER** | `0x20E`, `0x2E0..0x2E2` | `SCREEN_HB` (32-bit `uptime_s` + `reset_reason` + `bl%`), CAN OTA ACK (`0x2E0`), RLE screenshot (`0x2E1..0x2E2`) |
| **Reserved extensions** | `0x300..0x3FF` | `T-Box` (telematics, navigation, commands, policies, OTA) |
| **Reserved extensions** | `0x400..0x4FF` | `BMS` (cells/temperatures) and `AUX` (servo) |

### `SETTINGS_WR` Keys (`0x203`, canonical in `proto/ebiketerm_proto/ebt_can_msgs.h`)

| # | Key | Value |
|---|---|---|
| 1 | `EBT_SET_THR_SRC` | `0`=display, `1`=main (Lower ADC), `2`=off |
| 2 | `EBT_SET_VESC_BT` | `0/1` — VESC BT module power (`GPIO21`) |
| 3 | `EBT_SET_AUTOLIGHT` | `0/1` — auto headlight via `VEML7700` (`<30 lx` ON, `>60 lx` OFF) |
| 4 | `EBT_SET_PORTAL` | `0/1` — Wi-Fi AP Captive Portal |
| 5 | `EBT_SET_BRAKE_SIG` | `0/1` — forced brake-light test |
| 6 | `EBT_SET_TURN` | `0`=off, `1`=L, `2`=R, `3`=hazard |
| 7 | `EBT_SET_SPEED_SRC` | `1`=VESC (ERPM), `2`=Sensor (GPIO14), `3`=Hybrid |
| 8 | `EBT_SET_PAS_PULSES_PER_REV` | `4..36` PAS disc magnets |
| 10..15 | `EBT_SET_LOWER_{THR,BRK}_{MIN,MAX,DB}` | Lower local ADC calibration (`0..4095`, deadband `0..1000`) |
| 16 | `EBT_SET_LOWER_CALIB_SAVE` | `1` → save Lower calibration to NVS |
| 17 | `EBT_SET_CALIB_ACTIVE` | `1` — lock drive output while calibrating |
| 18 | `EBT_SET_LOWER_BT` | `0/1` — Lower BLE GATT server |
| 19 | `EBT_SET_AUTO_THR_FALLBACK` | `0/1` — auto fallback to Lower ADC on CAN loss (>500 ms, if calibrated) |
| 20 | `EBT_SET_WHEEL_DIAM_MM` | Wheel diameter, mm (`200..1000`, default `735`) |
| 21 | `EBT_SET_MOTOR_POLES` | Motor pole count (`2..120`, default `88`) |
| 22 | `EBT_SET_ENV_SRC` | `0`=Auto (Disp→Lower), `1`=Display, `2`=Lower, `3`=Mean |
| 23 | `EBT_SET_WIFI_STA` | `0/1` — Wi-Fi client (STA + HTTP + Telnet `:23`, mutually exclusive with AP) |
| 24 | `EBT_SET_RTC_EPOCH` | Unix epoch UTC (`uint32_t`, sec) — DS3231 sync |
| 25 | `EBT_SET_WIFI_STA_KEEP` | `0/1` — auto-start Wi-Fi STA on boot (Dev Menu) |
| 26 | `EBT_SET_REVERSE_EN` | `0/1` — enable reverse mode (`MODE R`) |

> **Protocol rule:** every new key takes the next unused number; existing numbers are never reused.

---

## 5. Implemented & Verified Subsystems

### Drive Control, Safety & Inputs
- **500 Hz Drive Loop (`can_link.cpp`):** rate-invariant ramps (`RATE_K`), asymmetric tapering against ride mode limits (`current_scale`, `max_speed`, `erpm_limit`, `max_duty`), brake override, signed current and power (negative = regeneration, displayed in green).
- **12-bit `DRIVE_CMD` (`0x202`, 500 Hz):** synchronous throttle & brake transmission from Display, protective ADC pull-down against floating disconnected sensors, independent calibration for Display and Lower (via Display, CLI, and Android) + `auto_thr_fallback`.
- **Modes `N`, `1..5`, `R` (Reverse) & Field Weakening (FW):** reverse engages only at standstill (prevents false `VESC reboot detected` on direction reversal); FW toggles via long `-` on Dashboard and writes `mcconf` to VESC only on actual state change.
- **Power Self-Latch (`IGN_LATCH`):** Lower `GPIO5` + Display `GPIO1` (optocoupler). Keeps the 5V rail alive during Lower flashing/reboots; non-blocking LVGL poweroff timer (150 ms). Boot guard on `MODE` button (600 ms `armed[]` — ignores release after power-on).

### Display & UI (`display/`, LVGL 8.4)
- **Memory & Performance:** `LV_MEM_SIZE = 128 KB` (~82 KB free), 30 Hz dirty-flag caching, subscreen throttling (4–10 Hz), 20 kHz backlight PWM with logarithmic auto-brightness (`VEML7700`) and screensaver, dynamic 2-row status bar overflow when 5+ icons are active.
- **Screens:** Dashboard · 2-page `STATS 1/2` (`TRIP`, `ODO`, `MAX SPD`, `RIDE TIME`, `FET/MOT`, `BATT`, `DUTY`, `STATUS`) ↔ `STATS 2/2` (`TIME`, `DATE`, `GPS`, `ENV [D]/[L]/[M]`, `BARO`, `LIGHT`, `WI-FI`, `PAS` + **`Hold [-]: RESET TRIP`** with `[+] YES / [-] NO` modal) · `SETTINGS` · `Version Info` (builds, `[CE]` edition, 32-bit `uptime`, `reset_reason`) · `Dev Menu` (8 `+` clicks on `Version Info`; `Wi-Fi STA`, `Keep STA boot`, `BT_BTN` indicator, greyed-out `SOON` entries for `Cruise Ctrl` / `OTA via Wi-Fi` / `SSH Server`) · `Calib` · `PAS Calib` · `Selftest` · `BLE PIN`.
- **OTA Animations:** 2-line centered headers (`OTA UPDATING / (DISPLAY)`, `FLASH / LOWER`, `LOWER / UPDATED!`), button wake for backlight during OTA, UI watchdog in `ui_tick_cb`, CLI test `ota_test`.

<p align="center">
  <img src="../images/ui_dashboard.png" alt="Dashboard" width="135" />
  <img src="../images/ui_dashboard_full.png" alt="Dashboard (2-row status bar)" width="135" />
  <img src="../images/ui_stats1.png" alt="STATS 1/2" width="135" />
  <img src="../images/ui_stats2.png" alt="STATS 2/2" width="135" />
  <img src="../images/ui_setup.png" alt="SETUP" width="135" />
  <img src="../images/ui_bt_pin.png" alt="BLE PIN" width="135" />
</p>

### Sensors, Climate, Time, Navigation & Lighting
- **Dual-ENV (two BME280 + VEML7700):** on handlebar (`Display`) and in enclosure (`Lower`) with source selection (`Auto` / `Display` / `Lower` / `Mean`), `[D]/[L]/[M]` tag, and both sensors logged to SD CSV (`NA` if absent). Silent I2C auto-detect (`i2c_master_probe`) with no NACK log spam.
- **DS3231 RTC + UART1 GPS:** RTC stores pure **UTC**; local offset and DST (`off/auto/on`) are applied only on display (`rtc_add_minutes()`). Manual `GPS → RTC` sync (protects against GPS EW spoofing) + RTC sync from Android Companion (`EBT_SET_RTC_EPOCH = 24`) and Telnet `rtc set`.
- **Speedometry (VESC / Hall GPIO14 / Hybrid) & PAS (`GPIO13`):** `RIDE TIME` accumulates on motion or pedaling; **currently supported: 3-wire Hall-effect PAS sensors** (5V → optocoupler `GPIO13`). The ISR runs on **`GPIO_INTR_ANYEDGE`** with a 512-edge ring buffer (200 µs glitch filter), **`/pas`** web oscilloscope (`/api/pas`, `/api/pas.csv`), Telnet `pas [scope|stop|clear|dump]`, and configurable **`FWD`/`REV` direction detection** based on `Duty_H%` asymmetry (thresholds, polarity inversion, and confirmation pulse count configurable in the web portal `/`).
- **Lighting & Indicators:** low/high beam + auto-light (`VEML7700`), turn signals & hazards (`turn_blink_task` on Core 0 — Display sends intent, Lower drives blink phase), brake light (`>150‰ / <100‰` hysteresis), horn (`GPIO8`), WS2812 drivers (`GPIO11/12` on Lower, `GPIO8` on Display, 8×8 matrix stub).
- **IMU BMI160:** accelerometer/gyroscope init and readout on I2C0 (`/api/live` → `imu`).

### Logging, Connectivity, OTA & Android Companion
- **SD Logging (`sd_storage.cpp`):** 1 Hz CSV with rotation, both BME280 sensors, `lux`, and 4 diagnostic columns (`uptime_lwr_s,uptime_disp_s,rst_lwr,rst_disp`). Unified chronological comparator `sd_log_name_cmp()` (dated files on top; undated legacy `log_*.csv` at the bottom and pruned first when `< 16 MB` free). Auto-pauses logging while AP Portal is active.
- **Wi-Fi AP Captive Portal & Wi-Fi STA:** full configuration web form (wheel, poles, battery, speedometer, ENV, TZ/DST, 6×4 modes, tuning, WS2812 RGB, OTA), `/logs`, `/dl` (`.csv` and `.png`), `/pas`, `/screen` (live CAN screenshot `RLE RGB565 → PSRAM → PNG` + virtual buttons and `mock` over CAN at standstill), `/api/snap.png`, `/api/snap/sd`, `/api/sys` (per-core CPU C0/C1, Internal RAM, PSRAM, FreeRTOS task table), `/api/live`, `/api/gps`, `/ota` (Lower + Display over CAN with 5 s ESP-IDF rollback protection).
- **TCP Debug Telnet `:23` (in STA) & USB CLI:** `status` (with CPU Total/C0/C1, Int RAM, PSRAM), `top` (full resource and FreeRTOS task report), `snap [sd]`, `disp <cmd|btn +|-|m|lm>`, `rtc [get|set|sync]`, `gps`, `env`, `pas [scope|stop|clear|dump]`, `log on|off`, `reboot` + instant stream abort on **`Ctrl+C`** (`0x03` / `IAC IP`) and Backspace handling.
- **BLE GATT v4 + Android Companion App (`android/`):** telemetry, settings (including `MODE R`, `Keep STA boot`, `ENV`), 1-tap `RTC sync`, PIN pairing (or hidden **TI DRV5033** Hall confirmation on `GPIO2`: `0.5 s` approve pairing, `3.0 s` toggle BLE), Wi-Fi SD log sync.

---

## 6. Invariants (Do Not Regress)

1. **VESC = `No App`:** Lower over CAN is the sole drive source (otherwise current commands conflict).
2. **Lower Core Affinity:** CAN and 500 Hz drive loop strictly on **Core 1**; Wi-Fi / BLE / I2C / SD strictly on **Core 0**.
3. **NVS Structs (`EbikeSettings`, `EbikeStats`, `DispSettings`):** size-tolerant reads — append new fields **strictly at the end**, never reorder or delete existing fields.
4. **RTC stores UTC:** timezone offset and DST are applied strictly at display time.
5. **Turn Signals:** Display sends intent (`0x203`), Lower blinks (`turn_blink_task`), indicators in `0x104` reflect intent rather than blink phase.
6. **`display/main/lv_conf.h` overrides `sdkconfig`:** keep `LV_MEM_SIZE = 128 KB` synchronized in both files.
7. **GCC `-O3` FreeRTOS Stack:** mark heavy command handlers (such as `telnet_handle_cmd`) with `__attribute__((noinline))` and avoid large buffers on task stacks.

---

## 7. Current Roadmap (Planned Next)

- [x] **PAS direction (`FWD`/`REV`):** configurable direction detection for 3-wire Hall-effect PAS sensors via `Duty_H%` (tunable on `/` with live indicator on `/pas`).
- [ ] **PAS assist v2:** independent PAS assist levels separate from `MODE 1..5`.
- [ ] **Blackbox Mode:** dedicated high-rate SD logs (`20–50 Hz`, `bb_*.csv`) for precise tuning of ramps, currents, and ride mode limits.
- [ ] **`stable` / `dev` Branches & On-Device OTA (Wi-Fi STA):** `Check Update` in Dev Menu with bidirectional channel switching (including `dev → stable` downgrade).
- [ ] **Cruise Control (`Standby / Re-arm`):** speed hold with disengage on throttle/brake touch and re-engage support.
- [ ] **Android Companion App:** UI/UX overhaul, built-in charts, and downloaded ride CSV log viewer.
- [ ] **Telnet `:23` Log Filter:** `log on [TAG]` / verbosity level + optional critical Display event forwarding over CAN.
- [ ] **IMU Horizon Calibration (`BMI160`):** Roll/Pitch calculation, zero-level calibration using phone level in web portal, logging output.
- [ ] **Extended Lighting & WS2812:** external turn/brake/high-beam wiring, dynamic Underglow modes ([UNDERGLOW_SPEC.md](UNDERGLOW_SPEC.md)), and front handlebar strip (`GPIO8`).
- [x] **Localization (i18n, foundation):** added [i18n.md](i18n.md) table and `proto/ebiketerm_proto/ebt_i18n.h` (`EN / UA`); wired into the new `Blackbox rec` screen.
- [ ] **Localization (integration):** migrate remaining `Display` menus and web portal strings to `ebt_i18n.h`.
- [ ] **Portal / Console Security:** optional admin password for web portal and secured access (`SSH` / auth).
- [ ] **`T-Box`, `BMS` & Handlebar Compass Ecosystem:** receiving `0x300..0x410` frames (telematics, anti-EW navigation, `FIND_ME`, alarm, smart BMS) and adding a 9-DOF magnetometer/compass (`GY-BMX160`) to the handlebar I2C bus alongside `VEML7700` + `BME280`.

---

## Tested Controllers (VESC)

| Controller | VESC Firmware Version | `mcconf` Signature | Status |
|---|---|---|---|
| **Flipsky 75100 v2** | **`6.02`** | `0x2E43A161` | ✅ Full support (limits + FW) |
| **Spintend Ubox Single 100V** (`UBOX_SINGLE_100`) | **`6.05`** | `0x3F829CF7` | ✅ Full support (active bike, 21h+ soak test) |
| Other VESC (`6.06`, `7.00`, etc.) | 6.x / 7.x | see `/vesc` | 🟡 Basic CAN ride & telemetry compatible; `COMM_SET_MCCONF` writes blocked (fail-safe). HEX dump available at **`/vesc`** & **`/api/vesc/dump.txt`**. |
