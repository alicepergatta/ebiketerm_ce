#pragma once
// ============================================================================
//  ebiketerm — внутрішній CAN-протокол (standard 11-bit ID)
//  VESC говорить 29-bit extended ID -> колізій нема за побудовою.
//  Менший ID = вищий пріоритет на шині.
// ============================================================================
#define EBT_PROTO_VERSION  1

// Діапазони:
//   0x000-0x00F  аварійні / найвищий пріоритет
//   0x010-0x03F  LOWER  -> VESC(LispBM)  команди
//   0x040-0x06F  VESC(LispBM) -> LOWER   кастомна телеметрія
//   0x100-0x1FF  LOWER  -> DISPLAY       дані щитка
//   0x200-0x2FF  DISPLAY-> LOWER         ввід/команди
//   0x300-0x37F  T-BOX  -> LOWER / BUS   телематика, навігація (анти-РЕБ), команди, MDM-політики, OTA
//   0x380-0x3FF  LOWER  -> T-BOX         події (SOS/тривога/faults), ACK політик та OTA
//   0x400-0x4FF  BMS / AUX               розумна батарея, допоміжні актуатори (серва)
//   0x700-0x7FF  дебаг

#define EBT_ID_EMERGENCY     0x001

#define EBT_ID_PAS_CMD       0x010   // LOWER -> Lisp
#define EBT_ID_PAS_CFG       0x011   // LOWER -> Lisp
#define EBT_ID_VEH_STATE     0x012   // LOWER -> Lisp (швидкість для відсічки PAS)

#define EBT_ID_PAS_TELE      0x040   // Lisp  -> LOWER
#define EBT_ID_DASH_TIME     0x105   // LOWER -> DISPLAY, 1 Гц
#define EBT_ID_DASH_PRIMARY  0x100   // LOWER -> DISPLAY  (10-20 Гц)
#define EBT_ID_DASH_BATTERY  0x101   // LOWER -> DISPLAY  (2-5 Гц)
#define EBT_ID_DASH_TEMPS    0x102   // LOWER -> DISPLAY  (1-2 Гц)
#define EBT_ID_DASH_TRIP     0x103   // LOWER -> DISPLAY  (1 Гц)
#define EBT_ID_DASH_INDIC    0x104   // LOWER -> DISPLAY  (on-change + 2 Гц)
#define EBT_ID_DASH_MOTOR    0x106   // LOWER -> DISPLAY  (erpm/duty, 20 Гц)
#define EBT_ID_LOWER_VER     0x107   // LOWER -> DISPLAY  (handshake / версія білду)
#define EBT_ID_DASH_ENV      0x108   // LOWER -> DISPLAY  (t_amb, humidity, pressure, 1 Гц)
#define EBT_ID_CALIB_TELE    0x109   // LOWER -> DISPLAY  (сирий ADC газу/гальма для калібрування, 20 Гц)
#define EBT_ID_PULSE_TELE    0x10A   // LOWER -> DISPLAY  (імпульси колеса і PAS, 10 Гц)
#define EBT_ID_WIFI_IP       0x10B   // LOWER -> DISPLAY  (IPv4 STA + стан Wi-Fi STA, 1 Гц)
#define EBT_ID_LOWER_HB      0x10E   // LOWER -> DISPLAY  heartbeat (5 Гц)
#define EBT_ID_BT_PAIR_REQ   0x120   // LOWER -> DISPLAY  запит на BT сполучення (PIN, timeout)
#define EBT_ID_BT_DEV_NAME   0x121   // LOWER -> DISPLAY  ім'я пристрою BT (до 8 символів)
#define EBT_ID_BT_STATUS     0x122   // LOWER -> DISPLAY  статус BT (0=idle, 1=pairing, 2=ok, 3=fail, 4=off)
#define EBT_ID_OTA_CMD       0x1E0   // LOWER -> DISPLAY  OTA керування (start, commit, end, abort)
#define EBT_ID_OTA_DATA      0x1E1   // LOWER -> DISPLAY  OTA чанки даних у блоці
#define EBT_ID_SNAP_CMD      0x1E2   // LOWER -> DISPLAY  скріншот (START/ACK/NACK/ABORT) + дистанційні кнопки/mock

#define EBT_ID_BTN_EVENT     0x200   // DISPLAY -> LOWER  (on-event)
#define EBT_ID_USER_CMD      0x201   // DISPLAY -> LOWER  (on-event)
#define EBT_ID_THROTTLE_CMD  0x202   // DISPLAY -> LOWER (газ/DRIVE 12-біт), 500 Гц
#define EBT_ID_DRIVE_CMD     0x202   // DISPLAY -> LOWER (об'єднаний 12-біт газ+гальмо), 500 Гц
#define EBT_ID_SETTINGS_WR   0x203   // DISPLAY -> LOWER  (on-event)
#define EBT_ID_BRAKE_CMD     0x204   // DISPLAY -> LOWER (гальмо legacy), 500 Гц
#define EBT_ID_DISP_SENSORS  0x205   // DISPLAY -> LOWER (сенсори дисплея: lux, etc.), 1-2 Гц
#define EBT_ID_DISP_ENV      0x206   // DISPLAY -> LOWER (BME280 на кермі: t_amb, press, hum, flags), 1 Гц
#define EBT_ID_SCREEN_VER    0x207   // DISPLAY -> LOWER  (handshake / версія білду)
#define EBT_ID_SCREEN_HB     0x20E   // DISPLAY -> LOWER  heartbeat (5 Гц)
#define EBT_ID_BT_PAIR_RESP  0x220   // DISPLAY -> LOWER  відповідь на запит сполучення (ignore/disable)
#define EBT_ID_OTA_ACK       0x2E0   // DISPLAY -> LOWER  OTA підтвердження (ready, ack, nack, done)
#define EBT_ID_SNAP_META     0x2E1   // DISPLAY -> LOWER  метадані скріншота (BEGIN/COMMIT/END/ERR)
#define EBT_ID_SNAP_DATA     0x2E2   // DISPLAY -> LOWER  RLE-потік скріншота (seq + 7 Б)

// ---- T-Box (3-й CAN-вузол телематики, навігації й охорони; опціональний) ----
#define EBT_ID_TBOX_NAV_POS  0x300   // T-BOX -> BUS      валідовані координати (lat_e7, lon_e7), 1-2 Гц
#define EBT_ID_TBOX_NAV_META 0x301   // T-BOX -> BUS      UTC epoch, hdop, sats, fix_src, anti-spoof flags, 1 Гц
#define EBT_ID_TBOX_CMD      0x302   // T-BOX -> LOWER    команди: FIND_ME, ALARM, SOFT_LOCK, LIGHT, REBOOT
#define EBT_ID_TBOX_POLICY   0x303   // T-BOX -> BUS      MDM-профіль обмежень (BE overlay), 0.5 Гц + on-change
#define EBT_ID_TBOX_HB       0x30E   // T-BOX -> BUS      heartbeat (RSSI, net, резервна АКБ, охорона), 1 Гц
#define EBT_ID_TBOX_OTA_CMD  0x3E0   // T-BOX -> LOWER    CAN OTA керування (формат як 0x1E0)
#define EBT_ID_TBOX_OTA_DATA 0x3E1   // T-BOX -> LOWER    CAN OTA чанки даних (7 Б/кадр, 224 Б/блок)

#define EBT_ID_LOWER_EVENT   0x380   // LOWER -> T-BOX    події (boot, fault, SOS, alarm, cmd_ack)
#define EBT_ID_POLICY_ACK    0x381   // LOWER -> T-BOX    підтвердження активного профілю/блокування
#define EBT_ID_TBOX_OTA_ACK  0x3E2   // LOWER -> T-BOX    CAN OTA підтвердження (формат як 0x2E0)

// ---- BMS / AUX (резерв під розумну батарею та зовнішні серво/актуатори) ----
#define EBT_ID_BMS_PACK      0x400   // BMS   -> BUS      напруга пака, струм, SoC, min/max комірка (мВ)
#define EBT_ID_BMS_TEMPS     0x401   // BMS   -> BUS      температури BMS, балансування, захисти
#define EBT_ID_AUX_SERVO_CMD 0x410   // MASTER-> AUX      рульова рейка / серва (-1000..+1000) + aux1
