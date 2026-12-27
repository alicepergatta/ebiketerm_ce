#pragma once
#include <stdint.h>
struct EbikeLive;
// Періодична віддача телеметрії на DISPLAY (кадри 0x100..0x10E).
void dashboard_tx_start(void);
void dashboard_tx_pause(bool pause); // пауза передачі телеметрії на час OTA
// Єдиний розрахунок коду несправності (0=OK, 5=FET, 6=MOT, 100=NO_VESC, 101=SPD_SENS, 102=NO_SD, 103=SD_ERR)
uint8_t system_get_fault_code(const EbikeLive &live);
