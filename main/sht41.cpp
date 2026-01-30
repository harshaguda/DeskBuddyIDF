#include "sht41.h"
#include "esp_log.h"
#include <Wire.h>
#include "ui.h"
#include "lvgl.h"
#include "freertos/FreeRTOS.h"
#include "esp_system.h"
#include "esp_timer.h"
#define SHT_TAG "SHT41"
float current_temperature = 0.0f;

// SHT41 Temperature Sensor functions
float read_sht41_temperature() {
  Wire.begin(16, 15); // SDA = GPIO16, SCL = GPIO15
  Wire.beginTransmission(SHT41_I2C_ADDR);
  Wire.write(SHT41_CMD_MEASURE_HIGH_PRECISION);
  if (Wire.endTransmission() != 0) {
    ESP_LOGE(SHT_TAG, "SHT41 measurement command failed");
    return -999.0f;
  }
  
  // Wait for measurement to complete (typically 8-10ms for high precision)
  vTaskDelay(pdMS_TO_TICKS(15));
  
  // Read 6 bytes: temperature (2 bytes) + CRC, humidity (2 bytes) + CRC
  Wire.requestFrom(SHT41_I2C_ADDR, 6);
  if (Wire.available() < 6) {
    ESP_LOGE(SHT_TAG, "SHT41 read failed - not enough data");
    return -999.0f;
  }
  
  uint8_t data[6];
  for (int i = 0; i < 6; i++) {
    data[i] = Wire.read();
  }
  
  // Convert temperature data
  uint16_t temp_raw = (data[0] << 8) | data[1];
  float temperature = -45.0f + 175.0f * ((float)temp_raw / 65535.0f);
  
  ESP_LOGI(SHT_TAG, "SHT41 Temperature: %.2f°C", temperature);
  return temperature;
}

static void sht41_timer_callback(void *arg) {
  ESP_LOGI(SHT_TAG, "SHT41 timer callback triggered");
  // Read temperature every 30 seconds
  float temperature = read_sht41_temperature();
  if (temperature != -999.0f) {
    current_temperature = temperature;
  }
}

const esp_timer_create_args_t sht41_timer_args = {
    .callback = &sht41_timer_callback,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "sht41_timer",
    .skip_unhandled_events = false};