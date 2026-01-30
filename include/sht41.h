#pragma once
#include "esp_log.h"
#include "esp_system.h"
#include <esp_timer.h>

// SHT41 Temperature Sensor constants and variables
#define SHT41_I2C_ADDR 0x44
#define SHT41_CMD_MEASURE_HIGH_PRECISION 0xFD
#define SHT41_CMD_SOFT_RESET 0x94

static void sht41_timer_callback(void *arg);
float read_sht41_temperature();
static void sht41_timer_callback(void *arg);
extern const esp_timer_create_args_t sht41_timer_args;