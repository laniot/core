#ifndef UART_BROADCAST_H
#define UART_BROADCAST_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Callback type for UART data subscribers
typedef void (*uart_data_callback_t)(const uint8_t *data, size_t len, void *user_data);

// Initialize UART broadcast service
void uart_broadcast_init(void);

// Subscribe to UART data (returns subscription ID, -1 on error)
int uart_broadcast_subscribe(uart_data_callback_t callback, void *user_data);

// Unsubscribe from UART data
void uart_broadcast_unsubscribe(int subscription_id);

// Get number of active subscribers
int uart_broadcast_get_subscriber_count(void);

#ifdef __cplusplus
}
#endif

#endif // UART_BROADCAST_H
