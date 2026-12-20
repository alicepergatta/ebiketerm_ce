#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Ініціалізує та запускає інтерактивну налагоджувальну консоль (REPL на CORE 0).
 * Забезпечує безпечне керування, читання живої телеметрії та діагностику.
 */
void cli_console_start(void);

#ifdef __cplusplus
}
#endif
