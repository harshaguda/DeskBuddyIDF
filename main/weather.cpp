
#include "weather.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "lvgl.h"
#include "ui.h"
#define WEATHER_TAG "WEATHER"
// Weather API functions
esp_err_t _http_event_handler(esp_http_client_event_t *evt) {
    static char *output_buffer;  // Buffer to store response of http request from event handler
    static int output_len;       // Stores number of bytes read
    switch(evt->event_id) {
        case HTTP_EVENT_ERROR:
            ESP_LOGD(WEATHER_TAG, "HTTP_EVENT_ERROR");
            break;
        case HTTP_EVENT_ON_CONNECTED:
            ESP_LOGD(WEATHER_TAG, "HTTP_EVENT_ON_CONNECTED");
            output_len = 0;  // Reset length for new request
            break;
        case HTTP_EVENT_HEADER_SENT:
            ESP_LOGD(WEATHER_TAG, "HTTP_EVENT_HEADER_SENT");
            break;
        case HTTP_EVENT_ON_HEADER:
            ESP_LOGD(WEATHER_TAG, "HTTP_EVENT_ON_HEADER, key=%s, value=%s", evt->header_key, evt->header_value);
            break;
        case HTTP_EVENT_ON_DATA:
            ESP_LOGD(WEATHER_TAG, "HTTP_EVENT_ON_DATA, len=%d", evt->data_len);
            /*
             *  Check for chunked encoding is added as the URL for chunked encoding used in this example returns binary data.
             *  However, event handler can also be used in case chunked encoding is used.
             */
            if (!esp_http_client_is_chunked_response(evt->client)) {
                // If user_data buffer is configured, copy the response into the buffer
                if (evt->user_data) {
                    memcpy((char*)evt->user_data + output_len, evt->data, evt->data_len);
                    output_len += evt->data_len;
                } else {
                    if (output_buffer == NULL) {
                        output_buffer = (char *) malloc(esp_http_client_get_content_length(evt->client));
                        output_len = 0;
                        if (output_buffer == NULL) {
                            ESP_LOGE(WEATHER_TAG, "Failed to allocate memory for output buffer");
                            return ESP_FAIL;
                        }
                    }
                    memcpy(output_buffer + output_len, evt->data, evt->data_len);
                }
                output_len += evt->data_len;
            }
            break;
        case HTTP_EVENT_ON_FINISH:
            ESP_LOGD(WEATHER_TAG, "HTTP_EVENT_ON_FINISH");
            // Null terminate the buffer if user_data was provided
            if (evt->user_data) {
                ((char*)evt->user_data)[output_len] = '\0';
            }
            if (output_buffer != NULL) {
                // Response is accumulated in output_buffer. Uncomment the below line to print the accumulated response.
                // ESP_LOG_BUFFER_HEX(WEATHER_TAG, output_buffer, output_len);
                free(output_buffer);
                output_buffer = NULL;
            }
            output_len = 0;
            break;
        case HTTP_EVENT_REDIRECT:
            ESP_LOGD(WEATHER_TAG, "HTTP_EVENT_REDIRECT");
            break;
        case HTTP_EVENT_DISCONNECTED:
            ESP_LOGI(WEATHER_TAG, "HTTP_EVENT_DISCONNECTED");
            int mbedtls_err = 0;
            esp_err_t err = esp_http_client_get_and_clear_last_tls_error(evt->client, &mbedtls_err, NULL);
            if (err != 0) {
                ESP_LOGI(WEATHER_TAG, "Last esp error code: 0x%x", err);
                ESP_LOGI(WEATHER_TAG, "Last mbedtls failure: 0x%x", mbedtls_err);
            }
            if (output_buffer != NULL) {
                free(output_buffer);
                output_buffer = NULL;
            }
            output_len = 0;
            break;
    }
    return ESP_OK;
}

void fetch_weather_data() {
    ESP_LOGI(WEATHER_TAG, "fetch_weather_data() called");
    if (!wifi_connected) {
        ESP_LOGW(WEATHER_TAG, "WiFi not connected, skipping weather update");
        return;
    }

    char url[256];
    snprintf(url, sizeof(url), "http://api.openweathermap.org/data/2.5/weather?q=%s&appid=%s&units=metric", WEATHER_CITY, WEATHER_API_KEY);

    ESP_LOGI(WEATHER_TAG, "Fetching weather data from: %s", url);

    // Buffer to store the HTTP response
    static char response_buffer[4096];
    memset(response_buffer, 0, sizeof(response_buffer));

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = _http_event_handler,
        .buffer_size = 2048,
        .user_data = response_buffer,  // Pass buffer to event handler
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_err_t err = esp_http_client_perform(client);
    int status_code = 0;

    if (err == ESP_OK) {
        status_code = esp_http_client_get_status_code(client);
        ESP_LOGI(WEATHER_TAG, "HTTP GET Status = %d", status_code);

        if (status_code == 200) {
            // The response should now be in response_buffer via the event handler
            ESP_LOGI(WEATHER_TAG, "Weather API Response: %s", response_buffer);

            // Parse weather details from JSON
            char *temp_start = strstr(response_buffer, "\"main\":{\"temp\":");
            char *name_start = strstr(response_buffer, "\"name\":\"");
            char *desc_start = strstr(response_buffer, "\"weather\":");
            char *wind_start = strstr(response_buffer, "\"wind\":{\"speed\":");

            // Extract city name first (non-destructive)
            char city[50] = "Unknown";
            if (name_start) {
                name_start += 8; // Skip "name":"
                char *name_end = strstr(name_start, "\"");
                if (name_end && (name_end - name_start) < sizeof(city)) {
                    strncpy(city, name_start, name_end - name_start);
                    city[name_end - name_start] = '\0';
                }
            }

            // Extract wind speed first (non-destructive)
            float wind_speed = 0.0f;
            if (wind_start) {
                wind_start += 16; // Skip "wind":{"speed":
                char *wind_end = strstr(wind_start, ",");
                if (wind_end) {
                    char wind_str[20];
                    size_t len = wind_end - wind_start;
                    if (len < sizeof(wind_str)) {
                        strncpy(wind_str, wind_start, len);
                        wind_str[len] = '\0';
                        wind_speed = atof(wind_str);
                    }
                }
            }

            // Extract weather description (non-destructive)
            char description[50] = "Unknown";
            if (desc_start) {
                // Find the description field within the weather array
                char *desc_field = strstr(desc_start, "\"description\":\"");
                if (desc_field) {
                    desc_field += 14; // Skip "description":"
                    char *desc_end = strstr(desc_field, "\"");
                    if (desc_end && (desc_end - desc_field) < sizeof(description)) {
                        strncpy(description, desc_field, desc_end - desc_field);
                        description[desc_end - desc_field] = '\0';
                    }
                }
            }

            // Extract temperature from main object
            float temp_value = 0.0f;
            if (temp_start) {
                temp_start += 15; // Skip "main":{"temp":
                char *temp_end = strstr(temp_start, ",");
                if (temp_end) {
                    char temp_str[20];
                    size_t len = temp_end - temp_start;
                    if (len < sizeof(temp_str)) {
                        strncpy(temp_str, temp_start, len);
                        temp_str[len] = '\0';
                        temp_value = atof(temp_str);
                        outdoor_temperature = temp_value;
                    }
                }
            }

            // Extract humidity from main object
            int humidity = 0;
            if (temp_start) {
                // Find humidity after temp in the main object
                char *hum_field = strstr(temp_start, "\"humidity\":");
                if (hum_field) {
                    hum_field += 11; // Skip "humidity":
                    char *hum_end = strstr(hum_field, ",");
                    if (hum_end) {
                        char hum_str[10];
                        size_t len = hum_end - hum_field;
                        if (len < sizeof(hum_str)) {
                            strncpy(hum_str, hum_field, len);
                            hum_str[len] = '\0';
                            humidity = atoi(hum_str);
                        }
                    }
                }
            }

            // Print detailed weather information
            ESP_LOGI(WEATHER_TAG, "WEATHER UPDATE for %s", city);
            ESP_LOGI(WEATHER_TAG, "   Temperature: %.1f°C", temp_value);
            ESP_LOGI(WEATHER_TAG, "   Conditions: %s", description);
            ESP_LOGI(WEATHER_TAG, "   Humidity: %d%%", humidity);
            ESP_LOGI(WEATHER_TAG, "   Wind Speed: %.1f m/s", wind_speed);

            // Update UI with outdoor temperature
            if (lvgl_mutex != NULL &&
                xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
              char temp_str[16];
              char humidity_str[16];
              sprintf(temp_str, "%.1f°C", temp_value);
              sprintf(humidity_str, "%d%%", humidity);
              ESP_LOGI(WEATHER_TAG, "Updating UI with temperature: %s", temp_str);
              ESP_LOGI(WEATHER_TAG, "Updating UI with humidity: %s", humidity_str);
              lv_label_set_text(ui_OutDoorTemp, temp_str);
              lv_label_set_text(ui_HumidityOutdoor, humidity_str);
              xSemaphoreGive(lvgl_mutex);
            } else {
              ESP_LOGE(WEATHER_TAG, "Failed to take LVGL mutex in weather callback");
            }
        } else {
            ESP_LOGE(WEATHER_TAG, "Weather API returned status code: %d", status_code);
        }
    } else {
        ESP_LOGE(WEATHER_TAG, "Failed to perform HTTP request: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
}

static void weather_timer_callback(void *arg) {
    ESP_LOGI(WEATHER_TAG, "Weather timer callback triggered - fetching outdoor temperature");
    fetch_weather_data();
}
