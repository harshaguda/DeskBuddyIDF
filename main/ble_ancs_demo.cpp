/*
 * SPDX-FileCopyrightText: 2021-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "esp_bt.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include <inttypes.h>

#include "ble_ancs.h"
#include "esp_bt_defs.h"
#include "esp_bt_device.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatt_common_api.h"
#include "esp_gatt_defs.h"
#include "esp_gattc_api.h"
#include "esp_gatts_api.h"
#include "esp_coexist.h"
#include "esp_http_client.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include <string.h>

#include "apple_media_service.h"
#include "display_c.h"
#include "display.h"
#include "ui.h"
#include <Wire.h>
#include "secrets.h"

#define BLE_AMS_TAG "AMS"
#define BLE_ANCS_TAG "BLE_ANCS"
#define EXAMPLE_DEVICE_NAME "ESP_BLE_ANCS"
#define PROFILE_A_APP_ID 0
#define PROFILE_NUM 1
#define ADV_CONFIG_FLAG (1 << 0)
#define SCAN_RSP_CONFIG_FLAG (1 << 1)
#define INVALID_HANDLE 0
#define ANCS_CMD_BUFFER_MAX_SIZE 600

static uint8_t ams_service_uuid128[] = {0xdc, 0xf8, 0x55, 0xad, 0x02, 0xc5,
                                        0xf4, 0x8e, 0x3a, 0x43, 0x36, 0x0f,
                                        0x2b, 0x50, 0xd3, 0x89};
static esp_bt_uuid_t ams_uuid;
static bool is_ancs_search = true;

static uint8_t adv_config_done = 0;
static bool get_service = false;
static esp_gattc_char_elem_t *char_elem_result = NULL;
static esp_gattc_descr_elem_t *descr_elem_result = NULL;
static void periodic_timer_callback(void *arg);
esp_timer_handle_t periodic_timer;

unsigned long startTime = 0;
unsigned long lastMediaUpdateMillis = 0;
bool disableDisplay = false;
bool isConnected = false;
unsigned long initialFreeHeap = 0;
AppleMediaService::MediaInformation media_info;
SemaphoreHandle_t lvgl_mutex = NULL;

int notification_count = 0;
String notification_title = "";
String notification_message = "";

// CTS (Current Time Service) variables
static bool cts_found = false;
static uint16_t cts_service_start_handle = 0;
static uint16_t cts_service_end_handle = 0;
static uint16_t cts_current_time_handle = 0;

float outdoor_temperature = 0.0f;

// Weather API variables
#define WEATHER_UPDATE_INTERVAL_MS (600 * 1000)  // 1 minute for testing
static void weather_timer_callback(void *arg);
esp_timer_handle_t weather_timer;
bool wifi_connected = false;

// WiFi reconnection variables
static int wifi_retry_count = 0;
static const int WIFI_MAX_RETRY = 5;
static const int WIFI_RETRY_DELAY_MS = 5000;  // 5 seconds base delay
static void wifi_reconnect_timer_callback(void *arg);
esp_timer_handle_t wifi_reconnect_timer;

const esp_timer_create_args_t wifi_reconnect_timer_args = {
    .callback = &wifi_reconnect_timer_callback,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "wifi_reconnect_timer",
    .skip_unhandled_events = false};

const esp_timer_create_args_t weather_timer_args = {
    .callback = &weather_timer_callback,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "weather_timer",
    .skip_unhandled_events = false};

static void cts_timer_callback(void *arg);
esp_timer_handle_t cts_timer;

const esp_timer_create_args_t cts_timer_args = {
    .callback = &cts_timer_callback,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "cts_timer",
    .skip_unhandled_events = false};

// SHT41 Temperature Sensor constants and variables
#define SHT41_I2C_ADDR 0x44
#define SHT41_CMD_MEASURE_HIGH_PRECISION 0xFD
#define SHT41_CMD_SOFT_RESET 0x94

static void sht41_timer_callback(void *arg);
esp_timer_handle_t sht41_timer;
float current_temperature = 0.0f;

const esp_timer_create_args_t sht41_timer_args = {
    .callback = &sht41_timer_callback,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "sht41_timer",
    .skip_unhandled_events = false};

const esp_timer_create_args_t periodic_timer_args = {
    .callback = &periodic_timer_callback,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    /* name is optional, but may help identify the timer when debugging */
    .name = "periodic",
    .skip_unhandled_events = false};

struct data_source_buffer {
  uint8_t buffer[1024];
  uint16_t len;
};

static struct data_source_buffer data_buffer = {0};

// In its basic form, the ANCS exposes three characteristics:
//  service UUID: 7905F431-B5CE-4E99-A40F-4B1E122D00D0
uint8_t Apple_NC_UUID[16] = {0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4,
                             0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79};
// Notification Source UUID: 9FBF120D-6301-42D9-8C58-25E699A21DBD(notifiable)
uint8_t notification_source[16] = {0xbd, 0x1d, 0xa2, 0x99, 0xe6, 0x25,
                                   0x58, 0x8c, 0xd9, 0x42, 0x01, 0x63,
                                   0x0d, 0x12, 0xbf, 0x9f};
// Control Point UUID:69D1D8F3-45E1-49A8-9821-9BBDFDAAD9D9(writeable with
// response)
uint8_t control_point[16] = {0xd9, 0xd9, 0xaa, 0xfd, 0xbd, 0x9b, 0x21, 0x98,
                             0xa8, 0x49, 0xe1, 0x45, 0xf3, 0xd8, 0xd1, 0x69};
// Data Source UUID:22EAC6E9-24D6-4BB5-BE44-B36ACE7C7BFB(notifiable)
uint8_t data_source[16] = {0xfb, 0x7b, 0x7c, 0xce, 0x6a, 0xb3, 0x44, 0xbe,
                           0xb5, 0x4b, 0xd6, 0x24, 0xe9, 0xc6, 0xea, 0x22};

// Current Time Service UUID: 1805
static uint8_t current_time_service_uuid[2] = {0x05, 0x18};
// Current Time Characteristic UUID: 2A2B
static uint8_t current_time_char_uuid[2] = {0x2B, 0x2A};

/*
Note: There may be more characteristics present in the ANCS than the three
listed above. That said, an NC may ignore any characteristic it does not
recognize.
*/

static void gattc_profile_event_handler(esp_gattc_cb_event_t event,
                                        esp_gatt_if_t gattc_if,
                                        esp_ble_gattc_cb_param_t *param);

static esp_bt_uuid_t apple_nc_uuid = {
    .len = ESP_UUID_LEN_128,
};

static uint8_t hidd_service_uuid128[] = {
    /* LSB
       <-------------------------------------------------------------------------------->
       MSB */
    // first uuid, 16bit, [12],[13] is the value
    0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
    0x00, 0x10, 0x00, 0x00, 0x12, 0x18, 0x00, 0x00,
};

// Combined ANCS and AMS UUIDs for advertising
static uint8_t accessory_service_uuids[] = {
    // ANCS UUID (7905F431-B5CE-4E99-A40F-4B1E122D00D0) LSB first
    0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4, 0x99, 0x4E, 0xCE, 0xB5,
    0x31, 0xF4, 0x05, 0x79,
    // AMS UUID (89D3502B-0F36-433A-8EF4-C502AD55F8DC) LSB first - CORRECTED
    0xdc, 0xf8, 0x55, 0xad, 0x02, 0xc5, 0xf4, 0x8e, 0x3a, 0x43, 0x36, 0x0f,
    0x2b, 0x50, 0xd3, 0x89};

// config adv data
static esp_ble_adv_data_t adv_config = {
    .set_scan_rsp = false,
    .include_txpower = false,
    .min_interval = 0x0006, // slave connection min interval, Time =
                            // min_interval * 1.25 msec
    .max_interval = 0x0010, // slave connection max interval, Time =
                            // max_interval * 1.25 msec
    .appearance = ESP_BLE_APPEARANCE_GENERIC_HID,
    .service_uuid_len = sizeof(accessory_service_uuids),
    .p_service_uuid = accessory_service_uuids,
    .flag = (ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT),
};
// config scan response data
static esp_ble_adv_data_t scan_rsp_config = {
    .set_scan_rsp = true,
    .include_name = true,
    .manufacturer_len = 0,
    .p_manufacturer_data = NULL,
};

static esp_ble_adv_params_t adv_params = {
    .adv_int_min = 0x100,
    .adv_int_max = 0x100,
    .adv_type = ADV_TYPE_IND,
    .own_addr_type = BLE_ADDR_TYPE_RPA_PUBLIC,
    .channel_map = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

struct gattc_profile_inst {
  esp_gattc_cb_t gattc_cb;
  uint16_t gattc_if;
  uint16_t app_id;
  uint16_t conn_id;
  uint16_t service_start_handle;
  uint16_t service_end_handle;
  uint16_t notification_source_handle;
  uint16_t data_source_handle;
  uint16_t contol_point_handle;
  esp_bd_addr_t remote_bda;
  uint16_t MTU_size;
};

static struct gattc_profile_inst gl_profile_tab[PROFILE_NUM] = {
    [PROFILE_A_APP_ID] =
        {
            .gattc_cb = gattc_profile_event_handler,
            .gattc_if = ESP_GATT_IF_NONE, /* Not get the gatt_if, so initial is
                                             ESP_GATT_IF_NONE */
        },
};

esp_noti_attr_list_t p_attr[8] = {
    [attr_appidentifier_index] =
        {
            .noti_attribute_id = NotificationAttributeIDAppIdentifier,
            .attribute_len = 0,
        },
    [attr_title_index] =
        {
            .noti_attribute_id = NotificationAttributeIDTitle,
            .attribute_len = 0xFFFF,
        },
    [attr_subtitle_index] =
        {
            .noti_attribute_id = NotificationAttributeIDSubtitle,
            .attribute_len = 0xFFFF,
        },
    [attr_message_index] =
        {
            .noti_attribute_id = NotificationAttributeIDMessage,
            .attribute_len = 0xFFFF,
        },
    [attr_messagesize_index] =
        {
            .noti_attribute_id = NotificationAttributeIDMessageSize,
            .attribute_len = 0,
        },
    [attr_date_index] =
        {
            .noti_attribute_id = NotificationAttributeIDDate,
            .attribute_len = 0,
        },
    [attr_positiveactionlabel_index] =
        {
            .noti_attribute_id = NotificationAttributeIDPositiveActionLabel,
            .attribute_len = 0,
        },
    [attr_negativeactionlabel_index] =
        {
            .noti_attribute_id = NotificationAttributeIDNegativeActionLabel,
            .attribute_len = 0,
        },

};

/*
    | CommandID(1 Byte) | NotificationUID(4 Bytes) | AttributeIDs |
*/

void esp_get_notification_attributes(uint8_t *notificationUID, uint8_t num_attr,
                                     esp_noti_attr_list_t *p_attr) {
  uint8_t cmd[ANCS_CMD_BUFFER_MAX_SIZE] = {0};
  uint32_t index = 0;

  cmd[0] = CommandIDGetNotificationAttributes;
  index++;
  memcpy(&cmd[index], notificationUID, ESP_NOTIFICATIONUID_LEN);
  index += ESP_NOTIFICATIONUID_LEN;
  while (num_attr > 0) {
    // Security fix: Check buffer boundary before writing
    if (index >= ANCS_CMD_BUFFER_MAX_SIZE) {
      ESP_LOGE(BLE_ANCS_TAG,
               "Command buffer overflow in get_notification_attributes");
      return;
    }
    cmd[index++] = p_attr->noti_attribute_id;
    if (p_attr->attribute_len > 0) {
      // Need 2 more bytes for attribute_len
      if ((index + 2) > ANCS_CMD_BUFFER_MAX_SIZE) {
        ESP_LOGE(BLE_ANCS_TAG,
                 "Command buffer overflow in get_notification_attributes");
        return;
      }
      cmd[index++] = p_attr->attribute_len;
      cmd[index++] = (p_attr->attribute_len << 8);
    }
    p_attr++;
    num_attr--;
  }

  esp_ble_gattc_write_char(gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
                           gl_profile_tab[PROFILE_A_APP_ID].conn_id,
                           gl_profile_tab[PROFILE_A_APP_ID].contol_point_handle,
                           index, cmd, ESP_GATT_WRITE_TYPE_RSP,
                           ESP_GATT_AUTH_REQ_NONE);
}

void esp_get_app_attributes(uint8_t *appidentifier, uint16_t appidentifier_len,
                            uint8_t num_attr, uint8_t *p_app_attrs) {
  uint8_t buffer[ANCS_CMD_BUFFER_MAX_SIZE] = {0};
  uint32_t index = 0;

  // Security fix: Check buffer boundary before memcpy
  if ((1 + appidentifier_len + num_attr) > ANCS_CMD_BUFFER_MAX_SIZE) {
    ESP_LOGE(BLE_ANCS_TAG, "Buffer overflow in get_app_attributes");
    return;
  }

  buffer[0] = CommandIDGetAppAttributes;
  index++;
  memcpy(&buffer[index], appidentifier, appidentifier_len);
  index += appidentifier_len;
  memcpy(&buffer[index], p_app_attrs, num_attr);
  index += num_attr;

  esp_ble_gattc_write_char(gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
                           gl_profile_tab[PROFILE_A_APP_ID].conn_id,
                           gl_profile_tab[PROFILE_A_APP_ID].contol_point_handle,
                           index, buffer, ESP_GATT_WRITE_TYPE_RSP,
                           ESP_GATT_AUTH_REQ_NONE);
}

void esp_perform_notification_action(uint8_t *notificationUID,
                                     uint8_t ActionID) {
  uint8_t buffer[ANCS_CMD_BUFFER_MAX_SIZE] = {0};
  uint32_t index = 0;
  buffer[0] = CommandIDPerformNotificationAction;
  index++;
  memcpy(&buffer[index], notificationUID, ESP_NOTIFICATIONUID_LEN);
  index += ESP_NOTIFICATIONUID_LEN;
  buffer[index] = ActionID;
  index++;
  esp_ble_gattc_write_char(gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
                           gl_profile_tab[PROFILE_A_APP_ID].conn_id,
                           gl_profile_tab[PROFILE_A_APP_ID].contol_point_handle,
                           index, buffer, ESP_GATT_WRITE_TYPE_RSP,
                           ESP_GATT_AUTH_REQ_NONE);
}

static void periodic_timer_callback(void *arg) {
  esp_timer_stop(periodic_timer);
  if (data_buffer.len > 0) {
    esp_receive_apple_data_source(data_buffer.buffer, data_buffer.len);
    memset(data_buffer.buffer, 0, data_buffer.len);
    data_buffer.len = 0;
  }
}

static void cts_timer_callback(void *arg) {
  if (cts_current_time_handle != 0) {
    // Read current time every minute
    esp_ble_gattc_read_char(gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
                            gl_profile_tab[PROFILE_A_APP_ID].conn_id,
                            cts_current_time_handle, ESP_GATT_AUTH_REQ_NONE);
  }
}

const char* get_month_name(uint8_t month) {
  static const char* months[] = {"", "Jan", "Feb", "Mar", "Apr", "May", "Jun", 
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  if (month >= 1 && month <= 12) {
    return months[month];
  }
  return "???";
}

const char* get_day_name(uint8_t day) {
  // For simplicity, just return "Mon" for now since we don't have day of week
  // In a real implementation, you'd calculate this from the date
  return "Mon";
}

// SHT41 Temperature Sensor functions
float read_sht41_temperature() {
  Wire.begin(16, 15); // SDA = GPIO16, SCL = GPIO15
  Wire.beginTransmission(SHT41_I2C_ADDR);
  Wire.write(SHT41_CMD_MEASURE_HIGH_PRECISION);
  if (Wire.endTransmission() != 0) {
    ESP_LOGE(BLE_ANCS_TAG, "SHT41 measurement command failed");
    return -999.0f;
  }
  
  // Wait for measurement to complete (typically 8-10ms for high precision)
  vTaskDelay(pdMS_TO_TICKS(15));
  
  // Read 6 bytes: temperature (2 bytes) + CRC, humidity (2 bytes) + CRC
  Wire.requestFrom(SHT41_I2C_ADDR, 6);
  if (Wire.available() < 6) {
    ESP_LOGE(BLE_ANCS_TAG, "SHT41 read failed - not enough data");
    return -999.0f;
  }
  
  uint8_t data[6];
  for (int i = 0; i < 6; i++) {
    data[i] = Wire.read();
  }
  
  // Convert temperature data
  uint16_t temp_raw = (data[0] << 8) | data[1];
  float temperature = -45.0f + 175.0f * ((float)temp_raw / 65535.0f);
  
  ESP_LOGI(BLE_ANCS_TAG, "SHT41 Temperature: %.2f°C", temperature);
  return temperature;
}

static void sht41_timer_callback(void *arg) {
  ESP_LOGI(BLE_ANCS_TAG, "SHT41 timer callback triggered");
  // Read temperature every 30 seconds
  float temperature = read_sht41_temperature();
  if (temperature != -999.0f) {
    current_temperature = temperature;
    
    // Update UI with temperature
    if (lvgl_mutex != NULL &&
        xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      char temp_str[16];
      sprintf(temp_str, "%.1f°C", current_temperature);
      lv_label_set_text(ui_IndoorTemp, temp_str);
      xSemaphoreGive(lvgl_mutex);
    } else {
      ESP_LOGE(BLE_ANCS_TAG, "Failed to take LVGL mutex in SHT41 callback");
    }
  }
}

static void wifi_reconnect_timer_callback(void *arg) {
    ESP_LOGI(BLE_ANCS_TAG, "WiFi reconnect timer triggered, attempting connection...");
    esp_wifi_connect();
}

// Weather API functions
esp_err_t _http_event_handler(esp_http_client_event_t *evt) {
    static char *output_buffer;  // Buffer to store response of http request from event handler
    static int output_len;       // Stores number of bytes read
    switch(evt->event_id) {
        case HTTP_EVENT_ERROR:
            ESP_LOGD(BLE_ANCS_TAG, "HTTP_EVENT_ERROR");
            break;
        case HTTP_EVENT_ON_CONNECTED:
            ESP_LOGD(BLE_ANCS_TAG, "HTTP_EVENT_ON_CONNECTED");
            output_len = 0;  // Reset length for new request
            break;
        case HTTP_EVENT_HEADER_SENT:
            ESP_LOGD(BLE_ANCS_TAG, "HTTP_EVENT_HEADER_SENT");
            break;
        case HTTP_EVENT_ON_HEADER:
            ESP_LOGD(BLE_ANCS_TAG, "HTTP_EVENT_ON_HEADER, key=%s, value=%s", evt->header_key, evt->header_value);
            break;
        case HTTP_EVENT_ON_DATA:
            ESP_LOGD(BLE_ANCS_TAG, "HTTP_EVENT_ON_DATA, len=%d", evt->data_len);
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
                            ESP_LOGE(BLE_ANCS_TAG, "Failed to allocate memory for output buffer");
                            return ESP_FAIL;
                        }
                    }
                    memcpy(output_buffer + output_len, evt->data, evt->data_len);
                }
                output_len += evt->data_len;
            }
            break;
        case HTTP_EVENT_ON_FINISH:
            ESP_LOGD(BLE_ANCS_TAG, "HTTP_EVENT_ON_FINISH");
            // Null terminate the buffer if user_data was provided
            if (evt->user_data) {
                ((char*)evt->user_data)[output_len] = '\0';
            }
            if (output_buffer != NULL) {
                // Response is accumulated in output_buffer. Uncomment the below line to print the accumulated response.
                // ESP_LOG_BUFFER_HEX(BLE_ANCS_TAG, output_buffer, output_len);
                free(output_buffer);
                output_buffer = NULL;
            }
            output_len = 0;
            break;
        case HTTP_EVENT_REDIRECT:
            ESP_LOGD(BLE_ANCS_TAG, "HTTP_EVENT_REDIRECT");
            break;
        case HTTP_EVENT_DISCONNECTED:
            ESP_LOGI(BLE_ANCS_TAG, "HTTP_EVENT_DISCONNECTED");
            int mbedtls_err = 0;
            esp_err_t err = esp_http_client_get_and_clear_last_tls_error(evt->client, &mbedtls_err, NULL);
            if (err != 0) {
                ESP_LOGI(BLE_ANCS_TAG, "Last esp error code: 0x%x", err);
                ESP_LOGI(BLE_ANCS_TAG, "Last mbedtls failure: 0x%x", mbedtls_err);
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
    ESP_LOGI(BLE_ANCS_TAG, "fetch_weather_data() called");
    if (!wifi_connected) {
        ESP_LOGW(BLE_ANCS_TAG, "WiFi not connected, skipping weather update");
        return;
    }

    char url[256];
    snprintf(url, sizeof(url), "http://api.openweathermap.org/data/2.5/weather?q=%s&appid=%s&units=metric", WEATHER_CITY, WEATHER_API_KEY);

    ESP_LOGI(BLE_ANCS_TAG, "Fetching weather data from: %s", url);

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
        ESP_LOGI(BLE_ANCS_TAG, "HTTP GET Status = %d", status_code);

        if (status_code == 200) {
            // The response should now be in response_buffer via the event handler
            ESP_LOGI(BLE_ANCS_TAG, "Weather API Response: %s", response_buffer);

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
            ESP_LOGI(BLE_ANCS_TAG, "WEATHER UPDATE for %s", city);
            ESP_LOGI(BLE_ANCS_TAG, "   Temperature: %.1f°C", temp_value);
            ESP_LOGI(BLE_ANCS_TAG, "   Conditions: %s", description);
            ESP_LOGI(BLE_ANCS_TAG, "   Humidity: %d%%", humidity);
            ESP_LOGI(BLE_ANCS_TAG, "   Wind Speed: %.1f m/s", wind_speed);

            // Update UI with outdoor temperature
            if (lvgl_mutex != NULL &&
                xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
              char temp_str[16];
              char humidity_str[16];
              sprintf(temp_str, "%.1f°C", temp_value);
              sprintf(humidity_str, "%d%%", humidity);
              ESP_LOGI(BLE_ANCS_TAG, "Updating UI with temperature: %s", temp_str);
              ESP_LOGI(BLE_ANCS_TAG, "Updating UI with humidity: %s", humidity_str);
              lv_label_set_text(ui_OutDoorTemp, temp_str);
              lv_label_set_text(ui_HumidityOutdoor, humidity_str);
              xSemaphoreGive(lvgl_mutex);
            } else {
              ESP_LOGE(BLE_ANCS_TAG, "Failed to take LVGL mutex in weather callback");
            }
        } else {
            ESP_LOGE(BLE_ANCS_TAG, "Weather API returned status code: %d", status_code);
        }
    } else {
        ESP_LOGE(BLE_ANCS_TAG, "Failed to perform HTTP request: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
}

static void weather_timer_callback(void *arg) {
    ESP_LOGI(BLE_ANCS_TAG, "Weather timer callback triggered - fetching outdoor temperature");
    fetch_weather_data();
}

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_connected = false;
        wifi_event_sta_disconnected_t* disconnected = (wifi_event_sta_disconnected_t*) event_data;

        ESP_LOGI(BLE_ANCS_TAG, "WiFi disconnected, reason: %d", disconnected->reason);

        // Only retry for certain disconnection reasons
        if (disconnected->reason == WIFI_REASON_ASSOC_LEAVE ||
            disconnected->reason == WIFI_REASON_AUTH_EXPIRE ||
            disconnected->reason == WIFI_REASON_CONNECTION_FAIL ||
            disconnected->reason == WIFI_REASON_NO_AP_FOUND ||
            disconnected->reason == WIFI_REASON_ASSOC_FAIL) {

            if (wifi_retry_count < WIFI_MAX_RETRY) {
                wifi_retry_count++;
                int delay_ms = WIFI_RETRY_DELAY_MS * wifi_retry_count;  // Exponential backoff
                ESP_LOGI(BLE_ANCS_TAG, "WiFi retry %d/%d in %d ms", wifi_retry_count, WIFI_MAX_RETRY, delay_ms);

                // Start timer for delayed reconnection
                esp_timer_start_once(wifi_reconnect_timer, delay_ms * 1000);
            } else {
                ESP_LOGE(BLE_ANCS_TAG, "WiFi max retries exceeded, giving up");
                wifi_retry_count = 0;
            }
        } else {
            // For other reasons (like roaming), reset retry count and try immediately
            wifi_retry_count = 0;
            ESP_LOGI(BLE_ANCS_TAG, "WiFi disconnected for non-retry reason, attempting immediate reconnect");
            esp_timer_start_once(wifi_reconnect_timer, 1000000);  // 1 second delay
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(BLE_ANCS_TAG, "WiFi connected to AP");
        wifi_retry_count = 0;  // Reset retry count on successful connection
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(BLE_ANCS_TAG, "WiFi connected, IP:" IPSTR, IP2STR(&event->ip_info.ip));
        wifi_connected = true;
        // Start weather timer when WiFi is connected
        ESP_LOGI(BLE_ANCS_TAG, "Starting weather timer with %d ms interval", WEATHER_UPDATE_INTERVAL_MS);
        esp_err_t err = esp_timer_start_periodic(weather_timer, WEATHER_UPDATE_INTERVAL_MS * 1000);
        if (err != ESP_OK) {
            ESP_LOGE(BLE_ANCS_TAG, "Failed to start weather timer: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(BLE_ANCS_TAG, "Weather timer started successfully");
            // Fetch weather data immediately when WiFi connects
            fetch_weather_data();
        }
    }
}

static void gap_event_handler(esp_gap_ble_cb_event_t event,
                              esp_ble_gap_cb_param_t *param) {
  ESP_LOGV(BLE_ANCS_TAG, "GAP_EVT, event %d", event);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wswitch"
  switch (event) {
  case ESP_GAP_BLE_SCAN_RSP_DATA_SET_COMPLETE_EVT:
    adv_config_done &= (~SCAN_RSP_CONFIG_FLAG);
    if (adv_config_done == 0) {
      esp_ble_gap_start_advertising(&adv_params);
    }
    break;
  case ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT:
    adv_config_done &= (~ADV_CONFIG_FLAG);
    if (adv_config_done == 0) {
      esp_ble_gap_start_advertising(&adv_params);
    }
    break;
  case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
    // advertising start complete event to indicate advertising start
    // successfully or failed
    if (param->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
      ESP_LOGE(BLE_ANCS_TAG, "advertising start failed, error status = %x",
               param->adv_start_cmpl.status);
      break;
    }
    ESP_LOGI(BLE_ANCS_TAG, "advertising start success");
    break;
  case ESP_GAP_BLE_PASSKEY_REQ_EVT: /* passkey request event */
    ESP_LOGI(BLE_ANCS_TAG, "ESP_GAP_BLE_PASSKEY_REQ_EVT");
    /* Call the following function to input the passkey which is displayed on
     * the remote device */
    // esp_ble_passkey_reply(heart_rate_profile_tab[HEART_PROFILE_APP_IDX].remote_bda,
    // true, 0x00);
    break;
  case ESP_GAP_BLE_OOB_REQ_EVT: {
    ESP_LOGI(BLE_ANCS_TAG, "ESP_GAP_BLE_OOB_REQ_EVT");
    uint8_t tk[16] = {
        1}; // If you paired with OOB, both devices need to use the same tk
    esp_ble_oob_req_reply(param->ble_security.ble_req.bd_addr, tk, sizeof(tk));
    break;
  }
  case ESP_GAP_BLE_NC_REQ_EVT:
    /* The app will receive this evt when the IO has DisplayYesNO capability and
    the peer device IO also has DisplayYesNo capability. show the passkey number
    to the user to confirm it with the number displayed by peer device. */
    esp_ble_confirm_reply(param->ble_security.ble_req.bd_addr, true);
    ESP_LOGI(BLE_ANCS_TAG,
             "ESP_GAP_BLE_NC_REQ_EVT, the passkey Notify number:%" PRIu32,
             param->ble_security.key_notif.passkey);
    break;
  case ESP_GAP_BLE_SEC_REQ_EVT:
    /* send the positive(true) security response to the peer device to accept
    the security request. If not accept the security request, should send the
    security response with negative(false) accept value*/
    esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
    break;
  case ESP_GAP_BLE_PASSKEY_NOTIF_EVT: /// the app will receive this evt when the
                                      /// IO  has Output capability and the peer
                                      /// device IO has Input capability.
    /// show the passkey number to the user to input it in the peer device.
    ESP_LOGI(BLE_ANCS_TAG, "The passkey Notify number:%06" PRIu32,
             param->ble_security.key_notif.passkey);
    break;
  case ESP_GAP_BLE_AUTH_CMPL_EVT: {
    ESP_LOG_BUFFER_HEX("addr", param->ble_security.auth_cmpl.bd_addr,
                       ESP_BD_ADDR_LEN);
    ESP_LOGI(BLE_ANCS_TAG, "pair status = %s",
             param->ble_security.auth_cmpl.success ? "success" : "fail");
    if (!param->ble_security.auth_cmpl.success) {
      ESP_LOGI(BLE_ANCS_TAG, "fail reason = 0x%x",
               param->ble_security.auth_cmpl.fail_reason);
    }
    break;
  }
  case ESP_GAP_BLE_SET_LOCAL_PRIVACY_COMPLETE_EVT: {
    if (param->local_privacy_cmpl.status != ESP_BT_STATUS_SUCCESS) {
      ESP_LOGE(BLE_ANCS_TAG, "config local privacy failed, error status = %x",
               param->local_privacy_cmpl.status);
      break;
    }

    esp_err_t ret = esp_ble_gap_config_adv_data(&adv_config);
    if (ret) {
      ESP_LOGE(BLE_ANCS_TAG, "config adv data failed, error code = %x", ret);
    } else {
      adv_config_done |= ADV_CONFIG_FLAG;
    }

    ret = esp_ble_gap_config_adv_data(&scan_rsp_config);
    if (ret) {
      ESP_LOGE(BLE_ANCS_TAG, "config adv data failed, error code = %x", ret);
    } else {
      adv_config_done |= SCAN_RSP_CONFIG_FLAG;
    }

    break;
  }
  default:
    break;
  }
}
#pragma GCC diagnostic pop

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wswitch"
static void gattc_profile_event_handler(esp_gattc_cb_event_t event,
                                        esp_gatt_if_t gattc_if,
                                        esp_ble_gattc_cb_param_t *param) {
  switch (event) {
  case ESP_GATTC_REG_EVT:
    ESP_LOGI(BLE_ANCS_TAG, "REG_EVT");
    esp_ble_gap_set_device_name(EXAMPLE_DEVICE_NAME);
    esp_ble_gap_config_local_icon(ESP_BLE_APPEARANCE_GENERIC_WATCH);
    // generate a resolvable random address
    esp_ble_gap_config_local_privacy(true);
    break;
  case ESP_GATTC_OPEN_EVT: {
    if (param->open.status != ESP_GATT_OK) {
      ESP_LOGE(BLE_ANCS_TAG, "open failed, error status = %x",
               param->open.status);
      break;
    }
    ESP_LOGI(BLE_ANCS_TAG, "ESP_GATTC_OPEN_EVT");
    gl_profile_tab[PROFILE_A_APP_ID].conn_id = param->open.conn_id;
    esp_ble_set_encryption(param->open.remote_bda, ESP_BLE_SEC_ENCRYPT_MITM);
    esp_err_t mtu_ret =
        esp_ble_gattc_send_mtu_req(gattc_if, param->open.conn_id);
    if (mtu_ret) {
      ESP_LOGE(BLE_ANCS_TAG, "config MTU error, error code = %x", mtu_ret);
    }
    break;
  }
  case ESP_GATTC_CFG_MTU_EVT:
    if (param->cfg_mtu.status != ESP_GATT_OK) {
      ESP_LOGE(BLE_ANCS_TAG, "config mtu failed, error status = %x",
               param->cfg_mtu.status);
    }
    ESP_LOGI(BLE_ANCS_TAG,
             "ESP_GATTC_CFG_MTU_EVT, Status %d, MTU %d, conn_id %d",
             param->cfg_mtu.status, param->cfg_mtu.mtu, param->cfg_mtu.conn_id);
    gl_profile_tab[PROFILE_A_APP_ID].MTU_size = param->cfg_mtu.mtu;

    // Search for ALL services. This is more reliable for finding multiple Apple
    // services.
    ESP_LOGI(BLE_ANCS_TAG, "Searching for services (ANCS & AMS)...");
    esp_ble_gattc_search_service(gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
                                 gl_profile_tab[PROFILE_A_APP_ID].conn_id,
                                 NULL);
    break;
  case ESP_GATTC_SEARCH_RES_EVT: {
    if (param->search_res.srvc_id.uuid.len == ESP_UUID_LEN_128) {
      if (memcmp(param->search_res.srvc_id.uuid.uuid.uuid128, Apple_NC_UUID,
                 16) == 0) {
        ESP_LOGI(BLE_ANCS_TAG,
                 "FOUND Apple Notification Center Service (ANCS)");
        gl_profile_tab[PROFILE_A_APP_ID].service_start_handle =
            param->search_res.start_handle;
        gl_profile_tab[PROFILE_A_APP_ID].service_end_handle =
            param->search_res.end_handle;
        get_service = true;
      } else if (memcmp(param->search_res.srvc_id.uuid.uuid.uuid128,
                        ams_service_uuid128, 16) == 0) {
        ESP_LOGI(BLE_ANCS_TAG, "FOUND Apple Media Service (AMS)");
        // AMS doesn't need handles stored here as it searches 0-0xFFFF
      }
    } else if (param->search_res.srvc_id.uuid.len == ESP_UUID_LEN_16) {
      ESP_LOGI(BLE_ANCS_TAG, "Found 16-bit service UUID: 0x%04x", param->search_res.srvc_id.uuid.uuid.uuid16);
      if (param->search_res.srvc_id.uuid.uuid.uuid16 == 0x1805) { // Current Time Service
        ESP_LOGI(BLE_ANCS_TAG, "FOUND Current Time Service (CTS)");
        cts_service_start_handle = param->search_res.start_handle;
        cts_service_end_handle = param->search_res.end_handle;
        cts_found = true;
      } 
    } else if (param->search_res.srvc_id.uuid.len == ESP_UUID_LEN_128) {
      ESP_LOGI(BLE_ANCS_TAG, "Found 128-bit service UUID: %02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
               param->search_res.srvc_id.uuid.uuid.uuid128[15], param->search_res.srvc_id.uuid.uuid.uuid128[14],
               param->search_res.srvc_id.uuid.uuid.uuid128[13], param->search_res.srvc_id.uuid.uuid.uuid128[12],
               param->search_res.srvc_id.uuid.uuid.uuid128[11], param->search_res.srvc_id.uuid.uuid.uuid128[10],
               param->search_res.srvc_id.uuid.uuid.uuid128[9], param->search_res.srvc_id.uuid.uuid.uuid128[8],
               param->search_res.srvc_id.uuid.uuid.uuid128[7], param->search_res.srvc_id.uuid.uuid.uuid128[6],
               param->search_res.srvc_id.uuid.uuid.uuid128[5], param->search_res.srvc_id.uuid.uuid.uuid128[4],
               param->search_res.srvc_id.uuid.uuid.uuid128[3], param->search_res.srvc_id.uuid.uuid.uuid128[2],
               param->search_res.srvc_id.uuid.uuid.uuid128[1], param->search_res.srvc_id.uuid.uuid.uuid128[0]);
    }
    break;
  }
  case ESP_GATTC_SEARCH_CMPL_EVT:
    if (param->search_cmpl.status != ESP_GATT_OK) {
      ESP_LOGE(BLE_ANCS_TAG, "search service failed, error status = %x",
               param->search_cmpl.status);
      break;
    }
    ESP_LOGI(BLE_ANCS_TAG, "Service search completed.");

    // 1. Process ANCS if found
    if (get_service) {
      uint16_t count = 0;
      esp_gatt_status_t ret_status = esp_ble_gattc_get_attr_count(
          gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
          ESP_GATT_DB_CHARACTERISTIC,
          gl_profile_tab[PROFILE_A_APP_ID].service_start_handle,
          gl_profile_tab[PROFILE_A_APP_ID].service_end_handle, INVALID_HANDLE,
          &count);
      if (ret_status == ESP_GATT_OK && count > 0) {
        char_elem_result = (esp_gattc_char_elem_t *)malloc(
            sizeof(esp_gattc_char_elem_t) * count);
        if (char_elem_result) {
          ret_status = esp_ble_gattc_get_all_char(
              gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
              gl_profile_tab[PROFILE_A_APP_ID].service_start_handle,
              gl_profile_tab[PROFILE_A_APP_ID].service_end_handle,
              char_elem_result, &count, 0);
          if (ret_status == ESP_GATT_OK) {
            for (int i = 0; i < count; i++) {
              if (char_elem_result[i].uuid.len == ESP_UUID_LEN_128) {
                if (char_elem_result[i].properties &
                        ESP_GATT_CHAR_PROP_BIT_NOTIFY &&
                    memcmp(char_elem_result[i].uuid.uuid.uuid128,
                           notification_source, 16) == 0) {
                  gl_profile_tab[PROFILE_A_APP_ID].notification_source_handle =
                      char_elem_result[i].char_handle;
                  esp_ble_gattc_register_for_notify(
                      gattc_if, gl_profile_tab[PROFILE_A_APP_ID].remote_bda,
                      char_elem_result[i].char_handle);
                  ESP_LOGI(BLE_ANCS_TAG,
                           "Registered for ANCS Notification Source");
                } else if (char_elem_result[i].properties &
                               ESP_GATT_CHAR_PROP_BIT_NOTIFY &&
                           memcmp(char_elem_result[i].uuid.uuid.uuid128,
                                  data_source, 16) == 0) {
                  gl_profile_tab[PROFILE_A_APP_ID].data_source_handle =
                      char_elem_result[i].char_handle;
                  esp_ble_gattc_register_for_notify(
                      gattc_if, gl_profile_tab[PROFILE_A_APP_ID].remote_bda,
                      char_elem_result[i].char_handle);
                  ESP_LOGI(BLE_ANCS_TAG, "Registered for ANCS Data Source");
                } else if (char_elem_result[i].properties &
                               ESP_GATT_CHAR_PROP_BIT_WRITE &&
                           memcmp(char_elem_result[i].uuid.uuid.uuid128,
                                  control_point, 16) == 0) {
                  gl_profile_tab[PROFILE_A_APP_ID].contol_point_handle =
                      char_elem_result[i].char_handle;
                  ESP_LOGI(BLE_ANCS_TAG, "Found ANCS Control Point");
                }
              }
            }
          }
          free(char_elem_result);
          char_elem_result = NULL;
        }
      }
    } else {
      ESP_LOGW(BLE_ANCS_TAG, "Apple Notification Service NOT found");
    }

    // 2. Process AMS
    ESP_LOGI(BLE_ANCS_TAG, "Initializing Apple Media Service...");
    AppleMediaService::OnSearchComplete(
        gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
        gl_profile_tab[PROFILE_A_APP_ID].conn_id);

    if (AppleMediaService::IsInitialized()) {
      ESP_LOGI(
          BLE_ANCS_TAG,
          "✓ AMS initialized successfully, registering for notifications...");
      // CRITICAL: Request registration for notify to trigger CCCD and
      // subscriptions
      esp_ble_gattc_register_for_notify(
          gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
          gl_profile_tab[PROFILE_A_APP_ID].remote_bda,
          AppleMediaService::GetEntityUpdateHandle());
    } else {
      ESP_LOGW(BLE_ANCS_TAG,
               "✗ AMS initialization failed (not found or handles missing)");
    }

    // 3. Process CTS if found
    if (cts_found) {
      uint16_t count = 0;
      esp_gatt_status_t ret_status = esp_ble_gattc_get_attr_count(
          gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
          ESP_GATT_DB_CHARACTERISTIC,
          cts_service_start_handle,
          cts_service_end_handle, INVALID_HANDLE,
          &count);
      if (ret_status == ESP_GATT_OK && count > 0) {
        char_elem_result = (esp_gattc_char_elem_t *)malloc(
            sizeof(esp_gattc_char_elem_t) * count);
        if (char_elem_result) {
          ret_status = esp_ble_gattc_get_all_char(
              gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
              cts_service_start_handle,
              cts_service_end_handle,
              char_elem_result, &count, 0);
          if (ret_status == ESP_GATT_OK) {
            for (int i = 0; i < count; i++) {
              if (char_elem_result[i].uuid.len == ESP_UUID_LEN_16 &&
                  char_elem_result[i].uuid.uuid.uuid16 == 0x2A2B) { // Current Time
                cts_current_time_handle = char_elem_result[i].char_handle;
                ESP_LOGI(BLE_ANCS_TAG, "Found CTS Current Time characteristic");
                // Read the current time
                esp_ble_gattc_read_char(gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
                                        cts_current_time_handle, ESP_GATT_AUTH_REQ_NONE);
                // Start periodic time updates (every 60 seconds)
                esp_timer_start_periodic(cts_timer, 60000000);
                break;
              }
            }
          }
          free(char_elem_result);
          char_elem_result = NULL;
        }
      }
    } else {
      ESP_LOGW(BLE_ANCS_TAG, "Current Time Service NOT found");
    }
    break;
  case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
    if (param->reg_for_notify.status != ESP_GATT_OK) {
      ESP_LOGI(BLE_ANCS_TAG, "ESP_GATTC_REG_FOR_NOTIFY_EVT status %d",
               param->reg_for_notify.status);
      break;
    }
    uint16_t count = 0;
    uint16_t offset = 0;
    uint8_t notify_en[2] = {0x01, 0x00};
    uint16_t start_handle, end_handle;

    // Check if this is AMS entity update handle
    if (param->reg_for_notify.handle ==
        AppleMediaService::GetEntityUpdateHandle()) {
      // For AMS, search descriptors around the characteristic handle
      start_handle = param->reg_for_notify.handle;
      end_handle = param->reg_for_notify.handle +
                   10; // Assume descriptors are within 10 handles
    } else {
      // For ANCS, use the service range
      start_handle = gl_profile_tab[PROFILE_A_APP_ID].service_start_handle;
      end_handle = gl_profile_tab[PROFILE_A_APP_ID].service_end_handle;
    }

    esp_gatt_status_t ret_status = esp_ble_gattc_get_attr_count(
        gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
        ESP_GATT_DB_DESCRIPTOR, start_handle, end_handle,
        param->reg_for_notify.handle, &count);
    if (ret_status != ESP_GATT_OK) {
      ESP_LOGE(BLE_ANCS_TAG, "esp_ble_gattc_get_attr_count error, %d",
               __LINE__);
      break;
    }
    if (count > 0) {
      descr_elem_result = (esp_gattc_descr_elem_t *)malloc(
          sizeof(esp_gattc_descr_elem_t) * count);
      if (!descr_elem_result) {
        ESP_LOGE(BLE_ANCS_TAG, "malloc error, gattc no mem");
        break;
      } else {
        ret_status = esp_ble_gattc_get_all_descr(
            gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
            param->reg_for_notify.handle, descr_elem_result, &count, offset);
        if (ret_status != ESP_GATT_OK) {
          ESP_LOGE(BLE_ANCS_TAG, "esp_ble_gattc_get_all_descr error, %d",
                   __LINE__);
          free(descr_elem_result);
          descr_elem_result = NULL;
          break;
        }

        for (int i = 0; i < count; ++i) {
          if (descr_elem_result[i].uuid.len == ESP_UUID_LEN_16 &&
              descr_elem_result[i].uuid.uuid.uuid16 ==
                  ESP_GATT_UUID_CHAR_CLIENT_CONFIG) {
            esp_ble_gattc_write_char_descr(
                gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
                descr_elem_result[i].handle, sizeof(notify_en),
                (uint8_t *)&notify_en, ESP_GATT_WRITE_TYPE_RSP,
                ESP_GATT_AUTH_REQ_NONE);

            break;
          }
        }

        // If this is AMS Entity Update handle, write subscription commands
        // after enabling notifications
        if (param->reg_for_notify.handle ==
            AppleMediaService::GetEntityUpdateHandle()) {

          // AMS Protocol: Byte 0 = EntityID, Bytes 1... = AttributeIDs

          // 1. Subscribe to Player Attributes (Name, PlaybackInfo, Volume)
          uint8_t player_sub[] = {0, 0, 1, 2};
          esp_err_t ret1 = esp_ble_gattc_write_char(
              gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
              param->reg_for_notify.handle, sizeof(player_sub), player_sub,
              ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);

          // 2. Subscribe to Queue Attributes (Index, Count, Shuffle, Repeat)
          uint8_t queue_sub[] = {1, 0, 1, 2, 3};
          esp_err_t ret2 = esp_ble_gattc_write_char(
              gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
              param->reg_for_notify.handle, sizeof(queue_sub), queue_sub,
              ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);

          // 3. Subscribe to Track Attributes (Artist, Album, Title, Duration)
          // THIS IS THE ONE WE NEED FOR SONG INFO!
          uint8_t track_sub[] = {2, 0, 1, 2, 3};
          esp_err_t ret3 = esp_ble_gattc_write_char(
              gattc_if, gl_profile_tab[PROFILE_A_APP_ID].conn_id,
              param->reg_for_notify.handle, sizeof(track_sub), track_sub,
              ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);

          if (ret1 == ESP_OK && ret2 == ESP_OK && ret3 == ESP_OK) {
            ESP_LOGI(BLE_ANCS_TAG,
                     "✓ Sent AMS subscriptions for Player, Queue, and Track");
          } else {
            ESP_LOGE(BLE_ANCS_TAG,
                     "✗ Failed to send some AMS subscriptions: P:%d Q:%d T:%d",
                     ret1, ret2, ret3);
          }
        }
      }
      free(descr_elem_result);
      descr_elem_result = NULL;
    }
    break;
  }
  case ESP_GATTC_NOTIFY_EVT:
    if (param->notify.handle ==
        gl_profile_tab[PROFILE_A_APP_ID].notification_source_handle) {
      esp_receive_apple_notification_source(param->notify.value,
                                            param->notify.value_len);
      uint8_t *notificationUID = &param->notify.value[4];
      if (param->notify.value[0] == EventIDNotificationAdded &&
          param->notify.value[2] == CategoryIDIncomingCall) {
        ESP_LOGI(BLE_ANCS_TAG, "IncomingCall, reject");
        // Call reject
        esp_perform_notification_action(notificationUID, ActionIDNegative);
      } else if (param->notify.value[0] == EventIDNotificationAdded) {
        // get more information
        ESP_LOGI(BLE_ANCS_TAG, "Get detailed information");
        esp_get_notification_attributes(
            notificationUID, sizeof(p_attr) / sizeof(esp_noti_attr_list_t),
            p_attr);
      }
    } else if (param->notify.handle ==
               gl_profile_tab[PROFILE_A_APP_ID].data_source_handle) {
      if ((data_buffer.len + param->notify.value_len) >
          sizeof(data_buffer.buffer)) {
        ESP_LOGE(BLE_ANCS_TAG,
                 "Data source buffer overflow detected, discarding data");
        memset(data_buffer.buffer, 0, sizeof(data_buffer.buffer));
        data_buffer.len = 0;
        break;
      }
      memcpy(&data_buffer.buffer[data_buffer.len], param->notify.value,
             param->notify.value_len);
      data_buffer.len += param->notify.value_len;
      if (param->notify.value_len ==
          (gl_profile_tab[PROFILE_A_APP_ID].MTU_size - 3)) {
        // copy and wait next packet, start timer 500ms
        esp_timer_start_periodic(periodic_timer, 500000);
      } else {
        esp_timer_stop(periodic_timer);
        esp_receive_apple_data_source(data_buffer.buffer, data_buffer.len);
        memset(data_buffer.buffer, 0, data_buffer.len);
        data_buffer.len = 0;
      }
    } else if (param->notify.handle ==
               AppleMediaService::GetEntityUpdateHandle()) {
      ESP_LOGI(BLE_ANCS_TAG,
               "Received AMS notification, forwarding to AMS handler");
      AppleMediaService::OnNotification(param);
    } else {
      ESP_LOGI(BLE_ANCS_TAG, "unknown handle, receive notify value:");
    }
    break;
  case ESP_GATTC_WRITE_DESCR_EVT:
    if (param->write.status != ESP_GATT_OK) {
      ESP_LOGE(BLE_ANCS_TAG, "write descr failed, error status = %x",
               param->write.status);
      break;
    }
    // ESP_LOGI(BLE_ANCS_TAG, "write descr successfully");
    break;
  case ESP_GATTC_SRVC_CHG_EVT: {
    ESP_LOGI(BLE_ANCS_TAG, "ESP_GATTC_SRVC_CHG_EVT, bd_addr:");
    ESP_LOG_BUFFER_HEX(BLE_ANCS_TAG, param->srvc_chg.remote_bda, 6);
    break;
  }
  case ESP_GATTC_WRITE_CHAR_EVT:
    if (param->write.status != ESP_GATT_OK) {
      char *Errstr = Errcode_to_String(param->write.status);
      if (Errstr) {
        ESP_LOGE(BLE_ANCS_TAG, "write control point error %s", Errstr);
      }
      break;
    }
    // ESP_LOGI(BLE_ANCS_TAG, "Write char success ");
    break;
  case ESP_GATTC_DISCONNECT_EVT:
    ESP_LOGI(BLE_ANCS_TAG, "ESP_GATTC_DISCONNECT_EVT, reason = 0x%x",
             param->disconnect.reason);
    get_service = false;
    cts_found = false;
    cts_current_time_handle = 0;
    esp_timer_stop(cts_timer);
    esp_ble_gap_start_advertising(&adv_params);
    break;
  case ESP_GATTC_CONNECT_EVT: {
    // ESP_LOGI(BLE_ANCS_TAG, "ESP_GATTC_CONNECT_EVT");
    memcpy(gl_profile_tab[PROFILE_A_APP_ID].remote_bda,
           param->connect.remote_bda, 6);
    // create gattc virtual connection
    esp_ble_gatt_creat_conn_params_t creat_conn_params = {0};
    memcpy(&creat_conn_params.remote_bda,
           gl_profile_tab[PROFILE_A_APP_ID].remote_bda, ESP_BD_ADDR_LEN);
    creat_conn_params.remote_addr_type = BLE_ADDR_TYPE_RANDOM;
    creat_conn_params.own_addr_type = BLE_ADDR_TYPE_RPA_PUBLIC;
    creat_conn_params.is_direct = true;
    creat_conn_params.is_aux = false;
    creat_conn_params.phy_mask = 0x0;
    esp_ble_gattc_enh_open(gl_profile_tab[PROFILE_A_APP_ID].gattc_if,
                           &creat_conn_params);
    break;
  }
  case ESP_GATTC_DIS_SRVC_CMPL_EVT:
    ESP_LOGI(BLE_ANCS_TAG, "ESP_GATTC_DIS_SRVC_CMPL_EVT");
    break;

  case ESP_GATTC_CLOSE_EVT:
    break;
  case ESP_GATTC_CONGEST_EVT:
    break;
  case ESP_GATTC_UNREG_EVT:
    break;
  case ESP_GATTC_EXEC_EVT:
    break;
  case ESP_GATTC_CANCEL_OPEN_EVT:
    break;
  case ESP_GATTC_READ_CHAR_EVT:
    if (param->read.handle == cts_current_time_handle) {
      if (param->read.status == ESP_GATT_OK && param->read.value_len >= 10) {
        // Parse Current Time data
        // Format: Year(2), Month(1), Day(1), Hours(1), Minutes(1), Seconds(1), DayOfWeek(1), Fractions256(1), AdjustReason(1)
        uint16_t year = param->read.value[0] | (param->read.value[1] << 8);
        uint8_t month = param->read.value[2];
        uint8_t day = param->read.value[3];
        uint8_t hours = param->read.value[4];
        uint8_t minutes = param->read.value[5];
        uint8_t seconds = param->read.value[6];
        
        ESP_LOGI(BLE_ANCS_TAG, "Current Time: %04d-%02d-%02d %02d:%02d:%02d", 
                 year, month, day, hours, minutes, seconds);
        
        // Update UI with current time
        if (lvgl_mutex != NULL &&
            xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
          char time_str[20];
          sprintf(time_str, "%02d:%02d", hours, minutes);
          lv_label_set_text(ui_Time, time_str);
          
          char date_str[20];
          sprintf(date_str, "%s, %02d %s", get_day_name(day), day, get_month_name(month));
          lv_label_set_text(ui_Date, date_str);
          
          xSemaphoreGive(lvgl_mutex);
        } else {
          ESP_LOGE(BLE_ANCS_TAG, "Failed to take LVGL mutex in CTS read callback");
        }
      } else {
        ESP_LOGE(BLE_ANCS_TAG, "Failed to read CTS current time");
      }
    }
    break;
  case ESP_GATTC_READ_DESCR_EVT:
    break;
  case ESP_GATTC_READ_MULTIPLE_EVT:
    break;
  case ESP_GATTC_QUEUE_FULL_EVT:
    break;
  case ESP_GATTC_SET_ASSOC_EVT:
    break;
  case ESP_GATTC_GET_ADDR_LIST_EVT:
    break;
  case ESP_GATTC_READ_MULTI_VAR_EVT:
    break;
  default:
    break;
  }
}
#pragma GCC diagnostic pop

static void esp_gattc_cb(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                         esp_ble_gattc_cb_param_t *param) {
  /* If event is register event, store the gattc_if for each profile */
  if (event == ESP_GATTC_REG_EVT) {
    if (param->reg.status == ESP_GATT_OK) {
      gl_profile_tab[param->reg.app_id].gattc_if = gattc_if;
    } else {
      ESP_LOGI(BLE_ANCS_TAG, "Reg app failed, app_id %04x, status %d",
               param->reg.app_id, param->reg.status);
      return;
    }
  }

  /* If the gattc_if equal to profile A, call profile A cb handler,
   * so here call each profile's callback */
  do {
    int idx;
    for (idx = 0; idx < PROFILE_NUM; idx++) {
      if (gattc_if == ESP_GATT_IF_NONE || /* ESP_GATT_IF_NONE, not specify a
                                             certain gatt_if, need to call
                                             every profile cb function */
          gattc_if == gl_profile_tab[idx].gattc_if) {
        if (gl_profile_tab[idx].gattc_cb) {
          gl_profile_tab[idx].gattc_cb(event, gattc_if, param);
        }
      }
    }
  } while (0);
}

void init_timer(void) {
  ESP_ERROR_CHECK(esp_timer_create(&periodic_timer_args, &periodic_timer));
  ESP_ERROR_CHECK(esp_timer_create(&cts_timer_args, &cts_timer));
  ESP_ERROR_CHECK(esp_timer_create(&sht41_timer_args, &sht41_timer));
  ESP_ERROR_CHECK(esp_timer_create(&wifi_reconnect_timer_args, &wifi_reconnect_timer));
  ESP_ERROR_CHECK(esp_timer_create(&weather_timer_args, &weather_timer));
  ESP_LOGI(BLE_ANCS_TAG, "All timers created successfully");
}

void gui_task(void *pvParameters) {
  while (1) {
    if (xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
      lv_tick_inc(25);   // Inform LVGL that 25ms have passed
      display_routine(); // Calls screen.routine() which calls lv_task_handler()
      xSemaphoreGive(lvgl_mutex);
    }
    vTaskDelay(pdMS_TO_TICKS(25)); // Delay for ~25ms
  }
}

void ams_task(void *pvParameters) {

  while (1) {
    if (isConnected) {
      media_info = AppleMediaService::GetMediaInformation();
      // Only log periodically if needed, otherwise rely on the callback
      ESP_LOGD(BLE_ANCS_TAG, "Periodic check. Artist: %s, Title: %s, State: %d",
               media_info.mArtist.c_str(), media_info.mTitle.c_str(),
               static_cast<int>(media_info.mPlaybackState));
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

void notificationCallback(uint8_t event_id, uint8_t category_id, uint8_t category_count) {
  if (event_id == EventIDNotificationAdded) {
    notification_count = category_count;
  } else if (event_id == EventIDNotificationRemoved) {
    notification_count = category_count;
  }
  // Update UI
  if (lvgl_mutex != NULL &&
      xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    char count_str[20];
    sprintf(count_str, "%d New Notifications", notification_count);
    lv_label_set_text(ui_notificationCount, count_str);
    xSemaphoreGive(lvgl_mutex);
  } else {
    ESP_LOGE(BLE_ANCS_TAG, "Failed to take LVGL mutex in notification callback");
  }
}

void dataSourceCallback(uint32_t notification_uid, uint8_t attribute_id, uint8_t *data, uint16_t len) {
  if (attribute_id == NotificationAttributeIDTitle) {
    notification_title = String((char*)data, len);
    if (lvgl_mutex != NULL &&
        xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      lv_label_set_text(ui_notificationTitle, notification_title.c_str());
      xSemaphoreGive(lvgl_mutex);
    } else {
      ESP_LOGE(BLE_ANCS_TAG, "Failed to take LVGL mutex in data source callback");
    }
  } else if (attribute_id == NotificationAttributeIDMessage) {
    notification_message = String((char*)data, len);
    if (lvgl_mutex != NULL &&
        xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      lv_label_set_text(ui_notificationSubtitle, notification_message.c_str());
      xSemaphoreGive(lvgl_mutex);
    } else {
      ESP_LOGE(BLE_ANCS_TAG, "Failed to take LVGL mutex in data source callback");
    }
  }
}

void onDataUpdateCallback() {
  media_info = AppleMediaService::GetMediaInformation();
  ESP_LOGI(BLE_ANCS_TAG, "Media info updated. Artist: %s, Title: %s, State: %d",
           media_info.mArtist.c_str(), media_info.mTitle.c_str(),
           static_cast<int>(media_info.mPlaybackState));

  if (lvgl_mutex != NULL &&
      xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    lv_label_set_text(ui_trackTitle, media_info.mTitle.c_str());
    lv_label_set_text(ui_artistName, media_info.mArtist.c_str());
    xSemaphoreGive(lvgl_mutex);
  } else {
    ESP_LOGE(BLE_ANCS_TAG, "Failed to take LVGL mutex in callback");
  }
  isConnected = true;
}

extern "C" void app_main(void) {
  esp_err_t ret;

  // Initialize NVS.
  ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
      ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  display_init();
  ui_init();

  // Initialize I2C for SHT41 sensor
  Wire.begin(I2C_SDA, I2C_SCL);

  // Set ANCS callbacks
  notification_callback = notificationCallback;
  data_source_callback = dataSourceCallback;

  lvgl_mutex = xSemaphoreCreateMutex();
  if (lvgl_mutex == NULL) {
    ESP_LOGE(BLE_ANCS_TAG, "Failed to create LVGL mutex");
  }

  xTaskCreate(gui_task, "gui_task", 4096, NULL, 5, NULL);

  // init timer
  init_timer();

  // Start SHT41 temperature reading timer (every 30 seconds)
  ESP_LOGI(BLE_ANCS_TAG, "Starting SHT41 timer");
  esp_timer_start_periodic(sht41_timer, 30000000);

  // Initialize WiFi for weather API
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();

  // Register WiFi event handlers
  ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                      ESP_EVENT_ANY_ID,
                                                      &wifi_event_handler,
                                                      NULL,
                                                      NULL));
  ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
                                                      IP_EVENT_STA_GOT_IP,
                                                      &wifi_event_handler,
                                                      NULL,
                                                      NULL));

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  wifi_config_t wifi_config = {
      .sta = {
          .ssid = WIFI_SSID,
          .password = WIFI_PASSWORD,
          .threshold = {
              .authmode = WIFI_AUTH_WPA2_PSK
          }
      },
  };
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
  ESP_ERROR_CHECK(esp_wifi_start());

  ESP_LOGI(BLE_ANCS_TAG, "WiFi initialized, connecting...");

  // Configure WiFi/BLE coexistence to favor BLE slightly since this is primarily a BLE device
  esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);

  ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));

  esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  ret = esp_bt_controller_init(&bt_cfg);
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "%s init controller failed: %s", __func__,
             esp_err_to_name(ret));
    return;
  }
  ret = esp_bt_controller_enable(ESP_BT_MODE_BLE);
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "%s enable controller failed: %s", __func__,
             esp_err_to_name(ret));
    return;
  }

  ESP_LOGI(BLE_ANCS_TAG, "%s init bluetooth", __func__);

  ret = esp_bluedroid_init();
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "%s init bluetooth failed: %s", __func__,
             esp_err_to_name(ret));
    return;
  }
  ret = esp_bluedroid_enable();
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "%s enable bluetooth failed: %s", __func__,
             esp_err_to_name(ret));
    return;
  }

  // register the callback function to the gattc module
  ret = esp_ble_gattc_register_callback(esp_gattc_cb);
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "%s gattc register error, error code = %x", __func__,
             ret);
    return;
  }

  ret = esp_ble_gap_register_callback(gap_event_handler);
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "gap register error, error code = %x", ret);
    return;
  }

  ret = esp_ble_gattc_app_register(PROFILE_A_APP_ID);
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "%s gattc app register error, error code = %x",
             __func__, ret);
  }

  ret = esp_ble_gatt_set_local_mtu(500);
  if (ret) {
    ESP_LOGE(BLE_ANCS_TAG, "set local  MTU failed, error code = %x", ret);
  }

  /* set the security iocap & auth_req & key size & init key response key
   * parameters to the stack*/
  esp_ble_auth_req_t auth_req =
      ESP_LE_AUTH_REQ_SC_MITM_BOND; // bonding with peer device after
                                    // authentication
  esp_ble_io_cap_t iocap =
      ESP_IO_CAP_NONE;   // set the IO capability to No output No input
  uint8_t key_size = 16; // the key size should be 7~16 bytes
  uint8_t init_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
  uint8_t rsp_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
  // set static passkey
  uint32_t passkey = 123456;
  uint8_t auth_option = ESP_BLE_ONLY_ACCEPT_SPECIFIED_AUTH_DISABLE;
  uint8_t oob_support = ESP_BLE_OOB_DISABLE;
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_STATIC_PASSKEY, &passkey,
                                 sizeof(uint32_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth_req,
                                 sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap,
                                 sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &key_size,
                                 sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_ONLY_ACCEPT_SPECIFIED_SEC_AUTH,
                                 &auth_option, sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_OOB_SUPPORT, &oob_support,
                                 sizeof(uint8_t));
  /* If your BLE device acts as a Slave, the init_key means you hope which
  types of key of the master should distribute to you, and the response key
  means which key you can distribute to the master; If your BLE device acts as
  a master, the response key means you hope which types of key of the slave
  should distribute to you, and the init key means which key you can
  distribute to the slave. */
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &init_key,
                                 sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &rsp_key,
                                 sizeof(uint8_t));
  AppleMediaService::RegisterForNotifications(
      onDataUpdateCallback, AppleMediaService::NotificationLevel::All);
}
