idf_component_register(
    SRCS
        "main.cpp"
        "can_link.cpp"
        "controls.cpp"
        "screensaver.cpp"
        # --- ПЕРЕНОС: розкоментуй після переробки під 172x320 / C6 ---
         #"ui_app.cpp"
        "ui.cpp"
        "screenshot.cpp"
        "dev_mock.cpp"
        "can_ota.cpp"
        "display_lcd.cpp"
        "font_speed_76.c"
        "font_montserrat_cyr_10.c"
        "font_montserrat_cyr_12.c"
        "font_montserrat_cyr_14.c"
        "font_montserrat_cyr_16.c"
        "font_montserrat_cyr_20.c"
        "ws2812.cpp"
        "veml7700.cpp"
    INCLUDE_DIRS "."
     REQUIRES ebiketerm_proto ebt_edition driver esp_timer esp_lcd lvgl esp_lvgl_port esp_adc nvs_flash app_update led_strip)
