**ENG** | [УКР](../can_message_catalog.md)

# CAN Message Catalog — E-Bike / E-Scooter (Dual-Board Architecture)

**Version:** 1.0 · **Target VESC Firmware:** 6.02 · **Updated:** 2026-12

---

## 0. Conventions & Bus

| Parameter | Value | Notes |
|---|---|---|
| Bitrate | **500 kbps** (must match VESC) | VESC Tool → App → General → CAN. Must match across VESC, Lower, and Screen. |
| Termination | 120 Ω at two physical ends | Desolder extra 120 Ω resistors on intermediate blue SN65HVD230 modules. |
| Byte Order | **Big-endian (MSB first)** | Same as VESC (`buffer_append_int*`). Used for custom frames as well. |
| VESC Traffic IDs | **29-bit extended** | Defined by VESC protocol. |
| Custom Traffic IDs | **11-bit standard** | Freely allocated in 0x000–0x7FF. Collision-free with VESC by design. |

**Nodes:**
- **VESC** (FW 6.02+, `App to Use = No App`) — `VESC_ID = N` (auto-scanned or set in VESC Tool → App → General). Drive/regen executor and source of `STATUS` telemetry.
- **LOWER** — **`ESP32-S3-N16R8`**, near VESC. CAN on GPIO17(TX)/18(RX) *(HW 1.1: 18/17)*. Sole VESC master: 500 Hz drive loop, sensors, logs, lighting, Wi-Fi/BLE gateway.
- **SCREEN** — reference: **[Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm)** (CAN on GPIO18(TX)/19(RX)), or any custom HMI display (VFD, 1602, OLED, etc.). UI rendering, buttons, local ADC, and handlebar sensors.

**Principle:** motor control lives in VESC; LOWER sends high-level drive intent and consumes telemetry; SCREEN is never in the critical motor-control path.

---

## 1. Standard VESC Frames (Extended ID) — Consumed

ID formula: **`ext_id = (CMD << 8) | VESC_ID`**. All fields are big-endian, signed where applicable.
Configured in VESC Tool (App → General → "CAN status message mode" + rate). **Enable at least STATUS and STATUS_6.**

| Frame | CMD | Fields (bytes) | Scale | Provides |
|---|---|---|---|---|
| STATUS    | 9  | ERPM `i32`(0-3), Current `i16`(4-5), Duty `i16`(6-7) | I:×10⁻¹ A, D:×10⁻³ | RPM, motor current, duty cycle |
| STATUS_2  | 14 | Ah `i32`(0-3), Ah_charged `i32`(4-7) | ×10⁻⁴ | consumed / regen Ah |
| STATUS_3  | 15 | Wh `i32`(0-3), Wh_charged `i32`(4-7) | ×10⁻⁴ | consumed / regen Wh |
| STATUS_4  | 16 | T_fet `i16`(0-1), T_mot `i16`(2-3), I_in `i16`(4-5), PID_pos `i16`(6-7) | T:×10⁻¹ °C, I:×10⁻¹ A, pos:×(1/50) | FET/motor temps, battery current |
| STATUS_5  | 27 | Tacho `i32`(0-3), V_in `i16`(4-5), reserved(6-7) | V:×10⁻¹ V | pack voltage, tachometer |
| STATUS_6  | 28 | ADC1 `i16`(0-1), ADC2 `i16`(2-3), ADC3 `i16`(4-5), PPM `i16`(6-7) | ×10⁻³ *(verify)* | **throttle, brake, PAS-over-PPM** |

> **STATUS_6 = key.** ADC1=throttle, ADC2=brake, PPM=PAS demand. This eliminates the need for parallel throttle/brake taps + optocouplers for telemetry and brake-light detection. Set STATUS_6 rate to 20–50 Hz for snappy brake-light response.
> **Verify in 6.02:** exact float16 scaling for ADC/PPM in `datatypes.h` / `comm_can.c` (scaled `int16`, likely 1e3).

**Multi-motor:** each VESC carries its own `VESC_ID` in the low byte — frames are demultiplexed by ID and aggregated on LOWER.

### 1b. VESC Command Frames (Extended) — Not Sent by Default
When VESC handles local drive control directly, these are unused; listed for completeness / torque-vectoring:
`SET_DUTY=0` (×10⁵), `SET_CURRENT=1` (×10³ mA), `SET_CURRENT_BRAKE=2` (×10³), `SET_RPM=3`, `SET_CURRENT_REL=10` (×10⁵).
Any such control must rely on **VESC CAN timeout** (motor cfg) plus a local ramp.

---

## 2. Custom: LOWER ↔ VESC (LispBM) — Standard ID

LispBM captures these via `event-can-sid` and replies with telemetry via `can-send-sid`.
*(Alternative: `PROCESS_SHORT_BUFFER`(CMD 8) → `COMM_CUSTOM_APP_DATA`(36) → `event-data-rx`. Raw SID is simpler and lighter.)*

| ID | Direction | Period | Fields |
|---|---|---|---|
| **0x010** PAS_CMD | LOWER→Lisp | on-change + 1 Hz keepalive | B0 flags (b0 pas_en, b1 walk), B1 assist_level `u8`, B2 mode `u8`, B3-4 max_speed `i16` ×10⁻¹ km/h (0=no cutoff) |
| **0x011** PAS_CFG | LOWER→Lisp | on-change | B0 ramp_up, B1 ramp_down, B2-3 I_limit `i16` ×10⁻¹ A, B4-5 curve_param `i16` |
| **0x012** VEH_STATE | LOWER→Lisp | 10 Hz | B0-1 speed `i16` ×10⁻¹ km/h (from Lower's dedicated Hall sensor — for PAS cutoff), B2 flags |
| **0x040** PAS_TELE | Lisp→LOWER | 10 Hz | B0-1 cadence `i16` ×10⁻¹ rpm, B2 direction `u8`, B3 assist flags+level, B4-5 I_applied `i16` ×10⁻¹ A |

> **LispBM Watchdog:** no `PAS_CMD` for > 2 s → PAS off (safe default).
> PAS_TELE is only needed if raw cadence/direction is desired; basic demand is already visible as PPM in STATUS_6.

---

## 3. Custom: LOWER ↔ SCREEN — Standard ID (Dashboard Protocol)

### 3a. LOWER → SCREEN (Telemetry & Commands)

| ID | Period | Fields |
|---|---|---|
| **0x100** DASH_PRIMARY | 10–20 Hz | B0-1 speed `i16` ×10⁻¹ km/h, B2-3 I_motor `i16` ×10⁻¹ A, B4-5 power `i16` W (signed: −=regen), B6 ride_mode `u8`, B7 flags (b0 running) |
| **0x101** DASH_BATTERY | 2–5 Hz | B0-1 voltage `i16` ×10⁻² V, B2 soc `u8` %, B3-4 I_in `i16` ×10⁻¹ A, B5-6 wh_used `u16` Wh, B7 flags |
| **0x102** DASH_TEMPS | 1–2 Hz | B0-1 T_fet `i16` ×10⁻¹, B2-3 T_mot `i16` ×10⁻¹, B4-5 T_amb `i16` ×10⁻¹ °C, B6 humidity `u8` %, B7 flags |
| **0x103** DASH_TRIP | 1 Hz | B0-3 odometer `u32` m, B4-5 trip `u16` ×10 m, B6-7 trip_time `u16` min |
| **0x104** DASH_INDIC | on-change + 10 Hz | B0 flags (b0 turnL, b1 turnR, b2 head, b3 high, b4 brake, b5 horn, b6 pas_active, b7 fweak), B1 pas_level `u8`, B2 fault_code `u8`, B3 link_flags (b0 vesc_ok, b1 portal_on, b2 rev_en, b3 wifi_sta_on, b4 wifi_sta_ip, b5 bt_btn, b6 wifi_sta_keep, b7 vesc_bt_on), B4 `bb_active` (0/1), B5-6 `bb_rem_s` `u16` LE (0..600 s), B7 reserved |
| **0x105** DASH_TIME | 1 Hz | B0-6 `hour, min, sec, date, month, year, dow` (local time with TZ/DST applied), B7 `gps_flags` (b0..1=`gps_state`: 0=NA, 1=NO_FIX, 2=OK; b2..7=`sats` 0..63) |
| **0x106** DASH_MOTOR | 20 Hz | B0-3 erpm `i32`, B4-5 duty `i16` ×10⁻³, B6 flags |
| **0x107** LOWER_VER | on-connect | B0-1 build_num `u16`, B2-3 year `u16`, B4-7 month/day/hour/min |
| **0x108** DASH_ENV | 1 Hz | B0-1 `t_amb` `i16` ×10⁻¹ °C, B2-3 `press_int` `u16` hPa, B4 `humidity` `u8` %, B5 `flags` (b0=`VALID`, b1..2=`ACTIVE_SRC`: 0=NA, 1=Disp `[D]`, 2=Lower `[L]`, 3=Mean `[M]`), B6 `press_dec` `u8` (0..9 tenths of hPa) |
| **0x109** CALIB_TELE | 20 Hz | B0-1 `thr_raw`, B2-3 `brk_raw`, B4-5 `thr_pm`, B6-7 `brk_pm` |
| **0x10A** PULSE_TELE | 10 Hz | B0-1 `wheel_pulses`, B2-3 `pas_pulses`, B4-5 `pas_cadence_x10`, B6 `pas_active`, B7 `pas_magnets` |
| **0x10B** WIFI_IP | 1 Hz (when STA active) | B0..3 `ip[0..3]` (IPv4 on home Wi-Fi network), B4 `flags` (b0=`STA_ON`, b1=`IP_VALID`), B5 `rssi_abs` `u8`, B6..7 reserved |
| **0x10E** LOWER_HB | 5–10 Hz | B0 counter `u8`, B1-2 uptime `u16` s, B3 state `u8`, B4 flags (b0 vesc_ok), B5 fw_ver `u8`, B6 proto_ver `u8` |
| **0x1E0..0x1E1** OTA_CMD / DATA | on-demand | Display CAN OTA (`start/commit/end/abort` commands + 7 B chunks, 224 B blocks with CRC16) |
| **0x1E2** SNAP_CMD | on-demand (stationary) | CAN screenshot (`1=START`, `2=ACK`, `3=NACK`, `4=ABORT`) and remote display control (`5=REMOTE_BTN`, `6=REMOTE_CMD` 6 B ASCII chunks) |

### 3b. SCREEN → LOWER (Inputs / Commands / Handlebar Sensors)

| ID | Period | Fields |
|---|---|---|
| **0x200** BTN_EVENT | on-event (legacy) | B0 button_id `u8`, B1 event `u8` (1 press, 2 release, 3 short, 4 long, 5 repeat), B2 counter `u8` |
| **0x201** USER_CMD | on-event | B0 cmd_id `u8` (set_mode/light_toggle/turnL/turnR/horn/fweak_toggle/poweroff…), B1 arg `u8`, B2 counter `u8` |
| **0x202** DRIVE_CMD | 500 Hz | B0-1 `throttle_12b` (0..4095), B2-3 `brake_12b` (0..4095), B4 `counter`, B5 `flags`, B6-7 reserved |
| **0x203** SETTINGS_WR | on-change | B0 key `u8` (1..27; see `ebt_can_msgs.h`, including `22=EBT_SET_ENV_SRC`, `23=EBT_SET_WIFI_STA`, `24=EBT_SET_RTC_EPOCH`, `25=EBT_SET_WIFI_STA_KEEP`, `26=EBT_SET_REVERSE_EN`, `27=EBT_SET_BLACKBOX_REC`), B1-4 value `u32` (LOWER saves to NVS and syncs with BLE) |
| **0x205** DISP_SENSORS | 1 Hz | B0-3 `lux_x10` `u32` (VEML7700), B4-5 `raw_als` `u16`, B6-7 `raw_white` `u16` |
| **0x206** DISP_ENV | 1 Hz | `ebt_dash_env_t` format (same as `0x108`): Display local BME280/BMP280 → LOWER (`flags` b0=`VALID`; 0 → `NA`) |
| **0x207** SCREEN_VER | on-connect | B0-1 build_num `u16`, B2-3 year `u16`, B4-7 month/day/hour/min |
| **0x20E** SCREEN_HB | 5 Hz | B0 counter `u8`, B1-2 uptime_lo `u16` s, B3 state `u8`, B4 brightness `u8` (%), B5 reset_reason `u8` (`esp_reset_reason_t`), B6-7 uptime_hi `u16` (combined 32-bit uptime s) |
| **0x2E0** OTA_ACK | on-demand | Display CAN OTA acknowledgments (`ready/block_ok/block_nack/complete/error`) |
| **0x2E1** SNAP_META | on-demand | CAN screenshot metadata: `1=BEGIN` (`w`, `h`, `fmt=1 RLE_RGB565`), `2=BLOCK_COMMIT` (`block_idx`, `block_len`, `crc16`), `3=END` (`total_rle_bytes`, `total_blocks`), `4=ERR` |
| **0x2E2** SNAP_DATA | on-demand | RLE screenshot stream: B0 `seq` (`0..31`), B1-7 `7 B` payload (224 B blocks) |

---

## 4. Standard ID Map (0x000–0x7FF)

Lower ID = higher bus arbitration priority.

| Range | Purpose |
|---|---|
| 0x000–0x00F | Emergency / highest priority (e.g. 0x001 EMERGENCY, B0=reason — *advisory*, actual cutoff handled by VESC) |
| 0x010–0x03F | LOWER → VESC(LispBM): control / PAS commands |
| 0x040–0x06F | VESC(LispBM) → LOWER: custom telemetry |
| 0x100–0x1FF | LOWER → SCREEN: dashboard telemetry |
| 0x200–0x2FF | SCREEN → LOWER: user input / commands |
| 0x300–0x37F | T-BOX → LOWER/BUS: navigation (`0x300`/`0x301`, anti-EW), commands (`0x302` FIND_ME/ALARM/LOCK), MDM policies (`0x303`), HB (`0x30E`), OTA (`0x3E0`/`0x3E1`) |
| 0x380–0x3FF | LOWER → T-BOX: events (`0x380` SOS/fault/alarm), policy ACK (`0x381`), OTA ACK (`0x3E2`) |
| 0x400–0x4FF | BMS / AUX: smart battery (`0x400`/`0x401`), servo/rack (`0x410`) *(NyaSC speaks standard VESC Extended CAN)* |
| 0x700–0x7FF | Debug / diagnostics |

---

## 5. Heartbeat & Link-Loss Behavior

- **SCREEN loses LOWER** (no `0x10E` for > 500 ms): show error, **stop sending commands**, lock mode/settings changes.
- **LOWER loses SCREEN** (no `0x20E` for > 500 ms): hold **last ride mode**. Cold boot without screen → safe default (minimum / no assist).
- **LOWER loses VESC** (no STATUS for > 300 ms): `vesc_link_ok=0`, fault indicator, PAS off (drop `PAS_CMD` / set `pas_en=0`). Backstop: VESC's own CAN timeout.

---

## 6. Implementation Status & Notes

1. **STATUS_6 / Analog Input:** scale 1000.0f (scaled int16). Primary throttle/brake control uses synchronous 12-bit `0x202 DRIVE_CMD` (500 Hz) from Display or direct local ADC on Lower (`main` mode).
2. **VESC_ID:** auto-scanning and NVS storage of VESC node ID are implemented (`vesc_id.cpp`), default ID 1.
3. **VESC STATUS frames:** enabled STATUS (ERPM, current, duty — 50 Hz), STATUS_4 (temps, input current — 10 Hz), STATUS_5 (voltage — 10 Hz).
4. **Drive-loop architecture:** drive control and limiters live on LOWER (ESP32-S3 as bus master); custom LispBM on the VESC side is not a blocker.
5. **Fault codes:** fault mapping in `0x104` is implemented (`E05: FET HOT`, `E06: MOT HOT`, `E100: NO VESC`, etc.) with text descriptions on STATS and warning icon on Dashboard.
6. **Canonical enums:** `ebt_ride_mode_t`, `ebt_btn_event_t`, `ebt_btn_id_t`, `ebt_user_cmd_t`, and `SETTINGS key` are defined canonically in `proto/ebiketerm_proto/`.
7. **Frame counters:** `counter` fields are present across all command/heartbeat structs (`0x200`, `0x201`, `0x202`, `0x10E`, `0x20E`).
