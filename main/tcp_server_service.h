#ifndef TCP_SERVER_SERVICE_H
#define TCP_SERVER_SERVICE_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// TCP Server worker states
typedef enum {
    TCP_SERVER_STOPPED = 0,
    TCP_SERVER_STARTING,
    TCP_SERVER_RUNNING,
    TCP_SERVER_STOPPING
} tcp_server_state_t;

// TCP Server metrics
typedef struct {
    uint32_t tcp_client_count;
    uint64_t bytes_sent;
    uint64_t bytes_received;
    uint32_t send_errors;
} tcp_server_metrics_t;

// Initialize TCP server service (call once at startup)
void tcp_server_service_init(void);

// Set enabled state and persist to NVS
void tcp_server_service_set_enabled(bool enabled);

// Get current enabled state
bool tcp_server_service_is_enabled(void);

// Set TCP server port and persist to NVS
void tcp_server_service_set_port(uint16_t port);

// Get current TCP server port
uint16_t tcp_server_service_get_port(void);

// Get current worker state
tcp_server_state_t tcp_server_service_get_state(void);

// Get metrics
tcp_server_metrics_t tcp_server_service_get_metrics(void);

// Broadcast data to all connected TCP clients
esp_err_t tcp_server_service_broadcast(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif // TCP_SERVER_SERVICE_H
