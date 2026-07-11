idf_component_register(
    SRCS "display_manager.c"
         "lcd_driver.c"
         "touch_driver.c"
         "at_uart.c"
    INCLUDE_DIRS "."
    REQUIRES esp_timer
             esp_driver_gpio    # GPIO (IDF 6.0+)
             esp_driver_ledc    # LEDC PWM for backlight
             esp_driver_spi     # SPI master for LCD
             esp_driver_i2c     # I2C master for touch
             esp_driver_uart    # UART for AIR780E AT channel
             esp_lcd            # LCD panel interface
             lvgl               # LVGL graphics library
             esp_lvgl_port      # LVGL ESP-IDF porting layer
)

set_source_files_properties(
    display_manager.c lcd_driver.c touch_driver.c at_uart.c
    PROPERTIES COMPILE_OPTIONS "-Os"
)
