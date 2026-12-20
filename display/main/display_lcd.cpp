#include "display_lcd.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_vendor.h"   // esp_lcd_new_panel_st7789
#include "esp_err.h"
#include "config.h"

#define LCD_HOST     SPI2_HOST
#define LCD_PCLK_HZ  (40 * 1000 * 1000)

void lcd_init(esp_lcd_panel_handle_t *panel, esp_lcd_panel_io_handle_t *io)
{
    // --- SPI-шина ---
    spi_bus_config_t bus = {};
    bus.mosi_io_num     = DISP_LCD_MOSI;
    bus.miso_io_num     = -1;
    bus.sclk_io_num     = DISP_LCD_SCLK;
    bus.quadwp_io_num   = -1;
    bus.quadhd_io_num   = -1;
    bus.max_transfer_sz = DISP_LCD_HRES * 80 * (int)sizeof(uint16_t);
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    // --- IO-канал панелі (SPI) ---
    esp_lcd_panel_io_spi_config_t io_cfg = {};
    io_cfg.cs_gpio_num       = DISP_LCD_CS;
    io_cfg.dc_gpio_num       = DISP_LCD_DC;
    io_cfg.spi_mode          = 0;
    io_cfg.pclk_hz           = LCD_PCLK_HZ;
    io_cfg.trans_queue_depth = 10;
    io_cfg.lcd_cmd_bits      = 8;
    io_cfg.lcd_param_bits    = 8;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, io));

    // --- Панель ST7789 ---
    esp_lcd_panel_dev_config_t pcfg = {};
    pcfg.reset_gpio_num = DISP_LCD_RST;
    pcfg.rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB;
    pcfg.bits_per_pixel = 16;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(*io, &pcfg, panel));

    esp_lcd_panel_reset(*panel);
    esp_lcd_panel_init(*panel);
    esp_lcd_panel_invert_color(*panel, true);     // ST7789 зазвичай так
    esp_lcd_panel_set_gap(*panel, 34, 0);         // офсет панелі 172x320
    esp_lcd_panel_disp_on_off(*panel, true);
    gpio_set_level((gpio_num_t)DISP_LCD_BL, 1);   // підсвітка on
}
