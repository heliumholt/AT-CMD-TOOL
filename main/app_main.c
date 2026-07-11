#include "esp_err.h"
#include "esp_log.h"
#include "display_manager.h"

static const char *TAG = "main";

void app_main(void)
{
    ESP_LOGI(TAG, "============================================");
    ESP_LOGI(TAG, "  ATM: ESP32S3 + ILI9341V + AIR780E (UART1)");
    ESP_LOGI(TAG, "============================================");

    /* display_manager_init() starts the display task, which initializes:
     * LCD (ILI9341V) + touch (FT6336) + LVGL + UI + UART1 (AIR780E AT channel). */
    esp_err_t ret = display_manager_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Display manager init failed: %s", esp_err_to_name(ret));
    }

    ESP_LOGI(TAG, "Init complete. System running.");
}
