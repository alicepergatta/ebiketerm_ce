#include "screenshot.h"
#include "config.h"
#include "esp_lvgl_port.h"
#include <stdio.h>
#include <string.h>

static lv_disp_t *s_disp = NULL;
static void (*s_orig_flush_cb)(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map) = NULL;
static volatile bool s_capture_active = false;

static const char B64_CHARS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void print_base64(const uint8_t *data, size_t len)
{
    char out_buf[76];
    size_t i = 0;
    while (i < len) {
        size_t chunk = (len - i >= 48) ? 48 : (len - i);
        size_t o = 0;
        for (size_t j = 0; j < chunk; j += 3) {
            uint32_t b0 = data[i + j];
            uint32_t b1 = (j + 1 < chunk) ? data[i + j + 1] : 0;
            uint32_t b2 = (j + 2 < chunk) ? data[i + j + 2] : 0;
            uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

            out_buf[o++] = B64_CHARS[(triple >> 18) & 0x3F];
            out_buf[o++] = B64_CHARS[(triple >> 12) & 0x3F];
            out_buf[o++] = (j + 1 < chunk) ? B64_CHARS[(triple >> 6) & 0x3F] : '=';
            out_buf[o++] = (j + 2 < chunk) ? B64_CHARS[triple & 0x3F] : '=';
        }
        out_buf[o++] = '\n';
        out_buf[o] = '\0';
        fputs(out_buf, stdout);
        i += chunk;
    }
}

static void screenshot_flush_hook(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    // Обов'язково передаємо в рідний драйвер панелі для виводу на реальний LCD
    if (s_orig_flush_cb) {
        s_orig_flush_cb(drv, area, color_map);
    }

    if (s_capture_active && color_map) {
        int w = area->x2 - area->x1 + 1;
        int h = area->y2 - area->y1 + 1;
        size_t bytes = (size_t)w * h * sizeof(lv_color_t);

        printf("BAND:%d,%d,%d,%d\n", area->x1, area->y1, area->x2, area->y2);
        print_base64((const uint8_t *)color_map, bytes);
        fflush(stdout);
    }
}

void screenshot_init(lv_disp_t *disp)
{
    s_disp = disp;
    if (disp && disp->driver && disp->driver->flush_cb != screenshot_flush_hook) {
        s_orig_flush_cb = disp->driver->flush_cb;
        disp->driver->flush_cb = screenshot_flush_hook;
    }
}

void screenshot_capture(void)
{
    if (!s_disp) {
        printf("[SCREENSHOT] Помилка: дисплей не ініціалізовано\n");
        fflush(stdout);
        return;
    }

    lvgl_port_lock(0);

    printf("\n---BEGIN SCREENSHOT W:%d H:%d FMT:RGB565---\n", DISP_LCD_HRES, DISP_LCD_VRES);
    fflush(stdout);

    s_capture_active = true;

    // Інвалідуємо поточний активний екран
    lv_obj_invalidate(lv_scr_act());

    // Синхронно форсуємо перемальовку всіх смуг прямо зараз
    lv_refr_now(s_disp);

    s_capture_active = false;

    printf("---END SCREENSHOT---\n");
    fflush(stdout);

    lvgl_port_unlock();
}
