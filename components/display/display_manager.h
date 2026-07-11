#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize the display system:
 *  - ILI9341V LCD over SPI
 *  - FT6336 touch over I2C
 *  - LVGL via esp_lvgl_port
 *  - UART1 channel to AIR780E
 *  - UI: scrolling message log + A/B buttons
 *
 * Spawns the display task on Core 0, priority 3.
 *
 * @return ESP_OK on success
 */
esp_err_t display_manager_init(void);

#ifdef __cplusplus
}
#endif
