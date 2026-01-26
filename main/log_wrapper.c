#include "esp_log.h"

// Wrapper for esp_log_write when BT logging is disabled
int __wrap_esp_log_write(esp_log_level_t level, const char *tag, const char *format, ...)
{
    // Do nothing - logging disabled
    return 0;
}

int __wrap_esp_log_writev(esp_log_level_t level, const char *tag, const char *format, va_list args)
{
    // Do nothing - logging disabled
    return 0;
}