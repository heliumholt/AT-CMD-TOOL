/*
 * at_uart.c — UART1 AT channel to the AIR780E 4G module.
 *
 *   TX = GPIO47, RX = GPIO48, 115200 8N1, UART_NUM_1.
 *
 * Responsibilities:
 *   - Send AT commands from the UI buttons:
 *       Check -> "AT+COPS?",  Set -> "AT+COPS=1,2,\"45204\",7",  Time -> "AT+CCLK?"
 *     (see display_manager.c).
 *   - Receive the module's multi-line responses and pack each complete
 *     response into a single MSG_RX message.
 *   - Hand TX/RX messages to the UI via a FreeRTOS queue.
 *
 * The UART layer never touches LVGL — only the display task reads the queue
 * and updates the UI (under the LVGL lock).
 */
#include "at_uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "at_uart";

/* RX buffer / response accumulation. resp is kept NUL-terminated so the
 * OK/ERROR search can use strstr(). Only the RX task touches these. */
#define RESP_BUF_SIZE   168
static char     s_resp[RESP_BUF_SIZE];
static int      s_resp_len = 0;
static uint64_t s_last_byte_us = 0;

/* A complete response is assumed done when the buffer contains OK or ERROR,
 * or when 300ms pass with no new bytes (idle timeout covers URCs / unsolicited
 * replies that don't terminate in OK). */
#define RX_IDLE_TIMEOUT_US  300000

static QueueHandle_t s_msg_queue = NULL;
static TaskHandle_t  s_rx_task   = NULL;

/* ================================================================
 * Internal helpers
 * ================================================================ */

static void resp_reset(void)
{
    s_resp_len = 0;
    s_resp[0] = '\0';
}

static void resp_append_byte(uint8_t b)
{
    /* Drop CR; keep LF so the label renders multiple lines naturally. */
    if (b == '\r') return;
    if (s_resp_len < RESP_BUF_SIZE - 1) {
        s_resp[s_resp_len++] = (char)b;
        s_resp[s_resp_len] = '\0';
    }
}

static bool resp_has_terminator(void)
{
    /* OK / ERROR normally end an AT response. Either appearing anywhere in the
     * accumulated buffer is treated as end-of-response. */
    if (strstr(s_resp, "OK") != NULL) return true;
    if (strstr(s_resp, "ERROR") != NULL) return true;
    return false;
}

static void resp_flush(void)
{
    if (s_resp_len == 0) return;

    /* Trim trailing whitespace / newlines for a tidy one-line tail. */
    while (s_resp_len > 0 &&
           (s_resp[s_resp_len - 1] == '\n' ||
            s_resp[s_resp_len - 1] == ' '  ||
            s_resp[s_resp_len - 1] == '\t')) {
        s_resp[--s_resp_len] = '\0';
    }

    if (s_resp_len > 0 && s_msg_queue) {
        ui_msg_t msg;
        msg.type = MSG_RX;
        memcpy(msg.text, s_resp, sizeof(msg.text) - 1);
        msg.text[sizeof(msg.text) - 1] = '\0';
        /* Drop on full queue — never block the RX task. */
        xQueueSend(s_msg_queue, &msg, 0);
    }

    resp_reset();
}

/* ================================================================
 * RX task
 * ================================================================ */

static void at_uart_rx_task(void *arg)
{
    ESP_LOGI(TAG, "RX task started (UART%d, tx=%d, rx=%d, %d 8N1)",
             AT_UART_PORT, AT_UART_TX_PIN, AT_UART_RX_PIN, AT_UART_BAUDRATE);

    uint8_t buf[64];
    resp_reset();
    s_last_byte_us = esp_timer_get_time();

    while (1) {
        int n = uart_read_bytes(AT_UART_PORT, buf, sizeof(buf), pdMS_TO_TICKS(50));
        uint64_t now_us = esp_timer_get_time();

        if (n > 0) {
            s_last_byte_us = now_us;
            for (int i = 0; i < n; i++) {
                resp_append_byte(buf[i]);
            }
            if (resp_has_terminator()) {
                resp_flush();
            }
        } else {
            /* Idle timeout: a non-empty buffer that has been silent for a while
             * is a complete (possibly non-OK) response. */
            if (s_resp_len > 0 &&
                (now_us - s_last_byte_us) > RX_IDLE_TIMEOUT_US) {
                resp_flush();
            }
        }
    }
}

/* ================================================================
 * Public API
 * ================================================================ */

esp_err_t at_uart_init(void)
{
    ESP_LOGI(TAG, "Initializing UART%d: tx=%d, rx=%d, %d baud 8N1",
             AT_UART_PORT, AT_UART_TX_PIN, AT_UART_RX_PIN, AT_UART_BAUDRATE);

    uart_config_t uart_cfg = {
        .baud_rate  = AT_UART_BAUDRATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t ret = uart_param_config(AT_UART_PORT, &uart_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = uart_set_pin(AT_UART_PORT, AT_UART_TX_PIN, AT_UART_RX_PIN,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = uart_driver_install(AT_UART_PORT, 1024, 512, 0, NULL, 0);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "uart_driver_install failed: %s", esp_err_to_name(ret));
        return ret;
    }

    if (!s_msg_queue) {
        s_msg_queue = xQueueCreate(16, sizeof(ui_msg_t));
        if (!s_msg_queue) {
            ESP_LOGE(TAG, "Failed to create message queue");
            return ESP_ERR_NO_MEM;
        }
    }

    if (!s_rx_task) {
        BaseType_t tr = xTaskCreatePinnedToCore(at_uart_rx_task, "at_rx", 4096,
                                                NULL, 2, &s_rx_task, 0);
        if (tr != pdPASS) {
            ESP_LOGE(TAG, "Failed to create RX task");
            return ESP_FAIL;
        }
    }

    ESP_LOGI(TAG, "UART1 AT channel ready");
    return ESP_OK;
}

void at_uart_send(const char *cmd)
{
    if (!cmd) return;

    size_t len = strlen(cmd);
    int written = uart_write_bytes(AT_UART_PORT, cmd, len);
    if (written < 0) {
        ESP_LOGW(TAG, "uart_write_bytes failed");
    }

    /* Post the command (trimmed of trailing \r\n / spaces) as a TX message. */
    ui_msg_t msg;
    msg.type = MSG_TX;
    size_t n = len;
    if (n > sizeof(msg.text) - 1) n = sizeof(msg.text) - 1;
    memcpy(msg.text, cmd, n);
    msg.text[n] = '\0';
    while (n > 0 &&
           (msg.text[n - 1] == '\r' || msg.text[n - 1] == '\n' || msg.text[n - 1] == ' ')) {
        msg.text[--n] = '\0';
    }

    if (s_msg_queue) {
        xQueueSend(s_msg_queue, &msg, 0);
    }
}

QueueHandle_t at_uart_get_msg_queue(void)
{
    return s_msg_queue;
}
