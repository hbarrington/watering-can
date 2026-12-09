idf_component_register(SRCS "water_control.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES relay_controller esp_timer)
