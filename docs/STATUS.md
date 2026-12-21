[ENG](en/STATUS.md) | **УКР**

# ebiketerm — технічний статус проєкту

Двохплатна система приладової панелі та VCU для електровелосипеда на спільній шині CAN (500 кбіт/с).
Цей документ — актуальний технічний бріф системи. Деталі розпіновки — у [docs/pinout.md](pinout.md), каталог CAN — у [docs/can_message_catalog.md](can_message_catalog.md).

---

## 1. Збірка та прошивка

- **ESP-IDF v5.5.1.** Дві незалежні прошивки (`lower/` **`ESP32-S3-N16R8`** та `display/` **`ESP32-C6`**) + спільні компоненти `proto/ebiketerm_proto/` та `edition/ebt_edition/` + мобільний застосунок `android/` (Kotlin / Jetpack Compose).
- **Спільні хедери (`proto/`):** після редагування `proto/ebiketerm_proto/*.h` обов'язково перезбирайте **обидві** плати (`lower` і `display`). Якщо після заміни хедера на Windows з'являється дивна поведінка — виконайте `idf.py fullclean` (при закритому VS Code, щоб `kconfserver` не блокував `build/config.env`).
- **`CONFIG_FREERTOS_HZ = 1000` на обох платах:** драйв-контур і передача `DRIVE_CMD` працюють на 500 Гц (період 2 мс).
- **ESP32-C6 (Display): GPIO12 / GPIO13 = нативний USB (D−/D+). Не використовувати.**
- **Збереження NVS при прошивці:** на вже прошитій платі заливайте лише app-розділ (`0x20000`) або оновлюйте по повітрю (`/ota`), щоб зберегти одометр (`ODO`), калібрування АЦП, апаратну ревізію та прив'язку VESC.
- **Локальний пайплайн збірки:** `scripts/build_and_publish.ps1` (використовує `$env:IDF_PATH` або `-IdfPath`).

---

## 2. Архітектура

Дві плати + VESC на одній CAN-шині **500 кбіт/с** (термінатори 120 Ω на двох фізичних кінцях).

- **LOWER (`ESP32-S3-N16R8`)** — VCU / виконавець. Цільова платформа з 16 МБ Flash та 8 МБ PSRAM обрана спеціально із запасом потужності й пам'яті: майстер VESC, 500 Гц контур тяги, датчики, GPS, RTC, SD-логування, світло/сигнали, Wi-Fi AP Captive Portal / Wi-Fi STA + HTTP + Telnet `:23`, NimBLE GATT v4, менеджер OTA (у т.ч. передача прошивки на Display по CAN).
- **DISPLAY (референс — [Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm), [Wiki](https://docs.waveshare.com/wiki/ESP32-C6-LCD-1.47))** — HMI на 172×320 ST7789 + LVGL 8.4 (`LV_MEM_SIZE = 128 KB` у `display/main/lv_conf.h` і `sdkconfig.defaults`), кнопки, локальний 12-біт АЦП газу/гальма, I2C датчики керма (`VEML7700` + `BME280`), самопідхват живлення `IGN_LATCH`. Протокол відкритий — за бажанням можна зібрати власний кастомний дисплей хоч на **VFD**, хоч на **1602**, хоч на OLED/E-Ink і будь-якому MCU.
- **VESC** — FW 6.02, **App to Use = No App** (єдине джерело струму — Lower по CAN). VESC використовує 29-bit extended ID; наші кадри — 11-bit standard ID.
- **Шар редакцій (`edition/ebt_edition/`):** стандартна збірка використовує Community Edition (`[CE]`); підтримує перекриття зовнішнім компонентом через змінну `EBT_OVERLAY_DIR` без форків ядра.

### Розподіл задач на Lower по ядрах (критично — не порушувати)
Wi-Fi працює на Core 0 із високим пріоритетом, тому весь realtime CAN і контур тяги жорстко закріплені на **Core 1**:

| Core 1 (realtime, без Wi-Fi / I2C) | Core 0 (периферія, Wi-Fi, BLE, I2C, SD) |
|---|---|
| `can_rx` (пріор. 12) | `portal` / Wi-Fi AP & STA / HTTP / DNS / Telnet `:23` |
| `drive_ctrl` (пріор. 11, 500 Гц) | `bme280` (1 Гц + опитування RTC кешу), `bmi160` |
| `can_health` (пріор. 10), `dash_tx` (пріор. 8) | `gps`, `sd_log`, `vesc_id`, `scr_watch`, `ble_server` |
| — | `turn_blink` (20 Гц), `speed_task` (40 Гц), `ota_mgr` |

- `twai_transmit` у контурі тяги — з таймаутом `0` (ніколи не блокує 2 мс цикл).
- Читання DS3231 RTC перенесено в `bme280_task` на Core 0 (1 Гц кеш `rtc_get_cached()` під спінлоком), щоб `dashboard_tx` на Core 1, BLE та SD не блокувались I2C-транзакціями.

---

## 3. Розпіновка (коротко; повна — [docs/pinout.md](pinout.md))

### LOWER (`ESP32-S3-N16R8`, згідно з версією [схеми](schematic/Main%20PCB%28new%2C%20lower%29.png) 1.9 / [крос-плати](schematic/Commutation%20PCB%2BLight%20SW.png) 1.9)

| Підсистема | Сигнал(и) | GPIO | Примітка |
|---|---|---|---|
| Живлення (self-latch) | `IGN_EN_LWR` | `5` | Самопідхват DC-DC / VESC IGN |
| CAN (TWAI) | `TX` / `RX` | `17` / `18` | SN65HVD230 *(HW 1.1: `18`/`17`)* |
| I2C0 | `SDA` / `SCL` | `15` / `16` | `DS3231`, `BME280`, `BMI160` |
| Датчики руху | `SPD_SENS` / `PAS_SENS` | `14` / `13` | Wheel Hall / PAS через оптопари |
| Світло (фара) | `HEADLOW` / `HEADHIGH` | `7` / `6` | Ближнє / дальнє світло |
| Сигнали | `TURN_L` / `TURN_R` / `STOP` / `HORN` | `41` / `42` / `47` / `8` | Поворотники, стоп, гудок |
| LED WS2812 | `WLED1` / `WLED2` / `BOARD_RGB` | `11` / `12` / `48` | Зовнішні стрічки + бортовий RGB |
| Bluetooth | `LOWER_BT_EN` / `VESC_BT_EN` | `2` / `21` | Холл TI DRV5033 (`0.5с`/`3с`) / живлення VESC BT |
| GPS (UART1) | `RX` / `TX` | `9` / `10` | NMEA 9600 бод |
| SDMMC (1-bit) | `CLK` / `CMD` / `D0` | `39` / `38` / `40` | Бортовий слот MicroSD |
| Резерв ADC (`main`) | `SPARE1` (газ) / `SPARE2` (гальмо) | `1` / `4` | ADC1_CH0 / ADC1_CH3 (CN4) |

### DISPLAY ([Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm), згідно з версією [схеми](schematic/C6-LCD-147%20miniterm.png) 1.9)

| Підсистема | Сигнал(и) | GPIO | Примітка |
|---|---|---|---|
| LCD ST7789 (SPI) | `MOSI` / `SCLK` / `CS` / `DC` / `RST` / `BL` | `6` / `7` / `14` / `15` / `21` / `22` | 172×320, ШІМ підсвітки 20 кГц |
| CAN (TWAI) | `TX` / `RX` | `18` / `19` | SN65HVD230 |
| I2C (кермо) | `SDA` / `SCL` | `5` / `4` | `VEML7700` + `BME280` *(HW 1.1: `1`/`4`)* |
| Кнопки | `MODE` / `PLUS` / `MINUS` | `0` / `20` / `23` | Внутрішній pull-up |
| Живлення (self-latch) | `DISP_IGN_LATCH` | `1` | Оптопара `IGN_EN_DISP` *(HW 1.1: `5`)* |
| Ручки керування | Газ / Гальмо (12-біт ADC) | `3` / `2` | ADC1_CH3 / ADC1_CH2 |
| RGB LED | `DISP_RGB_LED` | `8` | Бортовий/кермовий WS2812 |
| USB (нативний) | `D−` / `D+` | `12` / `13` | **Не займати!** |

---

## 4. CAN-протокол (коротко; повний — [docs/can_message_catalog.md](can_message_catalog.md))

| Напрямок | CAN ID | Призначення |
|---|---|---|
| **LOWER → DISPLAY** | `0x100..0x106` | `PRIMARY`, `BATTERY`, `TEMPS`, `TRIP`, `INDIC`, `TIME` (локальний + GPS), `MOTOR` |
| **LOWER → DISPLAY** | `0x107..0x10B` | `LOWER_VER`, `DASH_ENV` (`[D]/[L]/[M]`), `CALIB_TELE`, `PULSE_TELE`, `WIFI_IP` |
| **LOWER → DISPLAY** | `0x10E`, `0x1E0..0x1E2` | `LOWER_HB` (heartbeat), CAN OTA (`0x1E0..0x1E1`), CAN-скріншот і дистанційне керування (`0x1E2`) |
| **DISPLAY → LOWER** | `0x201..0x203` | `USER_CMD`, `DRIVE_CMD` (500 Гц, 12-біт газ+гальмо), `SETTINGS_WR` |
| **DISPLAY → LOWER** | `0x205..0x207` | `DISP_SENSORS` (`VEML7700` lux), `DISP_ENV` (`Display BME280`), `SCREEN_VER` |
| **DISPLAY → LOWER** | `0x20E`, `0x2E0..0x2E2` | `SCREEN_HB` (32-біт `uptime_s` + `reset_reason` + `bl%`), CAN OTA ACK (`0x2E0`), RLE-скріншот (`0x2E1..0x2E2`) |
| **Резерв розширень** | `0x300..0x3FF` | `T-Box` (телематика, навігація, команди, політики, OTA) |
| **Резерв розширень** | `0x400..0x4FF` | `BMS` (комірки/температури) та `AUX` (серво) |

### Ключі `SETTINGS_WR` (`0x203`, канонічно в `proto/ebiketerm_proto/ebt_can_msgs.h`)

| № | Ключ | Значення |
|---|---|---|
| 1 | `EBT_SET_THR_SRC` | `0`=display, `1`=main (Lower ADC), `2`=off |
| 2 | `EBT_SET_VESC_BT` | `0/1` — живлення BT-модуля VESC (`GPIO21`) |
| 3 | `EBT_SET_AUTOLIGHT` | `0/1` — автосвітло за `VEML7700` (`<30 lx` ON, `>60 lx` OFF) |
| 4 | `EBT_SET_PORTAL` | `0/1` — Wi-Fi AP Captive Portal |
| 5 | `EBT_SET_BRAKE_SIG` | `0/1` — примусовий тест стоп-сигналу |
| 6 | `EBT_SET_TURN` | `0`=off, `1`=L, `2`=R, `3`=аварійка |
| 7 | `EBT_SET_SPEED_SRC` | `1`=VESC (ERPM), `2`=Sensor (GPIO14), `3`=Hybrid |
| 8 | `EBT_SET_PAS_PULSES_PER_REV` | `4..36` магнітів диска PAS |
| 10..15 | `EBT_SET_LOWER_{THR,BRK}_{MIN,MAX,DB}` | Калібрування локального АЦП Lower (`0..4095`, deadband `0..1000`) |
| 16 | `EBT_SET_LOWER_CALIB_SAVE` | `1` → зберегти калібрування Lower у NVS |
| 17 | `EBT_SET_CALIB_ACTIVE` | `1` — блокування тяги під час калібрування |
| 18 | `EBT_SET_LOWER_BT` | `0/1` — BLE GATT-сервер на Lower |
| 19 | `EBT_SET_AUTO_THR_FALLBACK` | `0/1` — автоперехід на Lower ADC при втраті CAN (>500 мс, якщо відкалібровано) |
| 20 | `EBT_SET_WHEEL_DIAM_MM` | Діаметр колеса, мм (`200..1000`, дефолт `735`) |
| 21 | `EBT_SET_MOTOR_POLES` | Кількість полюсів мотора (`2..120`, дефолт `88`) |
| 22 | `EBT_SET_ENV_SRC` | `0`=Auto (Disp→Lower), `1`=Display, `2`=Lower, `3`=Mean |
| 23 | `EBT_SET_WIFI_STA` | `0/1` — Wi-Fi клієнт (STA + HTTP + Telnet `:23`, взаємовиключно з AP) |
| 24 | `EBT_SET_RTC_EPOCH` | Unix epoch UTC (`uint32_t`, сек) — синхронізація DS3231 |
| 25 | `EBT_SET_WIFI_STA_KEEP` | `0/1` — автопідйом Wi-Fi STA після перезавантаження (Dev Menu) |
| 26 | `EBT_SET_REVERSE_EN` | `0/1` — дозвіл режиму заднього ходу (`MODE R`) |

> **Правило протоколу:** новий ключ завжди отримує наступний вільний номер; існуючі номери ніколи не перевикористовуються.

---

## 5. Реалізовані та верифіковані підсистеми

### Тяга, безпека та органи керування
- **500 Гц контур тяги (`can_link.cpp`):** рейт-інваріантні рампи (`RATE_K`), асиметричний taper по лімітах режимів (`current_scale`, `max_speed`, `erpm_limit`, `max_duty`), пріоритет гальма (brake override), знаковий струм і потужність (від'ємні значення = рекуперація, зелений колір на дашборді).
- **12-бітний `DRIVE_CMD` (`0x202`, 500 Гц):** синхронна передача газу і гальма з Display, захисний pull-down на АЦП від «висячих» відключених датчиків, окреме калібрування для Display і Lower (з дисплея, CLI та Android) + `auto_thr_fallback`.
- **Режими `N`, `1..5`, `R` (Reverse) та Field Weakening (FW):** задній хід вмикається лише при зупинці (захист від хибного `VESC reboot detected` при реверсі); FW перемикається довгим `-` на дашборді, записує `mcconf` у VESC лише при фактичній зміні.
- **Самопідхват живлення (`IGN_LATCH`):** Lower `GPIO5` + Display `GPIO1` (оптопара). Забезпечує старт і утримання 5В шини під час прошивки/перезавантаження Lower; неблокуючий LVGL-таймер poweroff (150 мс). Захист кнопки `MODE` на старті (600 мс `armed[]` — не спрацьовує на відпускання після ввімкнення).

### Дисплей та інтерфейс (`display/`, LVGL 8.4)
- **Пам'ять і продуктивність:** `LV_MEM_SIZE = 128 KB` (~82 КБ вільно), dirty-кешування на 30 Гц, тротлінг підекранів (4–10 Гц), 20 кГц ШІМ підсвітки з логарифмічною автояскравістю (`VEML7700`) і скрінсейвером, динамічне перенесення статус-бару на 2-й рядок при 5+ активних іконках.
- **Екрани:** Дашборд · 2-сторінковий `STATS 1/2` (`TRIP`, `ODO`, `MAX SPD`, `RIDE TIME`, `FET/MOT`, `BATT`, `DUTY`, `STATUS`) ↔ `STATS 2/2` (`TIME`, `DATE`, `GPS`, `ENV [D]/[L]/[M]`, `BARO`, `LIGHT`, `WI-FI`, `PAS` + **`Hold [-]: RESET TRIP`** з модальним вікном `[+] ТАК / [-] НІ`) · `SETTINGS` · `Version Info` (білди, редакція `[CE]`, 32-біт `uptime`, `reset_reason`) · `Dev Menu` (8 кліків `+` на `Version Info`; `Wi-Fi STA`, `Keep STA boot`, `BT_BTN` індикатор, пункти `Cruise Ctrl` / `OTA via Wi-Fi` / `SSH Server` позначені як сірі `SOON`) · `Calib` · `PAS Calib` · `Selftest` · `BLE PIN`.
- **OTA-анімації:** 2-рядкові центровані заголовки (`OTA UPDATING / (DISPLAY)`, `FLASH / LOWER`, `LOWER / UPDATED!`), пробудження підсвітки натисканням кнопки під час OTA, UI watchdog у `ui_tick_cb`, CLI-тест `ota_test`.

<p align="center">
  <img src="images/ui_dashboard.png" alt="Dashboard" width="135" />
  <img src="images/ui_dashboard_full.png" alt="Dashboard (2-row status bar)" width="135" />
  <img src="images/ui_stats1.png" alt="STATS 1/2" width="135" />
  <img src="images/ui_stats2.png" alt="STATS 2/2" width="135" />
  <img src="images/ui_setup.png" alt="SETUP" width="135" />
  <img src="images/ui_bt_pin.png" alt="BLE PIN" width="135" />
</p>

### Датчики, клімат, час, навігація та світло
- **Dual-ENV (два BME280 + VEML7700):** на кермі (`Display`) та в боксі (`Lower`) із вибором джерела (`Auto` / `Display` / `Lower` / `Mean`), міткою `[D]/[L]/[M]` і записом обох сенсорів у SD CSV (`NA`, якщо датчик відсутній). Тихий I2C автодетект (`i2c_master_probe`) без спаму NACK.
- **RTC DS3231 + GPS UART1:** RTC тримає чистий **UTC**; локальний час і DST (`off/auto/on`) накладаються лише при відображенні (`rtc_add_minutes()`). Ручна синхронізація `GPS → RTC` (захист від GPS РЕБ-спуфінгу) + синхронізація RTC з Android Companion (`EBT_SET_RTC_EPOCH = 24`) і Telnet `rtc set`.
- **Спідометрія (VESC / Hall GPIO14 / Hybrid) та PAS (`GPIO13`):** підрахунок `RIDE TIME` за рухом або педалюванням; **наразі підтримуються 3-провідні Hall-effect датчики PAS** (5V → опторозв'язка `GPIO13`). ISR працює на **`GPIO_INTR_ANYEDGE`** із кільцевим буфером на 512 фронтів (глітч-фільтр 200 мкс), веб-осцилографом **`/pas`** (`/api/pas`, `/api/pas.csv`), Telnet `pas [scope|stop|clear|dump]` та конфігурованим **детектором напряму `FWD`/`REV`** за асиметрією шпаруватості `Duty_H%` (пороги, інверсія та кількість підтверджуючих імпульсів задаються у веб-порталі `/`).
- **Світло й індикація:** ближнє/дальнє світло + автосвітло (`VEML7700`), поворотники й аварійка (`turn_blink_task` на Core 0 — дисплей шле намір, фаза блимання на низу), стоп-сигнал (гістерезис `>150‰ / <100‰`), гудок (`GPIO8`), драйвери WS2812 (`GPIO11/12` на Lower, `GPIO8` на Display, заготовка матриці 8×8).
- **IMU BMI160:** ініціалізація та читання акселерометра/гіроскопа на I2C0 (`/api/live` → `imu`).

### Логування, зв'язок, OTA та Android Companion
- **SD-логування (`sd_storage.cpp`):** 1 Гц CSV із ротацією, обидва BME280, `lux` і 4 діагностичними колонками (`uptime_lwr_s,uptime_disp_s,rst_lwr,rst_disp`). Єдиний хронологічний компаратор `sd_log_name_cmp()` (датовані файли зверху, старі бездатні `log_*.csv` внизу й видаляються першими при авто-prune `< 16 МБ`). Автопауза логу при активному AP Portal.
- **Wi-Fi AP Captive Portal & Wi-Fi STA:** повна веб-форма налаштувань (колесо, полюси, батарея, спідометр, ENV, TZ/DST, режими 6×4, тюнінг, WS2812 RGB, OTA), `/logs`, `/dl` (`.csv` та `.png`), `/pas`, `/screen` (живий CAN-скріншот `RLE RGB565 → PSRAM → PNG` + віртуальні кнопки та `mock` по CAN на стоянці), `/api/snap.png`, `/api/snap/sd`, `/api/sys` (CPU по ядрах C0/C1, Internal RAM, PSRAM, таблиця задач FreeRTOS), `/api/live`, `/api/gps`, `/ota` (Lower + Display по CAN із 5-сек rollback-захистом ESP-IDF).
- **TCP Debug Telnet `:23` (у STA) та USB CLI:** `status` (з CPU Total/C0/C1, Int RAM, PSRAM), `top` (повний звіт ресурсів і задач FreeRTOS), `snap [sd]`, `disp <cmd|btn +|-|m|lm>`, `rtc [get|set|sync]`, `gps`, `env`, `pas [scope|stop|clear|dump]`, `log on|off`, `reboot` + миттєва зупинка потоків по **`Ctrl+C`** (`0x03` / `IAC IP`) та Backspace.
- **BLE GATT v4 + Android Companion App (`android/`):** телеметрія, налаштування (у т.ч. `MODE R`, `Keep STA boot`, `ENV`), 1-tap `RTC sync`, PIN-парування (або підтвердження прихованим Холлом **TI DRV5033** на `GPIO2`: `0.5 с` — підтвердити пару, `3.0 с` — перемкнути BLE), Wi-Fi синхронізація SD-логів.

---

## 6. Інваріанти (рішення, які НЕ відкочувати)

1. **VESC = `No App`:** єдине джерело тяги — Lower по CAN (інакше конфлікт струмів).
2. **Пін ядер на Lower:** CAN і 500 Гц драйв — лише на **Core 1**; Wi-Fi / BLE / I2C / SD — лише на **Core 0**.
3. **NVS-структури (`EbikeSettings`, `EbikeStats`, `DispSettings`):** толерантне читання за розміром — нові поля додавати **виключно в кінець**, ніколи не переставляти й не видаляти існуючі.
4. **RTC зберігає UTC:** часовий пояс і DST застосовуються лише на вивід.
5. **Поворотники:** дисплей шле намір (`0x203`), блимає Lower (`turn_blink_task`), індикатори в `0x104` — за наміром, не за фазою.
6. **`display/main/lv_conf.h` перекриває `sdkconfig`:** тримати `LV_MEM_SIZE = 128 KB` синхронно в обох файлах.
7. **GCC `-O3` стек FreeRTOS:** важкі командні обробники (як `telnet_handle_cmd`) позначати `__attribute__((noinline))` і не тримати великі буфери на стеку задач.

---

## 7. Актуальний Roadmap (що планується далі)

- [x] **PAS напрям (`FWD`/`REV`):** конфігурований детектор напряму для 3-провідних Hall-effect датчиків PAS за `Duty_H%` (із налаштуванням у веб-порталі `/` і живим індикатором на `/pas`).
- [ ] **PAS assist v2:** окреме керування рівнями допомоги PAS незалежно від `MODE 1..5`.
- [ ] **Режим Blackbox:** окремі високочастотні SD-логи (`20–50 Гц`, `bb_*.csv`) для точного тюнінгу рамп, струмів і обмежувачів режимів їзди.
- [ ] **Гілки `stable` / `dev` та OTA прямо з пристрою (Wi-Fi STA):** `Check Update` у Dev Menu з перемиканням каналів в обидва боки (включно з відкатом `dev → stable`).
- [ ] **Круїз-контроль (`Standby / Re-arm`):** утримання швидкості зі скиданням при торканні газу/гальма та повторним підхопленням.
- [ ] **Android Companion App:** ревізія UI/UX, вбудовані графіки та перегляд завантажених CSV-логів поїздок.
- [ ] **Telnet `:23` фільтр логів:** `log on [TAG]` / рівень деталізації + (опціонально) прокидання критичних подій Display по CAN.
- [ ] **Калібрування горизонту IMU (`BMI160`):** розрахунок Roll/Pitch, калібрування нульового положення через телефонний рівень у порталі, вивід у логи.
- [ ] **Розширена світлотехніка та WS2812:** підключення зовнішніх поворотників/стоп-сигналу/дальнього світла, динамічні режими Underglow ([UNDERGLOW_SPEC.md](UNDERGLOW_SPEC.md)) та передня стрічка на кермі (`GPIO8`).
- [x] **Локалізація (i18n, база):** створено таблицю [i18n.md](i18n.md) та заголовок `proto/ebiketerm_proto/ebt_i18n.h` (`EN / UA`); інтегровано у новий екран `Blackbox rec`.
- [ ] **Локалізація (інтеграція):** перевести решту меню `Display` і порталу на `ebt_i18n.h`.
- [ ] **Безпека порталу / консолі:** опціональний пароль адміна на веб-портал та захищений доступ (`SSH` / авторизація).
- [ ] **Екосистема `T-Box`, `BMS` і компас на кермі:** прийом кадрів `0x300..0x410` (телематика, анти-РЕБ навігація, `FIND_ME`, сигналізація, розумна BMS) та додавання магнітометра/компаса (`GY-BMX160`, 9-DOF) на шину I2C керма на додачу до вже працюючих `VEML7700` + `BME280`.

---

## Перевірені контролери (VESC)

| Контролер | Версія прошивки VESC | `mcconf` Signature | Статус |
|---|---|---|---|
| **Flipsky 75100 v2** | **`6.02`** | `0x2E43A161` | ✅ Повна підтримка (читання лімітів + FW) |
| **Spintend Ubox Single 100V** (`UBOX_SINGLE_100`) | **`6.05`** | `0x3F829CF7` | ✅ Повна підтримка (активний байк, 21+ год тест) |
| Інші VESC (`6.06`, `7.00` тощо) | 6.x / 7.x | див. `/vesc` | 🟡 Базова CAN-їзда й телеметрія сумісні; запис `COMM_SET_MCCONF` заблоковано (fail-safe). HEX-дамп доступний на **`/vesc`** та **`/api/vesc/dump.txt`**. |
