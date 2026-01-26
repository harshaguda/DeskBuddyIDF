idf_component_register(SRCS 
                        "ble_ancs_demo.cpp" 
                        "ble_ancs.c" 
                        "display.cpp" 
                        "log_wrapper.c"
                        "apple_media_service.cpp"
                    REQUIRES log UI lvgl__lvgl
                    PRIV_REQUIRES bt nvs_flash TFT_eSPI FT6336U_CTP_Controller
                    INCLUDE_DIRS "." "../include")

target_link_libraries(${COMPONENT_LIB} PRIVATE "-Wl,--undefined=__wrap_esp_log_write")
target_link_libraries(${COMPONENT_LIB} PRIVATE "-Wl,--undefined=__wrap_esp_log_writev")
