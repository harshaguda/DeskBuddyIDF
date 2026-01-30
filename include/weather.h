#pragma once
#include "esp_log.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"

esp_err_t _http_event_handler(esp_http_client_event_t *evt);
void fetch_weather_data();
static void weather_timer_callback(void *arg);