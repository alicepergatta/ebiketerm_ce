idf_component_register(
    SRCS
        "main.cpp"
        "ebike_data.cpp"
        "speed_sensor.cpp"
        "pas_sensor.cpp"
        "can_link.cpp"
        "dashboard_tx.cpp"
        "rtc_ds3231.cpp"
        "sd_storage.cpp"
        "gps.cpp"
        "vesc_id.cpp"
        "portal.cpp"
        "ota_mgr.cpp"
        "ws2812.cpp"
        "i2c_bus.cpp"
        "bme280.cpp"
        "bmi160.cpp"
        "sys_metrics.cpp"
        "cli_console.cpp"
        "ble_server.cpp"
        "disp_snap.cpp"
    INCLUDE_DIRS "."
        REQUIRES ebiketerm_proto ebt_edition driver esp_timer nvs_flash esp_adc
             fatfs sdmmc esp_driver_sdmmc
             esp_wifi esp_http_server esp_netif esp_event app_update led_strip console bt)
