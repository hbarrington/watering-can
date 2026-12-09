idf_component_register(SRCS "web_api.c"
                       INCLUDE_DIRS "include"
                       REQUIRES light_state light_schedule dht11
                       PRIV_REQUIRES esp_http_server esp_app_format json esp_timer http_json ota_http relay_controller)
