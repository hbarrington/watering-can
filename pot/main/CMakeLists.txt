idf_component_register(SRCS "main.c" "eth_bringup.c"
                       INCLUDE_DIRS "."
                       REQUIRES moisture_sensor ds18b20 pot_api mdns_setup relay_controller heat_control water_control ota_http
                       PRIV_REQUIRES esp_netif esp_driver_gpio esp_eth nvs_flash esp_event spi_flash)
