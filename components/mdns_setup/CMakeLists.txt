idf_component_register(SRCS "mdns_setup.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_netif mdns)
