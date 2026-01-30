#pragma once
#include "esp_log.h"
#include "esp_event.h"

static void wifi_reconnect_timer_callback(void *arg);
static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data);