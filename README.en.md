**ENG** | [УКР](README.md)

# ebiketerm — Dual-Board CAN Dashboard & VCU System for VESC-based E-Bikes and E-Scooters

Open-source (**Community Edition**) modular dual-board dashboard, Vehicle Control Unit (VCU), and Android Companion app for electric bicycles and scooters powered by a **VESC** controller over a **500 kbps CAN bus**.

> 🚀 **Want to build and ride quickly?** Start with the step-by-step **[Quick Start Guide](docs/en/QUICK_START.md)** — covering board selection, flashing, VESC setup, Android app pairing, and tuning for an e-bike or e-scooter.

---

## Display UI

<p align="center">
  <img src="docs/images/ui_dashboard.png" alt="Dashboard" width="150" />
  <img src="docs/images/ui_dashboard_full.png" alt="Dashboard (all indicators)" width="150" />
  <img src="docs/images/ui_stats1.png" alt="STATS 1/2" width="150" />
  <img src="docs/images/ui_stats2.png" alt="STATS 2/2" width="150" />
  <img src="docs/images/ui_setup.png" alt="SETUP menu" width="150" />
  <img src="docs/images/ui_calib.png" alt="Throttle/Brake calibration" width="150" />
</p>

---

## Key Features

- **Clean 500 kbps CAN & 500 Hz Drive Loop:** 12-bit synchronous throttle and regenerative electronic brake (`DRIVE_CMD`), asymmetric ride mode limiters (`N`, `1..5`, `R`), Field Weakening, instant brake override, and `auto_thr_fallback` on display link loss.
- **Modular Dual-Board Architecture:** only a slim 5-pin cable (`+5V`, `GND`, `CAN_H`, `CAN_L`, `IGN`) runs up to the handlebar — no bulky wire looms. The open CAN protocol (`0x100..0x20E`) lets you build your own custom display on any MCU and screen technology (OLED, E-Ink, 1602, VFD).
- **Lighting, Signals & Sensors:** headlight (low/high beam + `VEML7700` auto-light), turn signals / hazards (blinking driven by Lower, independent of Display), brake light, horn, addressable WS2812 strips, Dual-ENV (`BME280` on handlebar and in controller box), `BMI160` IMU, `DS3231` RTC (UTC + DST), `GPS`, wheel speed sensor, and PAS with a web oscilloscope (`/pas`).
- **Web Portal, SD Logging & OTA:** built-in Wi-Fi Captive Portal + STA / Telnet `:23` for tuning modes, motor, wheel, and battery without reflashing; 1 Hz CSV logs on MicroSD; over-the-air updates for both Lower and Display (`/ota` + CAN OTA).
- **Android Companion App (`android/`):** live telemetry over BLE GATT v4, settings sync, 1-tap RTC sync, Wi-Fi SD log downloads, and secure PIN pairing (or touchless confirmation via a magnetic Hall sensor on `GPIO2`).

---

## Recommended Quick-Start Boards

| Lower — VCU (`ESP32-S3-N16R8-CAM`) | Display — HMI ([Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm)) |
| :---: | :---: |
| <img src="docs/images/esp32_s3_n16r8_cam.jpg" alt="ESP32-S3-N16R8-CAM" width="380" /> | <img src="docs/images/waveshare_esp32_c6_lcd_147.jpg" alt="Waveshare ESP32-C6-LCD-1.47" width="380" /> |
| **16 MB Flash + 8 MB Octal PSRAM**, built-in **MicroSD** slot (`GPIO 38/39/40`), onboard WS2812 (`GPIO48`), 2× USB-C. The camera is not used — the board works great as an off-the-shelf VCU. | **1.47" IPS ST7789 (172×320)** + LVGL 8.4 ([official Wiki](https://docs.waveshare.com/wiki/ESP32-C6-LCD-1.47)). Compact reference handlebar display (or build your own over open CAN). |

---

## System Architecture

```text
[ Display (ESP32-C6) ] ◄── CAN 500k (11-bit) ──► [ Lower VCU (ESP32-S3) ] ◄── CAN 500k (29-bit) ──► [ VESC ]
  ST7789 172×320 LVGL                              500 Hz drive loop                                  drive / regen
  Throttle/Brake 12-bit ADC                        GPS, RTC DS3231, BME280, BMI160
  VEML7700 + BME280 (I2C)                          PAS, wheel speed, light/brake/turns
  MODE/+/- buttons, IGN_LATCH                      SD CSV logs, BLE GATT v4, Wi-Fi Portal/STA, OTA
```

- **`lower/`** — Lower VCU firmware (**`ESP32-S3-N16R8`**, ESP-IDF 5.5).
- **`display/`** — Reference handlebar HMI firmware (**Waveshare ESP32-C6-LCD-1.47**, ESP-IDF 5.5 + LVGL 8.4).
- **`proto/ebiketerm_proto/`** — Shared header-only component: canonical CAN IDs (`0x001..0x4FF`), pack/unpack helpers, `SETTINGS_WR`, VESC CAN parsers.
- **`edition/ebt_edition/`** — Modular edition layer (Community Edition by default; supports external overlay components via `EBT_OVERLAY_DIR`).
- **`android/`** — **ebiketerm Companion** (Kotlin + Jetpack Compose + Nordic BLE).
- **`3D/`** — 3D enclosure models for Display (`v2`) and GPS module (`NEO-6M`).
- **`tools/`** — Console TUI flasher/monitor (`flash_bike.py`) and icon generator (`gen_brake_turn_icons.py`).
- **`scripts/`** — Local build scripts, versioning, Cyrillic font generator, and secret audit tools.

---

## Documentation

- **[docs/en/QUICK_START.md](docs/en/QUICK_START.md)** — **Step-by-step Quick Start Guide** (hardware, flashing, VESC Tool, Android App pairing, e-bike & e-scooter setup)
- [docs/en/STATUS.md](docs/en/STATUS.md) — Current technical overview of architecture, implemented subsystems, and invariants
- [docs/en/pinout.md](docs/en/pinout.md) — Complete pinout matching schematic rev **1.9** ([Lower](docs/schematic/Main%20PCB%28new%2C%20lower%29.png), [Commutation PCB](docs/schematic/Commutation%20PCB%2BLight%20SW.png), [Display](docs/schematic/C6-LCD-147%20miniterm.png)) and Julet cables
- [docs/en/can_message_catalog.md](docs/en/can_message_catalog.md) — CAN message catalog (`VESC`, `Lower ↔ Display`, reserved `T-Box` and `BMS` ranges)
- [docs/en/CALIBRATION.md](docs/en/CALIBRATION.md) — Step-by-step throttle and electronic brake calibration
- [docs/en/FLASHER_TUI_GUIDE.md](docs/en/FLASHER_TUI_GUIDE.md) — `tools/flash_bike.py` TUI flasher user guide
- [docs/en/UNDERGLOW_SPEC.md](docs/en/UNDERGLOW_SPEC.md) — WS2812 addressable underglow specification

---

## Quick Build (ESP-IDF ≥ 5.5)

```bash
# Activate ESP-IDF environment (set IDF_PATH and source export.sh / export.ps1)

# 1. Lower (ESP32-S3)
cd lower   && idf.py set-target esp32s3 && idf.py build

# 2. Display (ESP32-C6)
cd display && idf.py set-target esp32c6 && idf.py build
```

For already-flashed boards, flash only the app partition (`0x20000`) or update via Wi-Fi/CAN OTA (`/ota`) to preserve NVS (odometer, calibration, VESC binding).

### Tested Controllers (VESC)
CAN `500 kbps`. Configure in VESC Tool:
- **App to Use:** `No App` *(Lower over CAN is the sole drive command source)*
- **VESC ID:** `91` *(or match `VESC_NODE_ID` in `lower/main/config.h`; do not use `100`)*
- **CAN Status Messages:** enable `STATUS 1` (50 Hz), `STATUS 2..5` (5–10 Hz)

| Controller | VESC Firmware | `mcconf` Signature | Status |
|---|---|---|---|
| **Flipsky 75100 v2** | **`6.02`** | `0x2E43A161` | ✅ Full support (limits + FW) |
| **Spintend Ubox Single 100V** (`UBOX_SINGLE_100`) | **`6.05`** | `0x3F829CF7` | ✅ Full support (active daily bike) |
| Other controllers (`6.06` / `7.00`, etc.) | any 6.x / 7.x | see `/vesc` | 🟡 Basic CAN ride & telemetry OK; `COMM_SET_MCCONF`/FW writes safely blocked until profile is added (HEX dump available at **`/vesc`** & **`/api/vesc/dump.txt`**) |

---

## TODO / Roadmap

- [x] **PAS direction (`FWD`/`REV`):** **currently supported: 3-wire Hall-effect PAS sensors** with configurable `Duty_H%` direction detection (tunable on `/`, live test on `/pas`).
- [ ] **PAS assist v2:** full PAS assist algorithm with independent levels.
- [ ] **Blackbox logs:** high-frequency SD logs (`20–50 Hz`, `bb_*.csv`) for precise ramp and limit tuning.
- [ ] **On-device OTA (Wi-Fi STA):** check and update firmware directly from the display menu (`stable` ↔ `dev`).
- [ ] **Cruise Control (`Standby / Re-arm`):** speed hold with safe disengage on throttle/brake input.
- [ ] **Android Companion App:** UI/UX refresh, built-in charts, and ride CSV log viewer.
- [ ] **IMU Horizon Calibration (`BMI160`):** Roll/Pitch in telemetry and logs.
- [ ] **Lighting & Underglow:** dynamic WS2812 effects ([UNDERGLOW_SPEC.md](docs/en/UNDERGLOW_SPEC.md)) and front handlebar strip (`GPIO8`).
- [ ] **Security & Localization:** optional admin password for web portal / SSH, centralized i18n table (`EN`/`UA`).
- [ ] **`T-Box`, `BMS` & Compass Ecosystem:** support for `0x300..0x410` frames and 9-DOF magnetometer (`GY-BMX160`) on the handlebar I2C bus.

---

## Branches
- **`stable`** — tested stable releases.
- **`dev`** — active development and new features.

## License
- **Software & Firmware:** [GNU General Public License v3.0](LICENSE) (GPL-3.0)
- **Hardware, Schematics & PCBs:** [CERN Open Hardware Licence Version 2 - Strongly Reciprocal](https://cern-ohl.web.cern.ch/) (CERN-OHL-S v2)
- **Contributing:** see [CONTRIBUTING.md](CONTRIBUTING.md)
