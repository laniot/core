#ifndef WSS_SERVICE_H
#define WSS_SERVICE_H

#include "sdkconfig.h"
#include "esp_http_server.h"
#include <stdbool.h>
#include <stdint.h>

typedef bool (*wss_auth_cb_t)(httpd_req_t *req);

// Worker states
typedef enum {
    WSS_WORKER_STOPPED = 0,
    WSS_WORKER_STARTING,
    WSS_WORKER_RUNNING,
    WSS_WORKER_STOPPING
} wss_worker_state_t;

// Metrics structure
typedef struct {
    uint32_t ws_client_count;
    wss_worker_state_t worker_state;
    uint64_t bytes_in;
    uint64_t bytes_out;
    uint32_t drops;
    uint32_t heap_free;
    uint32_t stack_high_watermark;
} wss_metrics_t;

void wss_service_init(void);
void wss_service_register_api(httpd_handle_t server, wss_auth_cb_t auth_cb);
void wss_service_maybe_register_ws(httpd_handle_t server, wss_auth_cb_t auth_cb);
bool wss_service_is_enabled(void);
void wss_service_set_enabled(bool enabled);

// Broadcast a UTF-8 text message to all connected WS clients (non-blocking)
void wss_service_broadcast_text(const char *message);

// Client connection callbacks
void wss_service_on_client_open(int sockfd);
void wss_service_on_client_close(int sockfd);

// Get current metrics
void wss_service_get_metrics(wss_metrics_t *metrics);

#endif // WSS_SERVICE_H


