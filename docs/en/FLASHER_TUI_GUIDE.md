**ENG** | [УКР](../FLASHER_TUI_GUIDE.md)

# User Guide: TUI Flasher (`flash_bike.py`)

**`tools/flash_bike.py`** is a developer and operator console tool for **ebiketerm**. It provides automatic board discovery, USB flashing, real-time UART log monitoring, and CLI command control inside a dual-pane TUI (Terminal User Interface).

---

## 1. Launch & Modes

The script runs both locally (Linux, macOS, WSL, Windows) and inside a Docker container over SSH.

### Common Commands:
```bash
# Dual-pane split TUI (LOWER on top, DISPLAY on bottom):
python3 tools/flash_bike.py --split

# Auto-flash whenever new builds appear:
python3 tools/flash_bike.py --split --auto-flash

# One-shot flash of both boards with the latest GitHub release:
python3 tools/flash_bike.py --target all

# Flash only the Lower board:
python3 tools/flash_bike.py --target lower
```

---

## 2. Split-Screen TUI Layout

```text
┌─ [1] LOWER: ESP32-S3 (/dev/ttyACM1) [b67_20261018_1235 | HW:V0.5b] ▶ ACTIVE ────┐
│ 13:00:13 Connected /dev/ttyACM1 (115200 baud) (no reboot)                       │
│ 13:00:13 EBIKETERM_VERSION target=lower build_tag=b67_20261018_1235             │
│ 13:00:15 [LIGHT] Headlight: ON                                                  │
└─────────────────────────────────────────────────────────────────────────────────┘
┌─ [2] DISPLAY: ESP32-C6 (/dev/ttyACM0) [b40_20261018_1236 | HW:V1.1] ────────────┐
│ 13:00:13 Connected /dev/ttyACM0 (115200 baud) (no reboot)                       │
│ 13:00:13 EBIKETERM_VERSION target=display build_tag=b40_20261018_1236           │
└─────────────────────────────────────────────────────────────────────────────────┘
 [Script: 3c9bf55 (OK)] Active: LOWER | Auto-FW: ON ⚠️ | Auto-Script: ON 🔄
 [LOWER] > 
```

### Screen Anatomy:
* **Top pane:** **LOWER** (ESP32-S3) log output. Its border highlights when active.
* **Bottom pane:** **DISPLAY** (ESP32-C6) log output.
* **Pane title bar:** shows the serial port, detected firmware build tag (`b67`), hardware revision (`HW:V0.5b`), and chip MAC address.
* **Status bar (bottom):** current script git commit hash, firmware auto-flash state (`Auto-FW`), script auto-update state (`Auto-Script`), and active input target.
* **Input line:** command prompt for sending CLI commands to the selected board or controlling the TUI itself.

---

## 3. Hotkeys

| Key | Action |
|---|---|
| **`Tab`** | Instantly switch active input pane (`LOWER` ↔ `DISPLAY`) |
| **`Ctrl + Z`** | Pause / resume auto-flash (even during countdown) |
| **`Ctrl + U`** | Immediately self-update the script from GitHub (`git fetch` + `reset --hard`) |
| **`Ctrl + R`** | Toggle reset mode: soft attach without reboot ↔ DTR auto-reset |
| **`PageUp / PageDown`** | Fast scroll active log pane (5 lines per step) |
| **`Up / Down`** | Line-by-line scroll in active log pane |
| **`End`** | Jump straight to the newest log lines at the bottom |
| **`Ctrl + C`** | Safe exit, closing serial ports and saving logs |

---

## 4. Special TUI Commands (prefixed with `!`)

Entered in the bottom input prompt:

* **`!help`** or **`!?`** — print the full TUI and board command cheat sheet into the log pane.
* **`!auto`** — toggle automatic flashing of new firmware releases from GitHub. Persisted in `~/.cache/ebiketerm_flasher/flasher_config.json`.
* **`!autoscript`** — toggle background script self-updating via Git every 25 seconds.
* **`!flash`** — manually flash both boards with the latest GitHub release.
  * `!flash lower` — flash only Lower.
  * `!flash display` — flash only Display.
  * `!flash force` — force reflash even if the version already matches.
* **`!update`** — force-update the repository and script from the current branch (`stable` / `dev`) and restart.
* **`!reset [on|off]`** — enable/disable hardware DTR/RTS reset on UART connect.
* **`!tz [+3|auto]`** — configure timezone offset for log timestamps (default: Kyiv UTC+3 / UTC+2).
* **`!probe`** — rescan USB serial ports and detect connected ESP32 chip types.
* **`!clear`** — clear the active pane's log buffer.
* **`!quit`** or **`!exit`** — quit the program.

---

## 5. Useful LOWER Board CLI Commands (in the LOWER Pane)

When **`[LOWER]`** is active, input is sent straight to the ESP32-S3 console:

* **`status`** — full report on battery, VESC, Display (`uptime`, `reset_reason`), CPU (`Total/C0/C1`), Internal RAM / PSRAM, sensors (`ENV`, `Lux`, `GPS`, `RTC`), SD card, and CAN errors.
* **`top`** — detailed per-core CPU (`Core 0 / Core 1`), memory (`Internal SRAM`, `PSRAM`), and FreeRTOS task stack headroom report.
* **`snap [sd]`** — capture a PNG display screenshot over CAN (`sd` saves the PNG to MicroSD; live view and downloads are also available at `/screen`).
* **`disp <btn +|-|m|lm|l+|l- | mock ...>`** — remote button presses or display mock commands over CAN (stationary only).
* **`rtc [get|set|sync]`** — view/set DS3231 UTC time or manually sync from GPS.
* **`env` / `gps` / `pas`** — diagnostics for BME280/VEML7700, NMEA GPS, and PAS sensor.
* **`calib`** — read/write throttle and brake ADC calibration from console.
* **`vesc bind`** — auto-scan and store the VESC CAN node ID.
* **`reverse <on|off>`** — enable or lock reverse mode (Mode R).
* **`light <on|off>`** — toggle the headlight from console.
* **`stream <on|off>`** — start or stop 10 Hz VESC telemetry streaming.
* **`stats`** — print trip statistics, odometer, and energy counters.
* **`version`** — print build tag, edition (`[CE]`), compile date, and ESP-IDF version.
* **`help`** — full list of Lower console commands.

> [!TIP]
> **Wireless debugging (Wi-Fi STA):** when `Wi-Fi STA` is enabled on the bike (via Dev Menu), the same diagnostic commands (`status`, `top`, `snap [sd]`, `disp`, `rtc`, `gps`, `env`, `pas [scope|stop|clear|dump]`, `log on|off` with **`Ctrl+C`** stop) are available over the network via **Telnet (port `23`)**, live screen & system metrics at `/screen` and `/api/sys`, and firmware updates for both Lower and Display via **`/ota`** with no USB cable.

---

## 6. Configuration Persistence

The TUI configuration file is stored at:
```text
~/.cache/ebiketerm_flasher/flasher_config.json
```
It automatically persists:
* `auto_flash` (firmware auto-flash toggle)
* `auto_update_script` (script auto-update toggle)
* `reset_on_connect` (DTR auto-reset toggle)
* `tz_offset_hours` (timezone offset)
* `last_ports.json` (last known serial-port-to-chip mappings for instant reconnect after reboot)
