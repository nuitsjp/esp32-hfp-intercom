idf_component_register(SRCS "relay.c"
    PRIV_REQUIRES bt nvs_flash esp_timer esp_driver_gpio esp_driver_uart spi_flash app_update esp_lcd)
