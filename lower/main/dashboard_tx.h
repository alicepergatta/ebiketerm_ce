#pragma once
// Періодична віддача телеметрії на DISPLAY (кадри 0x100..0x10E).
void dashboard_tx_start(void);
void dashboard_tx_pause(bool pause); // пауза передачі телеметрії на час OTA
