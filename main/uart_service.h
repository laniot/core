#ifndef UART_SERVICE_H
#define UART_SERVICE_H

#include <stdbool.h>
#include "esp_http_server.h"

typedef bool (*uart_auth_cb_t)(httpd_req_t *req);

typedef struct {
    int baud_rate;     // e.g., 9600, 115200
    int data_bits;     // 5,6,7,8
    int parity;        // 0=None,1=Even,2=Odd,3=Mark,4=Space
    int stop_bits;     // 1 or 2
} uart_config_web_t;

void uart_service_init(void);

// Config accessors
typedef struct {
    int baud_rate;     // 9600..115200
    int data_bits;     // 5,6,7,8
    int parity;        // 0=None,1=Even,2=Odd,3=Mark,4=Space
    int stop_bits;     // 1 or 2
} uart_service_cfg_t;

void uart_service_get_cfg(uart_service_cfg_t *out);
void uart_service_set_cfg(const uart_service_cfg_t *in);
void uart_service_apply(void);

// Streaming control
void uart_service_connect(void);
void uart_service_disconnect(void);
bool uart_service_is_streaming(void);

// Stream HTTP handler (chunked). Returns when disconnected.
esp_err_t uart_service_stream(httpd_req_t *req);


#endif // UART_SERVICE_H


