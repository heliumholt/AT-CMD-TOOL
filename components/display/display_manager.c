/*
 * display_manager.c — boot the display subsystem and run the UI.
 *
 *   ILI9341V LCD (SPI)  +  FT6336 touch (I2C)  +  LVGL via esp_lvgl_port
 *   UART1 AT channel to AIR780E (see at_uart.c)
 *
 * UI (landscape 320x240):
 *   - Scrolling message log (top).
 *   - Four bottom-nav buttons, same layout as the cc reference project:
 *       Check  (blue,   x=4)   -> "AT+COPS?"
 *       Set    (green,  x=83)  -> "AT+COPS=1,2,\"45204\",7"
 *       Time   (red,    x=162) -> "AT+CCLK?"
 *       Reboot (yellow, x=241) -> GPIO3 high for 1 s, then auto-back to low
 *     Each button is debounced (max one press per second), black centered text.
 *
 * All lv_* calls happen in this task (the sole LVGL owner) and are guarded by
 * lvgl_port_lock(). The UART RX/TX paths only push to the message queue.
 * Button D's GPIO3 pulse uses a one-shot esp_timer so the LVGL task is never
 * blocked by the 1 s hold.
 */
#include "display_manager.h"
#include "lcd_driver.h"
#include "touch_driver.h"
#include "at_uart.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "lvgl.h"
#include <stdio.h>

static const char *TAG = "display";

/* Keep at most this many entries in the log list. */
#define LOG_LIST_MAX   10

/* Per-button debounce window (ms). */
#define BTN_DEBOUNCE_MS  1000

/* Button D drives GPIO3: idle low, pulse high for this long on press. */
#define GPIO3_PULSE_PIN   3
#define GPIO3_PULSE_MS    1000

/* Guard a button callback: allow at most one trigger per BTN_DEBOUNCE_MS. */
#define BTN_GUARD(last_ms)                                       \
    do {                                                         \
        uint32_t _now = (uint32_t)(esp_timer_get_time() / 1000); \
        if (_now - (last_ms) < BTN_DEBOUNCE_MS) return;          \
        (last_ms) = _now;                                        \
    } while (0)

static TaskHandle_t s_display_task = NULL;
static lv_obj_t    *s_log_list = NULL;

/* Last-press timestamps (ms since boot) for debounce. */
static uint32_t s_last_a_ms = 0;
static uint32_t s_last_b_ms = 0;
static uint32_t s_last_c_ms = 0;
static uint32_t s_last_d_ms = 0;

/* ================================================================
 * Forward declarations
 * ================================================================ */

static void touch_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data);
static void gpio3_pulse_init(void);
static void btn_a_cb(lv_event_t *e);
static void btn_b_cb(lv_event_t *e);
static void btn_c_cb(lv_event_t *e);
static void btn_d_cb(lv_event_t *e);
static lv_obj_t *create_nav_btn(lv_obj_t *parent, int32_t offset_x,
                                const char *txt, uint32_t color_hex,
                                lv_event_cb_t cb);
static void log_append(const char *tag, const char *body, lv_color_t color);

/* ================================================================
 * Touch input driver for LVGL
 * ================================================================ */

/* Map FT6336 raw coords to the landscape screen (calibrated, same as cc):
 *   screen_x = ft_y
 *   screen_y = (LCD_WIDTH - 1) - ft_x    */
static void touch_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    uint16_t x, y;
    esp_err_t ret = touch_driver_read_point(&x, &y);

    if (ret == ESP_OK) {
        data->point.x = y;
        data->point.y = (LCD_WIDTH - 1) - x;
        data->state = LV_INDEV_STATE_PR;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
    data->continue_reading = false;
}

/* ================================================================
 * Button D drives GPIO3 (idle low, 1 s high pulse)
 * ================================================================ */

static esp_timer_handle_t s_gpio3_low_timer = NULL;

/* One-shot timer callback: return GPIO3 to its idle low level. */
static void gpio3_lower_cb(void *arg)
{
    (void)arg;
    gpio_set_level(GPIO3_PULSE_PIN, 0);
}

/* Configure GPIO3 as output (idle low) and create the one-shot lower timer. */
static void gpio3_pulse_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << GPIO3_PULSE_PIN),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&io);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "GPIO3 config failed: %s", esp_err_to_name(ret));
        return;
    }
    gpio_set_level(GPIO3_PULSE_PIN, 0);   /* power-on: low */

    const esp_timer_create_args_t timer_args = {
        .callback = gpio3_lower_cb,
        .name     = "gpio3_low",
    };
    ret = esp_timer_create(&timer_args, &s_gpio3_low_timer);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "GPIO3 low-timer create failed: %s", esp_err_to_name(ret));
    }
}

/* ================================================================
 * Button callbacks (debounced)
 * ================================================================ */

static void btn_a_cb(lv_event_t *e)
{
    (void)e;
    BTN_GUARD(s_last_a_ms);
    at_uart_send("AT+COPS?\r\n");                            /* A -> query operator */
}

static void btn_b_cb(lv_event_t *e)
{
    (void)e;
    BTN_GUARD(s_last_b_ms);
    at_uart_send("AT+COPS=1,2,\"45204\",7\r\n");             /* B -> manual PLMN select */
}

static void btn_c_cb(lv_event_t *e)
{
    (void)e;
    BTN_GUARD(s_last_c_ms);
    at_uart_send("AT+CCLK?\r\n");                                 /* C -> query network clock */
}

static void btn_d_cb(lv_event_t *e)
{
    (void)e;
    BTN_GUARD(s_last_d_ms);
    /* D -> drive GPIO3 high for GPIO3_PULSE_MS, then auto-return to low. */
    if (!s_gpio3_low_timer) {
        ESP_LOGW(TAG, "GPIO3 pulse timer not ready");
        return;
    }
    gpio_set_level(GPIO3_PULSE_PIN, 1);
    esp_timer_start_once(s_gpio3_low_timer, (uint64_t)GPIO3_PULSE_MS * 1000);
}

/* ================================================================
 * Button factory — matches the cc bottom-nav layout
 * ================================================================ */

/* Create one bottom navigation button: 75x45, radius 12, BOTTOM_LEFT at
 * (offset_x, -25), black centered label, color darkens while pressed. */
static lv_obj_t *create_nav_btn(lv_obj_t *parent, int32_t offset_x,
                                const char *txt, uint32_t color_hex,
                                lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, 75, 45);
    lv_obj_align(btn, LV_ALIGN_BOTTOM_LEFT, offset_x, -25);
    lv_obj_set_style_radius(btn, 12, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_text(label, txt);
    lv_obj_center(label);

    lv_obj_set_style_bg_color(btn, lv_color_hex(color_hex), 0);
    lv_obj_set_style_bg_color(btn, lv_color_darken(lv_color_hex(color_hex), 60),
                              LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(label, lv_color_black(), 0);

    return btn;
}

/* ================================================================
 * Log list helper
 * ================================================================ */

/* Append one "[TAG] body" entry. body may contain newlines (multi-line RX). */
static void log_append(const char *tag, const char *body, lv_color_t color)
{
    if (!s_log_list) return;

    char line[200];
    int n = snprintf(line, sizeof(line), "[%s] %s", tag, body ? body : "");
    if (n < 0) return;

    lv_obj_t *item = lv_list_add_text(s_log_list, line);
    lv_obj_set_style_text_color(item, color, 0);

    /* Cap list length — drop the oldest entry when over the limit. */
    uint32_t cnt = lv_obj_get_child_cnt(s_log_list);
    if (cnt > LOG_LIST_MAX) {
        lv_obj_t *oldest = lv_obj_get_child(s_log_list, 0);
        if (oldest) lv_obj_del(oldest);
    }

    /* Keep the newest line visible. */
    lv_obj_scroll_to_y(s_log_list, LV_COORD_MAX, LV_ANIM_OFF);
}

/* ================================================================
 * Display task
 * ================================================================ */

static void display_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "Display task started");

    /* ---- 1. LCD (use the DEFAULT pin macro set — matches cc hardware) ---- */
    esp_err_t ret = lcd_driver_init(
        LCD_SPI_CS_DEFAULT, LCD_SPI_SCK_DEFAULT, LCD_SPI_MOSI_DEFAULT,
        LCD_SPI_MISO_DEFAULT, LCD_DC_DEFAULT, LCD_RESET_DEFAULT, LCD_BACKLIGHT_DEFAULT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LCD driver init failed: %s", esp_err_to_name(ret));
        vTaskDelete(NULL);
        return;
    }

    /* ---- 2. Touch (optional — continue if it fails) ---- */
    ret = touch_driver_init(TOUCH_I2C_SDA_DEFAULT, TOUCH_I2C_SCL_DEFAULT,
                            TOUCH_INT_DEFAULT, TOUCH_RESET_DEFAULT);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Touch driver init failed: %s (continuing without touch)",
                 esp_err_to_name(ret));
    }

    /* ---- 3. LVGL core ---- */
    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_stack = 12288;   /* default 7168 overflowed on styled objects */
    ret = lvgl_port_init(&lvgl_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LVGL port init failed: %s", esp_err_to_name(ret));
        vTaskDelete(NULL);
        return;
    }

    /* ---- 4. Display (landscape 320x240 via swap_xy) ---- */
    esp_lcd_panel_handle_t lcd_panel = (esp_lcd_panel_handle_t)lcd_driver_get_panel_handle();
    if (!lcd_panel) {
        ESP_LOGE(TAG, "LCD panel handle is NULL");
        vTaskDelete(NULL);
        return;
    }

    lvgl_port_display_cfg_t disp_cfg = {
        .io_handle     = lcd_driver_get_io_handle(),
        .panel_handle  = lcd_panel,
        .hres          = LCD_HEIGHT,           /* 320 px landscape */
        .vres          = LCD_WIDTH,            /* 240 px landscape */
        .buffer_size   = LCD_HEIGHT * 10,
        .double_buffer = false,
        .rotation = {
            .swap_xy  = true,
            .mirror_x = false,
            .mirror_y = false,
        },
        .flags = {
            .buff_dma    = true,    /* internal DMA RAM — PSRAM buffer banding on S3 */
            .buff_spiram = false,
        },
    };
    lv_disp_t *disp = lvgl_port_add_disp(&disp_cfg);
    if (!disp) {
        ESP_LOGE(TAG, "LVGL display init failed");
        vTaskDelete(NULL);
        return;
    }

    /* ---- 5. Touch indev (driver struct MUST be static — LVGL keeps a pointer) ---- */
    static lv_indev_drv_t indev_drv;
    if (touch_driver_get_i2c_handle()) {
        lv_indev_drv_init(&indev_drv);
        indev_drv.type    = LV_INDEV_TYPE_POINTER;
        indev_drv.disp    = disp;
        indev_drv.read_cb = touch_read_cb;
        lv_indev_t *indev = lv_indev_drv_register(&indev_drv);
        if (!indev) {
            ESP_LOGW(TAG, "Touch input registration failed");
        }
    }

    /* ---- 6. UART1 AT channel ---- */
    ret = at_uart_init();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "UART1 init failed: %s (AT buttons will not work)",
                 esp_err_to_name(ret));
    }

    /* ---- 6b. GPIO3 pulse output (button D) ---- */
    gpio3_pulse_init();

    /* ---- 7. Build UI under the LVGL lock ---- */
    lvgl_port_lock(portMAX_DELAY);

    lv_obj_t *scr = lv_disp_get_scr_act(disp);

    /* Message log list — fills the area above the buttons. */
    s_log_list = lv_list_create(scr);
    lv_obj_set_size(s_log_list, 312, 150);
    lv_obj_align(s_log_list, LV_ALIGN_TOP_MID, 0, 6);

    /* Four bottom-nav buttons: A B C D, same positions/colors as cc's four
     * nav buttons (Main/MB/Sys/OTA). */
    create_nav_btn(scr, 4,   "Check",  0x0000FF, btn_a_cb);   /* blue   */
    create_nav_btn(scr, 83,  "Set",    0x00FF00, btn_b_cb);   /* green  */
    create_nav_btn(scr, 162, "Time",   0xFF0000, btn_c_cb);   /* red    */
    create_nav_btn(scr, 241, "Reboot", 0xFFFF00, btn_d_cb);   /* yellow */

    /* Seed the log with a hint line. */
    log_append("TX", "Ready.", lv_color_hex(0x555555));

    lvgl_port_unlock();

    ESP_LOGI(TAG, "UI created, entering message loop");

    /* ---- 8. Drain the UI message queue and update the log ---- */
    QueueHandle_t q = at_uart_get_msg_queue();
    ui_msg_t msg;
    while (1) {
        if (q && xQueueReceive(q, &msg, pdMS_TO_TICKS(200)) == pdTRUE) {
            if (lvgl_port_lock(100)) {
                if (msg.type == MSG_TX) {
                    log_append("TX", msg.text, lv_color_hex(0x0000CC));   /* dark blue */
                } else {
                    log_append("RX", msg.text, lv_color_hex(0x006600));   /* dark green */
                }
                lvgl_port_unlock();
            }
        }
    }
}

/* ================================================================
 * Public API
 * ================================================================ */

esp_err_t display_manager_init(void)
{
    BaseType_t ret = xTaskCreatePinnedToCore(
        display_task,
        "display",
        16384,   /* UI creation with styles needs headroom */
        NULL,
        3,       /* priority */
        &s_display_task,
        0);      /* core 0 */

    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create display task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Display manager initialized");
    return ESP_OK;
}
