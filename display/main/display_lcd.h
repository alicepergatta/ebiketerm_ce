#pragma once
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

// Ініціалізація SPI-шини + панелі ST7789 (172x320).
// Повертає готові handle панелі та IO через вихідні параметри.
void lcd_init(esp_lcd_panel_handle_t *panel, esp_lcd_panel_io_handle_t *io);
