#include "wifi_manager.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"

#define WIFI_MANAGER_TAG "WIFI_MANAGER"

static void wifi_reconnect_timer_callback(void *arg) {
    ESP_LOGI(WIFI_MANAGER_TAG, "WiFi reconnect timer triggered, attempting connection...");
    esp_wifi_connect();
}


static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_connected = false;
        wifi_event_sta_disconnected_t* disconnected = (wifi_event_sta_disconnected_t*) event_data;

        ESP_LOGI(WIFI_MANAGER_TAG, "WiFi disconnected, reason: %d", disconnected->reason);

        // Only retry for certain disconnection reasons
        if (disconnected->reason == WIFI_REASON_ASSOC_LEAVE ||
            disconnected->reason == WIFI_REASON_AUTH_EXPIRE ||
            disconnected->reason == WIFI_REASON_CONNECTION_FAIL ||
            disconnected->reason == WIFI_REASON_NO_AP_FOUND ||
            disconnected->reason == WIFI_REASON_ASSOC_FAIL) {

            if (wifi_retry_count < WIFI_MAX_RETRY) {
                wifi_retry_count++;
                int delay_ms = WIFI_RETRY_DELAY_MS * wifi_retry_count;  // Exponential backoff
                ESP_LOGI(WIFI_MANAGER_TAG, "WiFi retry %d/%d in %d ms", wifi_retry_count, WIFI_MAX_RETRY, delay_ms);

                // Start timer for delayed reconnection
                esp_timer_start_once(wifi_reconnect_timer, delay_ms * 1000);
            } else {
                ESP_LOGE(WIFI_MANAGER_TAG, "WiFi max retries exceeded, giving up");
                wifi_retry_count = 0;
            }
        } else {
            // For other reasons (like roaming), reset retry count and try immediately
            wifi_retry_count = 0;
            ESP_LOGI(WIFI_MANAGER_TAG, "WiFi disconnected for non-retry reason, attempting immediate reconnect");
            esp_timer_start_once(wifi_reconnect_timer, 1000000);  // 1 second delay
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(WIFI_MANAGER_TAG, "WiFi connected to AP");
        wifi_retry_count = 0;  // Reset retry count on successful connection
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(WIFI_MANAGER_TAG, "WiFi connected, IP:" IPSTR, IP2STR(&event->ip_info.ip));
        wifi_connected = true;
        // Start weather timer when WiFi is connected
        ESP_LOGI(WIFI_MANAGER_TAG, "Starting weather timer with %d ms interval", WEATHER_UPDATE_INTERVAL_MS);
        esp_err_t err = esp_timer_start_periodic(weather_timer, WEATHER_UPDATE_INTERVAL_MS * 1000);
        if (err != ESP_OK) {
            ESP_LOGE(WIFI_MANAGER_TAG, "Failed to start weather timer: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(WIFI_MANAGER_TAG, "Weather timer started successfully");
            // Fetch weather data immediately when WiFi connects
            fetch_weather_data();
        }
    }
}

