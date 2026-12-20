#include "ws2812.h"
#include "config.h"
#include "led_strip.h"
#include "esp_log.h"

static const char *TAG = "WS2812";
static led_strip_handle_t s_strip = NULL;

esp_err_t ws2812_init(void) {
    led_strip_config_t strip_config = {};
    strip_config.strip_gpio_num = DISP_RGB_LED;
    strip_config.max_leds = 1;
    strip_config.led_pixel_format = LED_PIXEL_FORMAT_GRB;
    strip_config.led_model = LED_MODEL_WS2812;
    strip_config.flags.invert_out = false;

    led_strip_rmt_config_t rmt_config = {};
    rmt_config.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_config.resolution_hz = 10 * 1000 * 1000; // 10MHz
    rmt_config.mem_block_symbols = 0;
    rmt_config.flags.with_dma = false;

    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init WS2812 on GPIO %d: %s", DISP_RGB_LED, esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "WS2812 initialized on GPIO %d", DISP_RGB_LED);
    return ESP_OK;
}

esp_err_t ws2812_set_color(uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip) return ESP_ERR_INVALID_STATE;
    esp_err_t err = led_strip_set_pixel(s_strip, 0, r, g, b);
    if (err == ESP_OK) {
        err = led_strip_refresh(s_strip);
    }
    return err;
}

esp_err_t ws2812_clear(void) {
    if (!s_strip) return ESP_ERR_INVALID_STATE;
    return led_strip_clear(s_strip);
}
