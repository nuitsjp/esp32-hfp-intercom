idf_component_register(SRCS "main.c" "relay.c" "panel.c" "control.c" "radio.c" "audio.c" "settings.c"
    PRIV_INCLUDE_DIRS "../generated"
    PRIV_REQUIRES bt nvs_flash esp_partition esp_timer esp_lcd esp_driver_spi esp_driver_gpio)
