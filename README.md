# ebiketerm — CAN-гілка (двоплатна архітектура)

Монорепо з двома прошивками ESP-IDF + спільним протоколом.

```
lower/    ESP-IDF проєкт, ESP32-S3  — нижній контролер (VCU): VESC по CAN,
          датчики, логи, світло, шлюз телеметрії
display/  ESP-IDF проєкт, ESP32-C6  — екран/HMI: LVGL UI, кнопки, CAN-клієнт
proto/    спільний header-only компонент: CAN ID, pack/unpack, enum'и, VESC-парсери
docs/     каталог CAN-повідомлень, гайд міграції
```

Обидві програми інклюдять `proto/ebiketerm_proto` через `EXTRA_COMPONENT_DIRS`.

## Збірка
```
cd lower   && idf.py set-target esp32s3 && idf.py build flash monitor
cd display && idf.py set-target esp32c6 && idf.py build flash monitor
```
Один ESP-IDF (>=5.2) збирає обидва таргети. Таргет зберігається в `sdkconfig`
кожного проєкту окремо — конфліктів нема.

## VESC
Тестовий стенд: Flipsky 75100 v2, FW 6.02. CAN @500k

## Ліцензія (License)
- **Програмне забезпечення та прошивки:** [GNU General Public License v3.0](LICENSE) (GPL-3.0)
- **Апаратне забезпечення, схеми та плати:** [CERN Open Hardware Licence Version 2 - Strongly Reciprocal](https://cern-ohl.web.cern.ch/) (CERN-OHL-S v2)
