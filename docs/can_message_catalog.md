[ENG](en/can_message_catalog.md) | **УКР**

# CAN-каталог — електровелосипед (двохплатна архітектура)

**Версія:** 1.0 · **Цільова прошивка VESC:** 6.02 · **Оновлено:** 2026-12

---

## 0. Конвенції та шина

| Параметр | Значення | Примітка |
|---|---|---|
| Бітрейт | **500 кбіт/с** (узгодити з VESC) | VESC Tool → App → General → CAN. Має бути однаковий на VESC, низу й екрані. |
| Термінація | 120 Ω на двох фізичних кінцях | Зайві 120 Ω на синіх модулях SN65HVD230 — випаяти. |
| Порядок байтів | **Big-endian (MSB first)** | Як у VESC (`buffer_append_int*`). Тримаємо і для своїх кадрів. |
| ID VESC-трафіку | **29-біт extended** | Не контролюємо — задано протоколом VESC. |
| ID нашого трафіку | **11-біт standard** | Вільно розподіляємо 0x000–0x7FF. Колізій з VESC нема за побудовою. |

**Вузли:**
- **VESC** (FW 6.02+, `App to Use = No App`) — `VESC_ID = N` (автосканування або VESC Tool → App → General). Виконавець тяги/рекуперації та джерело `STATUS`-телеметрії.
- **LOWER** — **`ESP32-S3-N16R8`**, біля VESC. CAN на GPIO17(TX)/18(RX) *(HW 1.1: 18/17)*. Єдиний майстер VESC: 500 Гц контур тяги, датчики, логи, світло, Wi-Fi/BLE-шлюз.
- **SCREEN** — референс: **[Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm)** (CAN на GPIO18(TX)/19(RX)), або будь-який кастомний HMI-дисплей (VFD, 1602, OLED тощо). Відображення, кнопки, локальний АЦП та датчики керма.

**Принцип:** контур керування живе у VESC; LOWER шле наміри високого рівня й читає телеметрію; SCREEN ніколи не в критичному шляху тяги.

---

## 1. Штатні кадри VESC (extended ID) — споживаємо

Формула ID: **`ext_id = (CMD << 8) | VESC_ID`**. Усі поля big-endian, знакові де доречно.
Вмикаються у VESC Tool (App → General → «CAN status message mode» + rate). **Увімкнути щонайменше STATUS і STATUS_6.**

| Кадр | CMD | Поля (байти) | Масштаб | Дає нам |
|---|---|---|---|---|
| STATUS    | 9  | ERPM `i32`(0-3), Current `i16`(4-5), Duty `i16`(6-7) | I:×10⁻¹ A, D:×10⁻³ | оберти, струм мотора, шпаруватість |
| STATUS_2  | 14 | Ah `i32`(0-3), Ah_charged `i32`(4-7) | ×10⁻⁴ | спожиті/рекуперовані А·год |
| STATUS_3  | 15 | Wh `i32`(0-3), Wh_charged `i32`(4-7) | ×10⁻⁴ | спожиті/рекуперовані Вт·год |
| STATUS_4  | 16 | T_fet `i16`(0-1), T_mot `i16`(2-3), I_in `i16`(4-5), PID_pos `i16`(6-7) | T:×10⁻¹ °C, I:×10⁻¹ A, pos:×(1/50) | темп. FET/мотора, струм з акума |
| STATUS_5  | 27 | Tacho `i32`(0-3), V_in `i16`(4-5), reserved(6-7) | V:×10⁻¹ V | напруга акума, тахометр |
| STATUS_6  | 28 | ADC1 `i16`(0-1), ADC2 `i16`(2-3), ADC3 `i16`(4-5), PPM `i16`(6-7) | ×10⁻³ *(перевірити)* | **газ, гальмо, PAS-через-PPM** |

> **STATUS_6 = ключ.** ADC1=газ, ADC2=гальмо, PPM=PAS-деманд. Завдяки цьому **паралельні відводи газу/гальма + оптопари не потрібні** для телеметрії та стоп-сигналу. Постав частоту STATUS_6 20–50 Гц для адекватної реакції стоп-сигналу.
> **Перевірити в 6.02:** точний масштаб float16 для ADC/PPM у `datatypes.h` / `comm_can.c` (тип — scaled `int16`, scale ймовірно 1e3).

**Мультимотор:** кожен VESC має свій `VESC_ID` у молодшому байті — кадри розрізняються по ньому, LOWER агрегує. Схема ID на це вже розрахована.

### 1b. Командні кадри VESC (extended) — у дефолті НЕ шлемо
Тяга керується у VESC, тож зазвичай ми це не використовуємо. Лишаю для повноти / на випадок torque-vectoring:
`SET_DUTY=0` (×10⁵), `SET_CURRENT=1` (×10³ мА), `SET_CURRENT_BRAKE=2` (×10³), `SET_RPM=3`, `SET_CURRENT_REL=10` (×10⁵).
Будь-яке таке керування мусить покладатись на **CAN-таймаут VESC** (motor cfg) + власну рампу.

---

## 2. Кастом: LOWER ↔ VESC(LispBM) — standard ID

LispBM ловить ці кадри через `event-can-sid`, відповідає телеметрією через `can-send-sid`.
*(Альтернатива: `PROCESS_SHORT_BUFFER`(CMD 8) → `COMM_CUSTOM_APP_DATA`(36) → `event-data-rx`. Сирий SID простіший і легший.)*

| ID | Напрям | Період | Поля |
|---|---|---|---|
| **0x010** PAS_CMD | LOWER→Lisp | on-change + 1 Гц keepalive | B0 flags (b0 pas_en, b1 walk), B1 assist_level `u8`, B2 mode `u8`, B3-4 max_speed `i16` ×10⁻¹ км/год (0=без відсічки) |
| **0x011** PAS_CFG | LOWER→Lisp | on-change | B0 ramp_up, B1 ramp_down, B2-3 I_limit `i16` ×10⁻¹ A, B4-5 curve_param `i16` |
| **0x012** VEH_STATE | LOWER→Lisp | 10 Гц | B0-1 speed `i16` ×10⁻¹ км/год (з окремого Холла низу — для відсічки PAS), B2 flags |
| **0x040** PAS_TELE | Lisp→LOWER | 10 Гц | B0-1 cadence `i16` ×10⁻¹ rpm, B2 direction `u8`, B3 assist flags+level, B4-5 I_applied `i16` ×10⁻¹ A |

> **Watchdog LispBM:** немає `PAS_CMD` > 2 с → PAS off (безпечний дефолт).
> PAS_TELE потрібен лише якщо хочеш сирий каденс/напрям; базовий деманд уже видно як PPM у STATUS_6.

---

## 3. Кастом: LOWER ↔ SCREEN — standard ID (dashboard-протокол)

### 3a. LOWER → SCREEN (дані)

| ID | Період | Поля |
|---|---|---|
| **0x100** DASH_PRIMARY | 10–20 Гц | B0-1 speed `i16` ×10⁻¹ км/год, B2-3 I_motor `i16` ×10⁻¹ A, B4-5 power `i16` W (знак: −=рекуп.), B6 ride_mode `u8`, B7 flags (b0 running) |
| **0x101** DASH_BATTERY | 2–5 Гц | B0-1 voltage `i16` ×10⁻² V, B2 soc `u8` %, B3-4 I_in `i16` ×10⁻¹ A, B5-6 wh_used `u16` Wh, B7 flags |
| **0x102** DASH_TEMPS | 1–2 Гц | B0-1 T_fet `i16` ×10⁻¹, B2-3 T_mot `i16` ×10⁻¹, B4-5 T_amb `i16` ×10⁻¹ °C, B6 humidity `u8` %, B7 flags |
| **0x103** DASH_TRIP | 1 Гц | B0-3 odometer `u32` м, B4-5 trip `u16` ×10 м, B6-7 trip_time `u16` хв |
| **0x104** DASH_INDIC | on-change + 10 Гц | B0 flags (b0 turnL, b1 turnR, b2 head, b3 high, b4 brake, b5 horn, b6 pas_active, b7 fweak), B1 pas_level `u8`, B2 fault_code `u8`, B3 link_flags (b0 vesc_ok, b1 portal_on, b2 rev_en, b3 wifi_sta_on, b4 wifi_sta_ip, b5 bt_btn, b6 wifi_sta_keep, b7 vesc_bt_on), B4 `bb_active` (0/1), B5-6 `bb_rem_s` `u16` LE (0..600 с), B7 reserved |
| **0x105** DASH_TIME | 1 Гц | B0-6 `hour, min, sec, date, month, year, dow` (локальний час із урахуванням TZ/DST), B7 `gps_flags` (b0..1=`gps_state`: 0=NA, 1=NO_FIX, 2=OK; b2..7=`sats` 0..63) |
| **0x106** DASH_MOTOR | 20 Гц | B0-3 erpm `i32`, B4-5 duty `i16` ×10⁻³, B6 flags |
| **0x107** LOWER_VER | on-connect | B0-1 build_num `u16`, B2-3 year `u16`, B4-7 month/day/hour/min |
| **0x108** DASH_ENV | 1 Гц | B0-1 `t_amb` `i16` ×10⁻¹ °C, B2-3 `press_int` `u16` гПа, B4 `humidity` `u8` %, B5 `flags` (b0=`VALID`, b1..2=`ACTIVE_SRC`: 0=NA, 1=Disp `[D]`, 2=Lower `[L]`, 3=Mean `[M]`), B6 `press_dec` `u8` (0..9 десятих гПа) |
| **0x109** CALIB_TELE | 20 Гц | B0-1 `thr_raw`, B2-3 `brk_raw`, B4-5 `thr_pm`, B6-7 `brk_pm` |
| **0x10A** PULSE_TELE | 10 Гц | B0-1 `wheel_pulses`, B2-3 `pas_pulses`, B4-5 `pas_cadence_x10`, B6 `pas_active`, B7 `pas_magnets` |
| **0x10B** WIFI_IP | 1 Гц (коли STA увімкн.) | B0..3 `ip[0..3]` (IPv4 у домашній Wi-Fi мережі), B4 `flags` (b0=`STA_ON`, b1=`IP_VALID`), B5 `rssi_abs` `u8`, B6..7 reserved |
| **0x10E** LOWER_HB | 5–10 Гц | B0 counter `u8`, B1-2 uptime `u16` с, B3 state `u8`, B4 flags (b0 vesc_ok), B5 fw_ver `u8`, B6 proto_ver `u8` |
| **0x1E0..0x1E1** OTA_CMD / DATA | on-demand | CAN OTA дисплея (команди `start/commit/end/abort` + чанки по 7 Б, блоки 224 Б з CRC16) |
| **0x1E2** SNAP_CMD | on-demand (на стоянці) | Скріншот по CAN (`1=START`, `2=ACK`, `3=NACK`, `4=ABORT`) та дистанційне керування дисплеєм (`5=REMOTE_BTN`, `6=REMOTE_CMD` ASCII-чанки по 6 Б) |

### 3b. SCREEN → LOWER (ввід/команди/сенсори керма)

| ID | Період | Поля |
|---|---|---|
| **0x200** BTN_EVENT | on-event (legacy) | B0 button_id `u8`, B1 event `u8` (1 press,2 release,3 short,4 long,5 repeat), B2 counter `u8` |
| **0x201** USER_CMD | on-event | B0 cmd_id `u8` (set_mode/light_toggle/turnL/turnR/horn/fweak_toggle/poweroff…), B1 arg `u8`, B2 counter `u8` |
| **0x202** DRIVE_CMD | 500 Гц | B0-1 `throttle_12b` (0..4095), B2-3 `brake_12b` (0..4095), B4 `counter`, B5 `flags`, B6-7 reserved |
| **0x203** SETTINGS_WR | on-change | B0 key `u8` (1..27; див. `ebt_can_msgs.h`, зокрема `22=EBT_SET_ENV_SRC`, `23=EBT_SET_WIFI_STA`, `24=EBT_SET_RTC_EPOCH`, `25=EBT_SET_WIFI_STA_KEEP`, `26=EBT_SET_REVERSE_EN`, `27=EBT_SET_BLACKBOX_REC`), B1-4 value `u32` (LOWER зберігає в NVS та синхронізує з BLE) |
| **0x205** DISP_SENSORS | 1 Гц | B0-3 `lux_x10` `u32` (VEML7700), B4-5 `raw_als` `u16`, B6-7 `raw_white` `u16` |
| **0x206** DISP_ENV | 1 Гц | Формат `ebt_dash_env_t` (як `0x108`): локальний BME280/BMP280 дисплея → LOWER (`flags` b0=`VALID`; 0 → `NA`) |
| **0x207** SCREEN_VER | on-connect | B0-1 build_num `u16`, B2-3 year `u16`, B4-7 month/day/hour/min |
| **0x20E** SCREEN_HB | 5 Гц | B0 counter `u8`, B1-2 uptime_lo `u16` с, B3 state `u8`, B4 brightness `u8` (%), B5 reset_reason `u8` (`esp_reset_reason_t`), B6-7 uptime_hi `u16` (разом 32-біт uptime с) |
| **0x2E0** OTA_ACK | on-demand | Підтвердження CAN OTA дисплея (`ready/block_ok/block_nack/complete/error`) |
| **0x2E1** SNAP_META | on-demand | Метадані CAN-скріншота: `1=BEGIN` (`w`, `h`, `fmt=1 RLE_RGB565`), `2=BLOCK_COMMIT` (`block_idx`, `block_len`, `crc16`), `3=END` (`total_rle_bytes`, `total_blocks`), `4=ERR` |
| **0x2E2** SNAP_DATA | on-demand | Потік RLE-даних скріншота: B0 `seq` (`0..31`), B1-7 `7 Б` payload (блоки по 224 Б) |

---

## 4. Карта ID (standard, 0x000–0x7FF)

Менший ID = вищий пріоритет на шині.

| Діапазон | Призначення |
|---|---|
| 0x000–0x00F | Аварійні/найвищий пріоритет (напр. 0x001 EMERGENCY, B0=reason — *дорадчий*, реальне відсічення робить VESC) |
| 0x010–0x03F | LOWER → VESC(LispBM): команди керування/PAS |
| 0x040–0x06F | VESC(LispBM) → LOWER: кастомна телеметрія |
| 0x100–0x1FF | LOWER → SCREEN: дані приладового щитка |
| 0x200–0x2FF | SCREEN → LOWER: ввід користувача/команди |
| 0x300–0x37F | T-BOX → LOWER/BUS: навігація (`0x300`/`0x301`, анти-РЕБ), команди (`0x302` FIND_ME/ALARM/LOCK), MDM-політики (`0x303`), HB (`0x30E`), OTA (`0x3E0`/`0x3E1`) |
| 0x380–0x3FF | LOWER → T-BOX: події (`0x380` SOS/fault/тривога), ACK політик (`0x381`), OTA ACK (`0x3E2`) |
| 0x400–0x4FF | BMS / AUX: розумна батарея (`0x400`/`0x401`), серво/рейка (`0x410`) *(NyaSC говорить стандартним VESC Extended CAN)* |
| 0x700–0x7FF | Дебаг/діагностика |

---

## 5. Heartbeat і поведінка при втраті зв'язку

- **SCREEN не бачить LOWER** (нема `0x10E` > 500 мс): показати помилку, **перестати слати команди**, заблокувати зміну режимів/налаштувань.
- **LOWER не бачить SCREEN** (нема `0x20E` > 500 мс): тримати **останній режим**. Холодний старт без екрана → безпечний дефолт (мін. асист / без асисту).
- **LOWER не бачить VESC** (нема STATUS > 300 мс): `vesc_link_ok=0`, індикація fault, PAS off (зняти `PAS_CMD`/виставити pas_en=0). Бекстоп — власний CAN-таймаут VESC.

---

## 6. Статус реалізації та відкриті питання

1. **STATUS_6 / Аналоговий ввід:** масштаб 1000.0f (scaled int16). Для основного керування газом/гальмом впроваджено синхронний 12-бітний кадр `0x202 DRIVE_CMD` (500 Гц) з дисплея або прямий локальний АЦП на нижній платі (режим `main`).
2. **VESC_ID:** реалізовано автосканування та збереження ID вузла VESC (`vesc_id.cpp`), дефолтний ID 1.
3. **STATUS-кадри VESC:** увімкнено STATUS (ERPM, струм, duty — 50 Гц), STATUS_4 (температури, вхідний струм — 10 Гц), STATUS_5 (напруга — 10 Гц).
4. **Архітектура контуру тяги:** контур керування та обмежень зосереджено на LOWER (ESP32-S3 як майстер шини); кастомний LispBM на стороні VESC не є обов'язковим блокером.
5. **Fault-коди:** реалізовано маппінг помилок у `0x104` (`E05: FET HOT`, `E06: MOT HOT`, `E100: NO VESC` тощо) з текстовим розшифруванням на екрані STATS та піктограмою на дашборді.
6. **Канонізація enum'ів:** переліки `ebt_ride_mode_t`, `ebt_btn_event_t`, `ebt_btn_id_t`, `ebt_user_cmd_t`, `SETTINGS key` зафіксовано в `proto/ebiketerm_proto/`.
7. **Лічильники кадрів:** поля `counter` додано в усі структури команд (`0x200`, `0x201`, `0x202`, `0x10E`, `0x20E`).
