[ENG](README.en.md) | **УКР**

# ebiketerm — Двохплатна CAN-система приладки для електровелосипедів і самокатів на VESC

Відкритий проєкт (**Community Edition**) модульної двохплатної приладової панелі, VCU-контролера та Android Companion-застосунку для електровелосипедів і електросамокатів із контролером **VESC** по шині **CAN 500 кбіт/с**.

> 🚀 **Хочете швидко зібрати й запустити?** Почніть із покрокового **[Quick Start Guide](docs/QUICK_START.md)** — там вибір плат, прошивка, налаштування VESC, парування Android-застосунку та адаптація під велосипед або самокат.

---

## Інтерфейс дисплея

<p align="center">
  <img src="docs/images/ui_dashboard.png" alt="Dashboard" width="150" />
  <img src="docs/images/ui_dashboard_full.png" alt="Dashboard (all indicators)" width="150" />
  <img src="docs/images/ui_stats1.png" alt="STATS 1/2" width="150" />
  <img src="docs/images/ui_stats2.png" alt="STATS 2/2" width="150" />
  <img src="docs/images/ui_setup.png" alt="SETUP menu" width="150" />
  <img src="docs/images/ui_calib.png" alt="Throttle/Brake calibration" width="150" />
</p>

---

## Ключові можливості

- **Чистий CAN 500 кбіт/с та 500 Гц контур тяги:** 12-бітний синхронний газ і рекуперативне електрогальмо (`DRIVE_CMD`), асиметричні обмежувачі режимів (`N`, `1..5`, `R`), Field Weakening, миттєвий пріоритет гальма та `auto_thr_fallback` при втраті зв'язку з дисплеєм.
- **Модульна двохплатна архітектура:** на кермо йде тонкий 5-піновий кабель (`+5В`, `GND`, `CAN_H`, `CAN_L`, `IGN`) без товстих джгутів проводки. Відкритий CAN-протокол (`0x100..0x20E`) дозволяє за бажанням зібрати власний кастомний дисплей на будь-якому MCU й індикаторі (OLED, E-Ink, 1602, VFD).
- **Електроніка, світло та датчики:** фара (ближнє/дальнє + автосвітло `VEML7700`), поворотники/аварійка (блимає Lower, не залежить від дисплея), стоп-сигнал, гудок, адресні стрічки WS2812, Dual-ENV (`BME280` на кермі та в боксі), IMU `BMI160`, `DS3231` RTC (UTC + DST), `GPS`, датчик колеса та PAS із веб-осцилографом `/pas`.
- **Веб-портал, SD-логи та OTA:** вбудований Wi-Fi Captive Portal + STA/Telnet `:23` для налаштування режимів, мотора, колеса й батареї без перепрошивки; 1 Гц CSV-логи на MicroSD; оновлення прошивки Lower і Display по повітрю (`/ota` + CAN OTA).
- **Android Companion App (`android/`):** жива телеметрія по BLE GATT v4, налаштування, 1-tap синхронізація RTC, завантаження SD-логів по Wi-Fi, безпечне PIN-парування (або підтвердження магнітним датчиком Холла на `GPIO2`).

---

## Рекомендовані плати для швидкого старту

| Lower — VCU (`ESP32-S3-N16R8-CAM`) | Display — HMI ([Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm)) |
| :---: | :---: |
| <img src="docs/images/esp32_s3_n16r8_cam.jpg" alt="ESP32-S3-N16R8-CAM" width="380" /> | <img src="docs/images/waveshare_esp32_c6_lcd_147.jpg" alt="Waveshare ESP32-C6-LCD-1.47" width="380" /> |
| **16 МБ Flash + 8 МБ Octal PSRAM**, готовий слот **MicroSD** (`GPIO 38/39/40`), бортовий WS2812 (`GPIO48`), 2× USB-C. Камера не використовується — плата зручна як готовий VCU «з коробки». | **1.47" IPS ST7789 (172×320)** + LVGL 8.4 ([офіційна Wiki](https://docs.waveshare.com/wiki/ESP32-C6-LCD-1.47)). Компактний референсний дисплей на кермо (або власний дисплей по відкритому CAN). |

---

## Архітектура системи

```text
[ Display (ESP32-C6) ] ◄── CAN 500k (11-bit) ──► [ Lower VCU (ESP32-S3) ] ◄── CAN 500k (29-bit) ──► [ VESC ]
  ST7789 172×320 LVGL                              500 Гц контур тяги                                тяга / рекуп
  Газ/Гальмо 12-біт ADC                            GPS, RTC DS3231, BME280, BMI160
  VEML7700 + BME280 (I2C)                          PAS, датчик швидкості, світло/стоп/повороти
  Кнопки MODE/+/-, IGN_LATCH                       SD-логи (CSV), BLE GATT v4, Wi-Fi Portal/STA, OTA
```

- **`lower/`** — прошивка нижнього контролера VCU (**`ESP32-S3-N16R8`**, ESP-IDF 5.5).
- **`display/`** — референсна прошивка кермового дисплея HMI (**Waveshare ESP32-C6-LCD-1.47**, ESP-IDF 5.5 + LVGL 8.4).
- **`proto/ebiketerm_proto/`** — спільний header-only компонент: канонічні CAN ID (`0x001..0x4FF`), pack/unpack-хелпери, `SETTINGS_WR`, VESC CAN парсери.
- **`edition/ebt_edition/`** — модульний шар редакції (Community Edition за замовчуванням; підтримує зовнішні overlay-компоненти через `EBT_OVERLAY_DIR`).
- **`android/`** — **ebiketerm Companion** (Kotlin + Jetpack Compose + Nordic BLE).
- **`3D/`** — 3D-моделі корпусів дисплея (`v2`) та GPS-модуля (`NEO-6M`).
- **`tools/`** — консольний TUI-флешер/монітор (`flash_bike.py`) та генератор іконок (`gen_brake_turn_icons.py`).
- **`scripts/`** — скрипти локальної збірки, версіонування, генерації кириличних шрифтів та перевірки секретів.

---

## Документація

- **[docs/QUICK_START.md](docs/QUICK_START.md)** — **покроковий швидкий старт** (залізо, прошивка, VESC Tool, парування Android App, налаштування під велосипед або самокат)
- [docs/STATUS.md](docs/STATUS.md) — актуальний технічний опис архітектури, реалізованих підсистем та інваріантів
- [docs/pinout.md](docs/pinout.md) — повна розпіновка згідно з версіями схем **1.9** ([Lower](docs/schematic/Main%20PCB%28new%2C%20lower%29.png), [крос-плата](docs/schematic/Commutation%20PCB%2BLight%20SW.png), [Display](docs/schematic/C6-LCD-147%20miniterm.png)) та кабелів Julet
- [docs/can_message_catalog.md](docs/can_message_catalog.md) — каталог CAN-повідомлень (`VESC`, `Lower ↔ Display`, резерви `T-Box` і `BMS`)
- [docs/CALIBRATION.md](docs/CALIBRATION.md) — покрокове калібрування ручок газу та електрогальма
- [docs/FLASHER_TUI_GUIDE.md](docs/FLASHER_TUI_GUIDE.md) — довідник TUI-флешера `tools/flash_bike.py`
- [docs/UNDERGLOW_SPEC.md](docs/UNDERGLOW_SPEC.md) — специфікація адресної підсвітки WS2812

---

## Швидка збірка (ESP-IDF ≥ 5.5)

```bash
# Активуйте ESP-IDF (встановіть IDF_PATH та виконайте export.sh / export.ps1)

# 1. Lower (ESP32-S3)
cd lower   && idf.py set-target esp32s3 && idf.py build

# 2. Display (ESP32-C6)
cd display && idf.py set-target esp32c6 && idf.py build
```

Для уже прошитих плат оновлюйте лише app-розділ (`0x20000`) або через Wi-Fi/CAN OTA (`/ota`), щоб зберегти NVS (одометр, калібрування, прив'язку VESC).

### Перевірені контролери (VESC)
CAN `500 кбіт/с`. У VESC Tool виставити:
- **App to Use:** `No App` *(єдине джерело команд тяги — Lower по CAN)*
- **VESC ID:** `91` *(або синхронізувати з `VESC_NODE_ID` у `lower/main/config.h`; не використовувати `100`)*
- **CAN Status Messages:** увімкнути `STATUS 1` (50 Гц), `STATUS 2..5` (5–10 Гц)

| Контролер | Прошивка VESC | `mcconf` Signature | Статус |
|---|---|---|---|
| **Flipsky 75100 v2** | **`6.02`** | `0x2E43A161` | ✅ Повна підтримка (ліміти + FW) |
| **Spintend Ubox Single 100V** (`UBOX_SINGLE_100`) | **`6.05`** | `0x3F829CF7` | ✅ Повна підтримка (активний байк) |
| Інші контролери (`6.06` / `7.00` тощо) | будь-яка 6.x / 7.x | див. `/vesc` | 🟡 Базова CAN-їзда й телеметрія OK; запис `COMM_SET_MCCONF`/FW безпечно заблоковано до додавання профілю (HEX-дамп доступний на **`/vesc`** та **`/api/vesc/dump.txt`**) |

---

## TODO / Дорожня карта

- [x] **PAS напрям (`FWD`/`REV`):** підтримка **3-провідних Hall-effect датчиків PAS** із конфігурованим детектором напряму за `Duty_H%` (налаштування на `/`, живий тест на `/pas`).
- [ ] **PAS assist v2:** повноцінний алгоритм допомоги (PAS assist) із незалежними рівнями.
- [ ] **Blackbox-логи:** високочастотні SD-логи (`20–50 Гц`, `bb_*.csv`) для точного тюнінгу рамп і лімітів.
- [ ] **OTA з пристрою (Wi-Fi STA):** перевірка та оновлення прошивки напряму з меню дисплея (`stable` ↔ `dev`).
- [ ] **Круїз-контроль (`Standby / Re-arm`):** утримання швидкості з безпечним скиданням по газу/гальму.
- [ ] **Android Companion App:** ревізія UI/UX, вбудовані графіки та перегляд CSV-логів поїздок.
- [ ] **Калібрування горизонту IMU (`BMI160`):** Roll/Pitch у телеметрії та логах.
- [ ] **Світлотехніка та Underglow:** динамічні ефекти WS2812 ([UNDERGLOW_SPEC.md](docs/UNDERGLOW_SPEC.md)) і передня стрічка на кермі (`GPIO8`).
- [ ] **Безпека та локалізація:** опціональний пароль адміна на портал / SSH, централізована таблиця i18n (`EN`/`UA`).
- [ ] **Екосистема `T-Box`, `BMS` і компас:** підтримка кадрів `0x300..0x410` та 9-DOF магнітометр (`GY-BMX160`) на шині керма.

---

## Гілки
- **`stable`** — перевірені стабільні релізи.
- **`dev`** — активна розробка та нові функції.

## Ліцензія (License)
- **Програмне забезпечення та прошивки:** [GNU General Public License v3.0](LICENSE) (GPL-3.0)
- **Апаратне забезпечення, схеми та плати:** [CERN Open Hardware Licence Version 2 - Strongly Reciprocal](https://cern-ohl.web.cern.ch/) (CERN-OHL-S v2)
- **Участь у розробці:** див. [CONTRIBUTING.md](CONTRIBUTING.md)
