idf_component_register(SRCS "STA.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES esp_wifi esp_event esp_netif esp_timer nvs_flash esp_tinyusb)
