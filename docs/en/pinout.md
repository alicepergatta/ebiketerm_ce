**ENG** | [УКР](../pinout.md)

# ebiketerm — Pinout Reference

Source: hardware schematics and firmware configuration:
- **Lower (VCU / sensors):** matching [schematic](../schematic/Main%20PCB%28new%2C%20lower%29.png) rev **1.9** (`Lower:ESP32, sensors`, `ESP32-S3-N16R8`)
- **Lower (commutation PCB / power distribution):** matching [schematic](../schematic/Commutation%20PCB%2BLight%20SW.png) rev **1.9** (`Lower:Commutation, coupling, power distribution`)
- **Display (handlebar HMI):** matching [schematic](../schematic/C6-LCD-147%20miniterm.png) rev **1.9** (`Display:PCB+Waveshare C6LCD147`, [Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm))

Both boards share a **500 kbps CAN bus** (each via its own SN65HVD230 transceiver).
VESC on the same bus uses 29-bit extended IDs; ebiketerm frames use 11-bit standard IDs.

---

## 1. LOWER — `ESP32-S3-N16R8` (matching [schematic](../schematic/Main%20PCB%28new%2C%20lower%29.png) rev 1.9)

Unified signal names aligned with [schematic](../schematic/Main%20PCB%28new%2C%20lower%29.png) rev 1.9:

| Subsystem | Schematic Signal | Code Name (Current) | Legacy Name | GPIO | Notes / Function |
|---|---|---|---|---|---|
| Power | `IGN_EN_LWR` | `IGN_EN_LWR` | `PIN_IGNITION` | **5** | Power self-latch: drives optocoupler U3 (EL357B) → P-MOSFET Q2 (`DC5V_EN` + `VESC_IGN`) |
| Speed Input | `SSENS_IO14` | `PIN_SPD_SENS` | `PIN_SPEED_SENSOR` | **14** | Wheel Hall speed sensor, opto-isolated via U8 (EL357B, `SPD_SENS` input) |
| PAS Input | `PAS_IO13` | `PIN_PAS_SENS` | `PIN_PAS` | **13** | Pedal Assist Sensor (PAS), opto-isolated via U2 (EL357B, `PAS_SENS` input) |
| Lighting | `PIN_HEADLOW` | `PIN_HEADLOW` | `PIN_HEAD_LOW` / `PIN_HEADLIGHT` | **7** | Headlight low beam (optocoupler U1 → P-MOSFET Q1) |
| Lighting | `PIN_HEADHIGH` | `PIN_HEADHIGH` | `PIN_HEAD_HIGH` | **6** | Headlight high beam |
| Lighting | `PIN_TURN_L` | `PIN_TURN_L` | `PIN_TURN_L` | **41** | Left turn signal |
| Lighting | `PIN_TURN_R` | `PIN_TURN_R` | `PIN_TURN_R` | **42** | Right turn signal |
| Lighting | `PIN_STOP` | `PIN_STOP` | `PIN_STOP` | **47** | Brake light |
| Horn | `HORN` | `PIN_HORN` | — | **8** | Horn / acoustic signal (CN1 Pin 8, active-high) |
| Board Indicator | `WSLED` | `PIN_BOARD_RGB_LED` | — | **48** | Onboard addressable WS2812 LED on ESP32-S3 board (BLE status indicator) |
| LED Strip | `WLED1` | `PIN_WLED1` | `PIN_STRIP1` | **11** | Addressable WS2812 strip (RMT 1) |
| LED Strip | `WLED2` | `PIN_WLED2` | `PIN_STRIP2` | **12** | Addressable WS2812 strip (RMT 2) |
| BT Control | `LOWER_BT_EN` | `PIN_LOWER_BT_EN` | — | **2** | Button or **TI DRV5033** Hall sensor (pulls to GND): `0.5 s` approves BLE pairing, `3.0 s` toggles BLE ON/OFF |
| Control | `PIN_BT_EN` / `VESC_BT_EN` | `PIN_VESC_BT_EN` | `PIN_BT_KILL` | **21** | Enable/disable VESC BT module power (1 = Enabled) |
| **Fallback ADC** | `PIN_SPARE1` | `PIN_SPARE1` | `PIN_SPARE1` | **1** | **ADC1_CH0** — fallback THROTTLE input on CN4 (+3.3V Hall) |
| **Fallback ADC** | `PIN_SPARE2` | `PIN_SPARE2` | `PIN_SPARE2` | **4** | **ADC1_CH3** — fallback BRAKE input on CN4 (+3.3V Hall) |
| GPS (UART1) | `GPS_RX` | `GPS_UART_RX` | `GPS_UART_RX` | **9** | S3 ← GPS TX (CN8 Pin 4) |
| GPS (UART1) | `GPS_TX` | `GPS_UART_TX` | `GPS_UART_TX` | **10** | S3 → GPS RX (config, CN8 Pin 3) |
| CAN (TWAI) | `LOWER_CAN_TX` | `LOWER_CAN_TX` | `LOWER_CAN_TX` | **17** | TWAI TX → SN65HVD230 (Pin 1 D) *(optimized for CNC routing)* |
| CAN (TWAI) | `LOWER_CAN_RX` | `LOWER_CAN_RX` | `LOWER_CAN_RX` | **18** | TWAI RX ← SN65HVD230 (Pin 4 R) *(optimized for CNC routing)* |
| I2C0 | `I2C0_SDA` | `I2C0_SDA` | `RTC_SDA` | **15** | I2C0 bus: DS3231 RTC, BMI160 IMU, BME280 (jumper J1) |
| I2C0 | `I2C0_SCL` | `I2C0_SCL` | `RTC_SCL` | **16** | I2C0 bus: DS3231 RTC, BMI160 IMU, BME280 (jumper J2) |

> [!NOTE]
> **Single-layer CNC-milled Lower PCB notes:**
> Three wire jumpers are used for single-layer routing: `SDA`, `SCL`, and `+3.3V` (powering SN65HVD230 / sensors). CAN pins are routed for clean layout: TX=17, RX=18.

CAN constants: `VESC_NODE_ID = 91`, `VESC_OWN_CAN_ID = 100`, `LOWER_CAN_BITRATE_KBPS = 500`.

---

## 2. DISPLAY — ESP32-C6 (matching [schematic](../schematic/C6-LCD-147%20miniterm.png) rev 1.9 / [Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm))
*(Reference HMI implementation: conflict-free I2C, bus power + `IGN_LATCH` self-hold. Thanks to the open CAN protocol, you can attach any custom display — VFD, 1602, OLED, etc.)*

| Subsystem | Signal | GPIO | Notes |
|---|---|---|---|
| LCD ST7789 (SPI) | `DISP_LCD_MOSI` | 6 | 172×320 |
| LCD | `DISP_LCD_SCLK` | 7 | |
| LCD | `DISP_LCD_CS` | 14 | |
| LCD | `DISP_LCD_DC` | 15 | |
| LCD | `DISP_LCD_RST` | 21 | |
| LCD | `DISP_LCD_BL` | 22 | backlight |
| RGB LED | `DISP_RGB_LED` | 8 | WS2812 |
| I2C SCL | `DISP_I2C_SCL` | **4** | for VEML7700 / BME280 sensors |
| I2C SDA | `DISP_I2C_SDA` | **5** | for VEML7700 / BME280 sensors |
| CAN (TWAI) | `DISP_CAN_TX` | 18 | → SN65HVD230 |
| CAN (TWAI) | `DISP_CAN_RX` | 19 | ← SN65HVD230 |
| Button | `DISP_BTN_MODE` | 0 | pull-up (SW4) |
| Button | `DISP_BTN_PLUS` | 20 | pull-up (SW3) |
| Button | `DISP_BTN_MINUS` | 23 | pull-up (SW2) |
| Power Self-Latch (IGN) | `DISP_IGN_LATCH` (`DISP_PWR_HOLD`) | **1** | Drives optocoupler U14 (EL357B), pulling `IGN_EN_DISP` to GND (equivalent to holding the Power button). Keeps the 5V rail alive during Lower flashing / reboots |
| Throttle (ADC) | `DISP_THROTTLE_ADC_CH` | 3 | ADC_CHANNEL_3 (Hall sensor power: +3.3V) |
| Brake (ADC) | `DISP_BRAKE_ADC_CH` | 2 | ADC_CHANNEL_2 (Hall sensor power: +3.3V) |

---

## 3. COMMUTATION PCB (matching [schematic](../schematic/Commutation%20PCB%2BLight%20SW.png) rev 1.9)

The commutation board joins Display, sensor, and peripheral harnesses using JST XH (2.54 mm) headers of varying pin counts.

### CN6 (commutation PCB) / CN3 (display) — Bus Cable (JST XH 7-pin)
Connects handlebar/display to the commutation PCB:
- **1:** `+5V` — display power
- **2:** `IGN_EN_DISP` — DC-DC power-on button line & self-latch optocoupler (`IGN_LATCH` from Display GPIO1)
- **3:** `GND` — ground
- **4:** `CAN_H` — CAN High
- **5:** `CAN_L` — CAN Low
- **6:** *(NC / spare)*
- **7:** `GND` — ground

### CN5 — Main Lower Interface (JST XH 10-pin)
- **1:** `+5V`
- **2:** `IGN_EN_LWR` (power self-hold line)
- **3:** `CAN_H`
- **4:** `CAN_L`
- **5:** `GND`
- **6:** `PIN_HEADLOW`
- **7:** `SPD_SENS` (speed sensor optocoupler U8 input)
- **8:** `HALL_5V` (+5V supply for Hall sensors)
- **9:** `PAS_SENS` (PAS sensor optocoupler U2 input)
- **10:** `GND`

### CN1 — Lower AUX Interface (JST XH 9-pin, S9B-XH)
- **1:** `PIN_BT_EN` (VESC BT power control)
- **2:** `PIN_HEADHIGH`
- **3:** `PIN_STOP`
- **4:** `PIN_TURN_R`
- **5:** `PIN_TURN_L`
- **6:** `WLED1`
- **7:** `WLED2`
- **8:** `PIN_HORN`
- **9:** `GND`

### CN4 — Fallback ADC Interface (JST XH 4-pin)
- **1:** `+3V3`
- **2:** `PIN_SPARE1` (Throttle)
- **3:** `PIN_SPARE2` (Brake)
- **4:** `GND`

---

## 4. Throttle / Brake Source (`SETUP` → `Thr/Brk source`)

| Value | Display | Lower | Status |
|---|---|---|---|
| `display` (0) | Reads local ADC (throttle GPIO3 / brake GPIO2), sends 12-bit `0x202 DRIVE_CMD` over CAN (500 Hz) | Uses values from CAN | Primary operating mode |
| `main` (1) | Sends nothing | Reads local ADC via CN4 (throttle GPIO1 / brake GPIO4) | Fallback mode |
| `off` (2) | Sends nothing | Drive disabled (debug/lockout) | Supported mode |

---

## 5. Julet Cable Pinouts (Pigtail Connectors)

### Julet 3-pin (Yellow Connector — Throttle / Hall Sensor)

![Julet 3-pin](../images/julet_3pin.svg)

| Pin # | Wire Color | Signal / Hall Pin | Purpose |
|:---:|---|---|---|
| **1** | **Red** | **SIGNAL** (Hall Out) | Analog Hall sensor output (0.8–4.2 V) |
| **2** | **Blue** | **GND** | Common ground |
| **3** | **Black** | **+3.3V / +5V (VCC)** | Sensor supply (+3.3V currently) |

```
          FEMALE (socket / holes)                     MALE (plug / pins)
             ┌───[KEY]────┐                             ┌───[KEY]────┐
             │     ▲      │                             │     ▲      │
       (1)   │            │   (3)                 (3)   │            │   (1)
       RED   │  ○      ○  │  BLACK               BLACK  │  ●      ●  │   RED
    [SIGNAL] │            │  [VCC]               [VCC]  │            │ [SIGNAL]
             │     ○      │                             │     ●      │
             │    (2)     │                             │    (2)     │
             │    BLUE    │                             │    BLUE    │
             └────────────┘                             └────────────┘
                 [GND]                                      [GND]
```

---

### Julet 5-pin (Green Connector — LOWER ↔ DISPLAY Interface Cable)

![Julet 5-pin](../images/julet_5pin.svg)

| Clock Position (Key at 12:00) | Wire Color | Signal | Purpose |
|:---:|---|---|---|
| **10:00** (Top-left Male) | **Green** | **IGN** (`IGN_EN_DISP`) | Ignition line (DC-DC startup trigger) |
| **2:00** (Top-right Male) | **Red** | **+5V** | 5V display supply rail |
| **4:00** (Bottom-right Male) | **Yellow** | **CAN_H** | Differential CAN High |
| **6:00** (Bottom-center Male) | **Black** | **GND** | Common power & bus ground |
| **8:00** (Bottom-left Male) | **Blue** | **CAN_L** | Differential CAN Low |

```
          MALE (plug / pins)                      FEMALE (socket / holes)
             ┌───[KEY]────┐                             ┌───[KEY]────┐
             │ 12:00  (▲) │                             │ 12:00  (▲) │
      GREEN  │  ●      ●  │   RED                  RED  │  ●      ●  │  GREEN
     [10:00] │            │ [2:00]               [10:00]│            │ [2:00]
      (IGN)  │            │ (+5V)                 (+5V) │            │  (IGN)
             │            │                             │            │
      BLUE   │  ●      ●  │  YELLOW             YELLOW  │  ●      ●  │   BLUE
     [8:00]  │            │ [4:00]               [8:00] │            │ [4:00]
     (CAN_L) │     ●      │ (CAN_H)             (CAN_H) │     ●      │ (CAN_L)
             │   BLACK    │                             │   BLACK    │
             │   [6:00]   │                             │   [6:00]   │
             └────────────┘                             └────────────┘
                 (GND)                                      (GND)
```

> [!NOTE]
> Matching wire colors connect 1:1 across both mating pigtails (male and female). The alignment key is at the top (12:00).
