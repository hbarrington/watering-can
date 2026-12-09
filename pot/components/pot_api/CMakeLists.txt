idf_component_register(SRCS "pot_api.c"
                       INCLUDE_DIRS "include"
                       REQUIRES moisture_sensor ds18b20
                       PRIV_REQUIRES http_json esp_http_server esp_app_format esp_timer heat_control water_control ota_http)
