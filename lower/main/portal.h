#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Captive portal на НИЗУ (ESP32-S3): WiFi SoftAP + HTTP-сервер.
// Вмикається/вимикається з меню дисплея (CAN 0x203, ключ EBT_SET_PORTAL).
//
// Кроки:
//   2 (цей) — AP піднімається, віддає сторінку статусу.
//   3       — форма налаштувань + NVS + кнопка "Зберегти та вимкнути".
//   4       — captive-DNS (сторінка сама вискакує).
//
// WiFi-стек пінимо на CORE 0, drive_ctrl_task лишається на CORE 1 —
// щоб бурсти радіо не чіпали реалтайм-контур тяги (200 Гц).

void portal_start(void);   // підняти AP + HTTP (ідемпотентно)
void portal_stop(void);    // погасити (ідемпотентно)
bool portal_is_up(void);   // чи піднятий зараз

// Домашній Wi-Fi STA (Dev-режим для бездротового дебагу та OTA по LAN)
void wifi_sta_start(void);
void wifi_sta_stop(void);
bool wifi_sta_is_up(void);
bool wifi_sta_has_ip(void);
void wifi_sta_get_ip(uint8_t out_ip[4]);
void wifi_sta_set_creds(const char *ssid, const char *pass);
void wifi_sta_get_ssid(char *out_ssid, size_t out_sz);

// Асинхронні запити (реалізовано в can_link.cpp)
void wifi_sta_request_start(void);
void wifi_sta_request_stop(void);
bool wifi_sta_active(void);
bool wifi_sta_keep_enabled(void);
void wifi_sta_set_keep(bool en);

// true, поки радіо в ПЕРЕХІДНОМУ стані (старт/стоп PHY). Саме тут виникають
// струмові кидки, що наводяться на CAN. Драйв на цей час перестає слати у VESC,
// щоб TEC не набігав (тяга в порталі й так заблокована).
bool portal_radio_settling(void);

// Запит "погасити портал" з веб-форми ("Зберегти та вимкнути").
// Асинхронний: HTTP-хендлер не можна блокувати на esp_wifi_stop, та й відповідь
// клієнту треба віддати ДО того, як радіо зникне. Реалізовано в can_link.cpp:
// скидає прапорець порталу (він же летить наверх у 0x104 -> меню самосинхронізується)
// і будить portal_apply_task.
void portal_request_stop(void);
