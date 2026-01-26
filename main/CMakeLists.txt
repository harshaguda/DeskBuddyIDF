idf_component_register(SRCS 
                        "ble_ancs_demo.cpp" 
                        "ble_ancs.c" 
                        "display.cpp" 
                        "ui_comp_hook.c" 
                        "ui_helpers.c" 
                        "ui_Screen1.c" 
                        "ui.c" 
                        "log_wrapper.c"
                        "apple_media_service.cpp"
                    REQUIRES log
                    PRIV_REQUIRES bt nvs_flash TFT_eSPI FT6336U_CTP_Controller
                    INCLUDE_DIRS "." "../include")

target_link_libraries(${COMPONENT_LIB} PRIVATE "-Wl,--undefined=__wrap_esp_log_write")
target_link_libraries(${COMPONENT_LIB} PRIVATE "-Wl,--undefined=__wrap_esp_log_writev")
