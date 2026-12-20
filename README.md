# ebiketerm — Двохплатна CAN-система приладки для електровелосипедів на VESC

Відкритий проєкт (Community Edition) модульної двохплатної приладової панелі, VCU-контролера та Android Companion-застосунку для електровелосипедів і електросамокатів із контролером **VESC** по шині **CAN 500 кбіт/с**.

## Апаратні платформи

- **Lower (VCU):** цільова платформа — **`ESP32-S3-N16R8`** (16 МБ Flash + 8 МБ Octal PSRAM). Обрано спеціально із запасом обчислювальної потужності й пам'яті під одночасну роботу 500 Гц CAN-контуру тяги, Wi-Fi (AP/STA + HTTP/Telnet), BLE GATT, SD-логування, датчиків та майбутніх розширень.
- **Display (HMI):** поточний референсний код у `display/` написано під модуль **[Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm)** ([офіційна Wiki](https://docs.waveshare.com/wiki/ESP32-C6-LCD-1.47), 172×320 ST7789 + LVGL 8.4). Завдяки відкритому CAN-протоколу (`0x100..0x20E`) ви не прив'язані до цього екрана — можна легко зробити власний кастомний дисплей на будь-якому MCU й індикаторі: хоч на **VFD**, хоч на символьному **1602**, хоч на OLED / E-Ink.

## Архітектура системи

```text
[ Display (ESP32-C6) ] ◄── CAN 500k (11-bit) ──► [ Lower VCU (ESP32-S3) ] ◄── CAN 500k (29-bit) ──► [ VESC ]
  ST7789 172×320 LVGL                              500 Гц контур тяги                                тяга / рекуп
  Газ/Гальмо 12-біт ADC                            GPS, RTC DS3231, BME280, BMI160
  VEML7700 + BME280 (I2C)                          PAS, датчик швидкості, світло/стоп/повороти
  Кнопки MODE/+/-, IGN_LATCH                       SD-логи (CSV), BLE GATT v4, Wi-Fi Portal/STA, OTA
```

- **`lower/`** — прошивка нижнього контролера VCU (**`ESP32-S3-N16R8`**, ESP-IDF 5.5): 500 Гц контур керування тягою та обмеженнями режимів (струм, швидкість, ERPM, duty, Field Weakening, рекуперація, задній хід `MODE R`), датчики (`BME280`, `BMI160`, `DS3231 RTC`, `GPS UART`, `Wheel Hall`, `PAS` з осцилографом), світло/поворотники/стоп/гудок/WS2812, SD-логування, Wi-Fi Captive Portal + STA/Telnet `:23`, BLE GATT v4 та CAN OTA.
- **`display/`** — референсна прошивка кермового дисплея HMI (**[Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm)**, ESP-IDF 5.5 + LVGL 8.4): 30 Гц дашборд, 2-сторінковий `STATS`, меню налаштувань, `Version Info`, `Dev Menu`, інтерактивне калібрування газу/гальма/PAS, автояскравість (`VEML7700`), клімат на кермі (`BME280`), самопідхват живлення `IGN_LATCH`, оновлення по CAN OTA.
- **`proto/ebiketerm_proto/`** — спільний header-only компонент: канонічні CAN ID (`0x001..0x4FF`), pack/unpack-хелпери, `SETTINGS_WR`, VESC CAN парсери.
- **`edition/ebt_edition/`** — модульний шар редакції (Community Edition за замовчуванням; підтримує підключення зовнішніх overlay-компонентів через `EBT_OVERLAY_DIR`).
- **`android/`** — **ebiketerm Companion** (Kotlin + Jetpack Compose + Nordic BLE): жива телеметрія, налаштування, калібрування, синхронізація RTC, завантаження та аналіз SD-логів по Wi-Fi, PIN-парування.
- **`3D/`** — 3D-моделі корпусів дисплея (`v2`) та GPS-модуля (`NEO-6M`).
- **`tools/`** — консольний TUI-флешер/монітор (`flash_bike.py`) та генератор іконок (`gen_brake_turn_icons.py`).
- **`scripts/`** — скрипти локальної збірки, версіонування, генерації кириличних шрифтів та перевірки секретів.

## Документація

- [docs/STATUS.md](docs/STATUS.md) — актуальний технічний опис архітектури, реалізованих функцій, налаштувань і дорожньої карти
- [docs/pinout.md](docs/pinout.md) — повна розпіновка згідно з версіями схем **1.9** ([Lower](docs/schematic/Main%20PCB%28new%2C%20lower%29.png), [крос-плата](docs/schematic/Commutation%20PCB%2BLight%20SW.png), [Display](docs/schematic/C6-LCD-147%20miniterm.png)) та кабелів Julet
- [docs/can_message_catalog.md](docs/can_message_catalog.md) — каталог CAN-повідомлень (`VESC`, `Lower ↔ Display`, резерви `T-Box` і `BMS`)
- [docs/CALIBRATION.md](docs/CALIBRATION.md) — покрокове калібрування ручок газу та електрогальма
- [docs/FLASHER_TUI_GUIDE.md](docs/FLASHER_TUI_GUIDE.md) — довідник TUI-флешера `tools/flash_bike.py`
- [docs/UNDERGLOW_SPEC.md](docs/UNDERGLOW_SPEC.md) — специфікація адресної підсвітки WS2812

## Швидка збірка (ESP-IDF ≥ 5.5)

```bash
# Активуйте ESP-IDF (встановіть IDF_PATH та виконайте export.sh / export.ps1)

# 1. Lower (ESP32-S3)
cd lower   && idf.py set-target esp32s3 && idf.py build

# 2. Display (ESP32-C6)
cd display && idf.py set-target esp32c6 && idf.py build
```

Для уже прошитих плат оновлюйте лише app-розділ (`0x20000`) або через Wi-Fi/CAN OTA (`/ota`), щоб зберегти NVS (одометр, калібрування, прив'язку VESC).

### Вимоги до VESC
Протестовано на VESC FW 6.02 (CAN `500 кбіт/с`). У VESC Tool виставити:
- **App to Use:** `No App` *(єдине джерело команд тяги — Lower по CAN)*
- **CAN Status Messages:** увімкнути `STATUS 1` (50 Гц), `STATUS 2..5` (5–10 Гц)

## Гілки
- **`stable`** — перевірені стабільні релізи.
- **`dev`** — активна розробка та нові функції.

## Ліцензія (License)
- **Програмне забезпечення та прошивки:** [GNU General Public License v3.0](LICENSE) (GPL-3.0)
- **Апаратне забезпечення, схеми та плати:** [CERN Open Hardware Licence Version 2 - Strongly Reciprocal](https://cern-ohl.web.cern.ch/) (CERN-OHL-S v2)
- **Участь у розробці:** див. [CONTRIBUTING.md](CONTRIBUTING.md)
