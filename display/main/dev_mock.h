#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_link.h"

#ifdef __cplusplus
extern "C" {
#endif

// Чи активний режим симуляції / мок-даних
bool dev_mock_is_active(void);

// Чи увімкнено тест переповнення статус-бару (усі іконки одночасно)
bool dev_mock_statbar_all(void);

// Застосовує мок-значення до структури rx
void dev_mock_apply(DisplayRxData &rx);

// Періодичний тік симулятора (рух, прискорення, пульсація PAS, гальмування)
void dev_mock_tick(void);

// Обробник текстових команд із serial-консолі (повертає true, якщо команда оброблена)
bool dev_mock_handle_cmd(const char *cmd);

#ifdef __cplusplus
}
#endif
