#pragma once

#include "esp_err.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

/* UART1 channel connected to the AIR780E 4G module.
 * GPIO47 = UART1_TXD, GPIO48 = UART1_RXD, 115200 8N1. */
#define AT_UART_PORT        UART_NUM_1
#define AT_UART_TX_PIN      47
#define AT_UART_RX_PIN      48
#define AT_UART_BAUDRATE    115200

/* A message handed from the UART layer to the UI for display. */
typedef enum {
    MSG_TX,   /* a command we sent */
    MSG_RX,   /* a response we received */
} msg_type_t;

typedef struct {
    msg_type_t type;
    char text[168];   /* AT command (no \r\n) or one full RX response */
} ui_msg_t;

/**
 * Initialize UART1, install the driver, start the RX task, and create the
 * UI message queue. Safe to call once from the display task.
 *
 * @return ESP_OK on success
 */
esp_err_t at_uart_init(void);

/**
 * Send an AT command string (it should already end with "\r\n") to the
 * AIR780E over UART1. Also posts a MSG_TX (command text with trailing
 * whitespace trimmed) to the UI queue for display.
 *
 * @param cmd  NUL-terminated AT command, e.g. "AT+COPS?\r\n"
 */
void at_uart_send(const char *cmd);

/**
 * Get the handle of the UI message queue. The display task drains it.
 *
 * @return Queue handle, or NULL before at_uart_init()
 */
QueueHandle_t at_uart_get_msg_queue(void);

#ifdef __cplusplus
}
#endif
