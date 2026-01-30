idf_component_register(SRCS 
                        "display.cpp" 
                        "deskbuddy.cpp"
                        "sht41.cpp"
                        "ble_apple.cpp"
                        "ble_ancs.c"
                        
                    REQUIRES log UI lvgl__lvgl
                    PRIV_REQUIRES bt nvs_flash TFT_eSPI FT6336U_CTP_Controller
                    INCLUDE_DIRS "." "../include")

target_link_libraries(${COMPONENT_LIB} PRIVATE "-Wl,--undefined=__wrap_esp_log_write")
target_link_libraries(${COMPONENT_LIB} PRIVATE "-Wl,--undefined=__wrap_esp_log_writev")
