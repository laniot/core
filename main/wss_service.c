#include "wss_service.h"
#include "uart_service.h"
#include "uart_broadcast.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"
#include "driver/uart.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "WSS_SERVICE";

// Configuration
#include "app_config.h"

#define MAX_WS_CLIENTS        APP_CFG_WSS_MAX_CLIENTS
#define UART_PORT             (APP_CFG_UART_PORT==0?UART_NUM_0:(APP_CFG_UART_PORT==1?UART_NUM_1:UART_NUM_2))
#define UART_RX_GPIO          APP_CFG_UART_RX_GPIO
#define UART_TX_GPIO          APP_CFG_UART_TX_GPIO
#define UART_BUF_SIZE         2048
#define WS_SEND_QUEUE_SIZE    APP_CFG_WSS_QUEUE_SIZE
#define DEBOUNCE_TIMER_MS 500
#define WORKER_TASK_PRIORITY (configMAX_PRIORITIES - 3)
#define WORKER_STACK_SIZE 4096

// Global state
static bool g_enabled = APP_CFG_WSS_ENABLED_DEFAULT;
static httpd_handle_t g_server_handle = NULL;
static bool g_ws_registered = false;
static SemaphoreHandle_t g_mutex = NULL;
static TimerHandle_t g_debounce_timer = NULL;

// Worker state
static volatile wss_worker_state_t g_worker_state = WSS_WORKER_STOPPED;
static TaskHandle_t g_worker_task = NULL;
static volatile uint32_t g_ws_client_count = 0;
static volatile bool g_stop_requested = false;
static int g_uart_subscription_id = -1;

// Metrics
static wss_metrics_t g_metrics = {0};

// Client tracking
typedef struct {
    int sockfd;
    bool active;
    uint32_t send_queue_size;
} ws_client_t;

static ws_client_t g_clients[MAX_WS_CLIENTS] = {0};

// Forward declarations
static void uart_worker_task(void *arg);
static void uart_worker_start(void);
static void uart_worker_stop(void);
static void debounce_timer_callback(TimerHandle_t timer);
// Requires g_mutex held
static inline void remove_client_locked(int idx)
{
    if (idx < 0 || idx >= MAX_WS_CLIENTS) return;
    if (!g_clients[idx].active) return;
    int sockfd = g_clients[idx].sockfd;
    g_clients[idx].active = false;
    g_clients[idx].send_queue_size = 0;
    g_ws_client_count--;
    g_metrics.ws_client_count = g_ws_client_count;
    ESP_LOGI(TAG, "Client removed (slot=%d, sockfd=%d, total=%d)", idx, sockfd, g_ws_client_count);

    // If no clients remain, arm debounce to stop worker
    if (g_ws_client_count == 0 && g_worker_state == WSS_WORKER_RUNNING) {
        ESP_LOGI(TAG, "No clients left, starting debounce timer");
        if (xTimerIsTimerActive(g_debounce_timer)) {
            xTimerStop(g_debounce_timer, 0);
        }
        xTimerStart(g_debounce_timer, 0);
    }
}

// Initialize WSS service
void wss_service_init(void)
{
    // Create mutex for thread safety
    g_mutex = xSemaphoreCreateMutex();
    if (!g_mutex) {
        ESP_LOGE(TAG, "Failed to create mutex");
        return;
    }

    // Create debounce timer
    g_debounce_timer = xTimerCreate("wss_debounce", 
                                   pdMS_TO_TICKS(DEBOUNCE_TIMER_MS),
                                   pdFALSE, // One-shot
                                   NULL,
                                   debounce_timer_callback);
    if (!g_debounce_timer) {
        ESP_LOGE(TAG, "Failed to create debounce timer");
        return;
    }

    // Load enabled state from NVS, fall back to Kconfig default if missing
    nvs_handle_t h;
    if (nvs_open("wss", NVS_READONLY, &h) == ESP_OK) {
        uint8_t enabled = 0;
        esp_err_t err = nvs_get_u8(h, "enabled", &enabled);
        if (err == ESP_OK) {
            g_enabled = (enabled != 0);
        }
        nvs_close(h);
    }

    ESP_LOGI(TAG, "WSS service initialized, enabled=%d", g_enabled);
}

// Set enabled state and persist
void wss_service_set_enabled(bool enabled)
{
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    if (g_enabled == enabled) {
        xSemaphoreGive(g_mutex);
        return;
    }

    g_enabled = enabled;
    
    // Persist to NVS
    nvs_handle_t h;
    if (nvs_open("wss", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "enabled", enabled ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }

    // Handle state change
    if (!enabled && g_ws_registered) {
        // Stop UART worker first
        uart_worker_stop();
        
        // Close all clients (don't send messages, just mark inactive)
        for (int i = 0; i < MAX_WS_CLIENTS; i++) {
            if (g_clients[i].active) {
                g_clients[i].active = false;
            }
        }
        
        g_ws_client_count = 0;
        
        // Note: We don't unregister the handler here because it can cause
        // the HTTP server to hang if called during request processing.
        // The handler will simply reject new connections when g_enabled is false.
        // Mark as unregistered so it can be re-registered later if needed.
        g_ws_registered = false;
        ESP_LOGI(TAG, "WSS service disabled (handler remains registered but inactive)");
    }
    
    xSemaphoreGive(g_mutex);
    ESP_LOGI(TAG, "WSS service %s", enabled ? "enabled" : "disabled");
}

bool wss_service_is_enabled(void)
{
    return g_enabled;
}

// WebSocket handler
static esp_err_t ws_handler(httpd_req_t *req)
{
    if (!g_enabled) {
        ESP_LOGW(TAG, "WSS disabled, rejecting connection");
        return ESP_ERR_NOT_FOUND;
    }

    if (req->method == HTTP_GET) {
        ESP_LOGI(TAG, "WebSocket handshake initiated");
        // Track new client connection
        wss_service_on_client_open(httpd_req_to_sockfd(req));
        return ESP_OK; // Let ESP-IDF handle the upgrade
    }

    // Handle WebSocket frame
    httpd_ws_frame_t ws_pkt;
    uint8_t *buf = NULL;
    memset(&ws_pkt, 0, sizeof(httpd_ws_frame_t));
    
    esp_err_t ret = httpd_ws_recv_frame(req, &ws_pkt, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_ws_recv_frame failed: %s, client likely disconnected", esp_err_to_name(ret));
        int sockfd = httpd_req_to_sockfd(req);
        xSemaphoreTake(g_mutex, portMAX_DELAY);
        for (int i = 0; i < MAX_WS_CLIENTS; i++) {
            if (g_clients[i].active && g_clients[i].sockfd == sockfd) {
                remove_client_locked(i);
                break;
            }
        }
        xSemaphoreGive(g_mutex);
        return ret;
    }

    if (ws_pkt.len) {
        buf = calloc(1, ws_pkt.len + 1);
        if (buf == NULL) {
            ESP_LOGE(TAG, "Failed to calloc memory for buf");
            return ESP_ERR_NO_MEM;
        }
        ws_pkt.payload = buf;
        ret = httpd_ws_recv_frame(req, &ws_pkt, ws_pkt.len);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "httpd_ws_recv_frame failed: %s, client likely disconnected", esp_err_to_name(ret));
            free(buf);
            int sockfd = httpd_req_to_sockfd(req);
            xSemaphoreTake(g_mutex, portMAX_DELAY);
            for (int i = 0; i < MAX_WS_CLIENTS; i++) {
                if (g_clients[i].active && g_clients[i].sockfd == sockfd) {
                    remove_client_locked(i);
                    break;
                }
            }
            xSemaphoreGive(g_mutex);
            return ret;
        }
    }

    // Handle different frame types
    if (ws_pkt.type == HTTPD_WS_TYPE_TEXT) {
        ESP_LOGI(TAG, "Received text frame: %.*s", (int)ws_pkt.len, (char*)ws_pkt.payload);
        g_metrics.bytes_in += ws_pkt.len;
    } else if (ws_pkt.type == HTTPD_WS_TYPE_CLOSE) {
        ESP_LOGI(TAG, "WebSocket close frame received");
        int sockfd = httpd_req_to_sockfd(req);
        xSemaphoreTake(g_mutex, portMAX_DELAY);
        // Find client by sockfd and remove
        for (int i = 0; i < MAX_WS_CLIENTS; i++) {
            if (g_clients[i].active && g_clients[i].sockfd == sockfd) {
                remove_client_locked(i);
                break;
            }
        }
        xSemaphoreGive(g_mutex);
    } else if (ws_pkt.type == HTTPD_WS_TYPE_PING) {
        ESP_LOGD(TAG, "WebSocket ping received, sending pong");
        // Send pong response
        httpd_ws_frame_t pong_pkt = {
            .final = true,
            .fragmented = false,
            .type = HTTPD_WS_TYPE_PONG,
            .payload = ws_pkt.payload,
            .len = ws_pkt.len
        };
        httpd_ws_send_frame_async(g_server_handle, httpd_req_to_sockfd(req), &pong_pkt);
    } else if (ws_pkt.type == HTTPD_WS_TYPE_PONG) {
        ESP_LOGD(TAG, "WebSocket pong received");
    }

    if (buf) {
        free(buf);
    }
    return ESP_OK;
}

// Register WebSocket handler
void wss_service_maybe_register_ws(httpd_handle_t server, wss_auth_cb_t auth_cb)
{
    if (!server) return;
    
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    g_server_handle = server;
    
    // Register handler if enabled and not yet registered
    if (g_enabled && !g_ws_registered) {
        httpd_uri_t ws_uri = {
            .uri = "/ws",
            .method = HTTP_GET,
            .handler = ws_handler,
            .user_ctx = NULL,
            .is_websocket = true
        };
        
        if (httpd_register_uri_handler(server, &ws_uri) == ESP_OK) {
            g_ws_registered = true;
            ESP_LOGI(TAG, "WSS handler registered");
        } else {
            ESP_LOGE(TAG, "Failed to register WSS handler");
        }
    }
    // Note: We don't unregister when disabled to avoid server hangs
    // The handler itself checks g_enabled and rejects connections
    
    xSemaphoreGive(g_mutex);
}

// Client connection callbacks
void wss_service_on_client_open(int sockfd)
{
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    // Find empty slot
    int slot = -1;
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (!g_clients[i].active) {
            slot = i;
            break;
        }
    }
    
    if (slot == -1) {
        ESP_LOGW(TAG, "Max clients reached, rejecting connection");
        // Send 503 Service Unavailable
        httpd_ws_frame_t ws_pkt = {
            .final = true,
            .fragmented = false,
            .type = HTTPD_WS_TYPE_CLOSE,
            .payload = NULL,
            .len = 0
        };
        httpd_ws_send_frame_async(g_server_handle, sockfd, &ws_pkt);
        xSemaphoreGive(g_mutex);
        return;
    }
    
    // Cancel debounce timer if running
    if (xTimerIsTimerActive(g_debounce_timer)) {
        xTimerStop(g_debounce_timer, 0);
        ESP_LOGI(TAG, "Debounce timer cancelled");
    }
    
    // Add client
    g_clients[slot].sockfd = sockfd;
    g_clients[slot].active = true;
    g_clients[slot].send_queue_size = 0;
    g_ws_client_count++;
    g_metrics.ws_client_count = g_ws_client_count;
    
    ESP_LOGI(TAG, "Client connected (slot=%d, sockfd=%d, total=%d)", slot, sockfd, g_ws_client_count);

    // Send a small greeting to confirm WS outbound works
    if (g_server_handle) {
        const char *hello = "WS connected";
        httpd_ws_frame_t hello_pkt = {
            .final = true,
            .fragmented = false,
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)hello,
            .len = strlen(hello)
        };
        esp_err_t sret = httpd_ws_send_frame_async(g_server_handle, sockfd, &hello_pkt);
        if (sret == ESP_OK) {
            ESP_LOGD(TAG, "Sent hello to client sockfd=%d", sockfd);
        } else {
            ESP_LOGW(TAG, "Failed sending hello to client sockfd=%d: %s", sockfd, esp_err_to_name(sret));
        }
    }
    
    // Start worker if first client
    if (g_ws_client_count == 1 && g_worker_state == WSS_WORKER_STOPPED) {
        uart_worker_start();
    }
    
    xSemaphoreGive(g_mutex);
}

void wss_service_on_client_close(int sockfd)
{
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (g_clients[i].active && g_clients[i].sockfd == sockfd) {
            remove_client_locked(i);
            break;
        }
    }
    xSemaphoreGive(g_mutex);
}

// Debounce timer callback
static void debounce_timer_callback(TimerHandle_t timer)
{
    // Keep this minimal: Timer Service task must not block or do heavy logging
    if (g_ws_client_count == 0 && g_worker_state == WSS_WORKER_RUNNING) {
        g_stop_requested = true; // worker will see this and exit
    }
}

// Broadcast text to all clients
void wss_service_broadcast_text(const char *message)
{
    if (!message || !g_server_handle) return;
    
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    size_t msg_len = strlen(message);
    if (msg_len == 0) {
        // Don't send empty TEXT frames (ESP_ERR_INVALID_ARG)
        xSemaphoreGive(g_mutex);
        return;
    }
    int active_clients = 0;
    int sent_count = 0;
    
    // Count active clients
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (g_clients[i].active) {
            active_clients++;
        }
    }
    
    if (active_clients == 0) {
        xSemaphoreGive(g_mutex);
        return; // No clients to send to
    }
    
    ESP_LOGD(TAG, "Broadcasting message (%d bytes) to %d clients: '%s'", msg_len, active_clients, message);
    
    httpd_ws_frame_t ws_pkt = {
        .final = true,
        .fragmented = false,
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t*)message,
        .len = msg_len
    };
    
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (g_clients[i].active) {
            // Check backpressure
            if (g_clients[i].send_queue_size > WS_SEND_QUEUE_SIZE) {
                ESP_LOGW(TAG, "Client %d queue full, dropping", g_clients[i].sockfd);
                // Close slow client
                httpd_ws_frame_t close_pkt = {
                    .final = true,
                    .fragmented = false,
                    .type = HTTPD_WS_TYPE_CLOSE,
                    .payload = NULL,
                    .len = 0
                };
                httpd_ws_send_frame_async(g_server_handle, g_clients[i].sockfd, &close_pkt);
                remove_client_locked(i);
                g_metrics.drops++;
                continue;
            }
            
            esp_err_t ret = httpd_ws_send_frame_async(g_server_handle, g_clients[i].sockfd, &ws_pkt);
            if (ret == ESP_OK) {
                g_clients[i].send_queue_size += msg_len;
                g_metrics.bytes_out += msg_len;
                sent_count++;
                ESP_LOGD(TAG, "Sent to client %d (sockfd=%d)", i, g_clients[i].sockfd);
            } else {
                ESP_LOGW(TAG, "Failed to send to client %d (sockfd=%d): %s", i, g_clients[i].sockfd, esp_err_to_name(ret));
                if (ret == ESP_ERR_INVALID_ARG || ret == ESP_ERR_INVALID_STATE) {
                    // Consider this socket invalid; remove it
                    remove_client_locked(i);
                }
            }
        }
    }
    
    ESP_LOGD(TAG, "Broadcast complete: sent to %d/%d clients", sent_count, active_clients);
    xSemaphoreGive(g_mutex);
}

// UART data callback - called by uart_broadcast when data arrives
static void on_uart_data(const uint8_t *data, size_t len, void *user_data)
{
    // For WSS, we send the raw data as text
    // Create a null-terminated string
    char *text = malloc(len + 1);
    if (text) {
        memcpy(text, data, len);
        text[len] = '\0';
        wss_service_broadcast_text(text);
        free(text);
        g_metrics.bytes_in += len;
    }
}

// Worker task - now just keeps the worker alive for metrics/state management
// UART data is received via uart_broadcast callback
static void uart_worker_task(void *arg)
{
    ESP_LOGI(TAG, "UART worker task started");
    g_worker_state = WSS_WORKER_RUNNING;
    g_metrics.worker_state = g_worker_state;
    g_stop_requested = false;
    
    ESP_LOGI(TAG, "Worker task entering main loop, state=%d", g_worker_state);
    
    while (g_worker_state == WSS_WORKER_RUNNING || g_worker_state == WSS_WORKER_STARTING) {
        if (g_stop_requested) {
            ESP_LOGI(TAG, "Stop requested, exiting worker loop");
            break;
        }
        
        // Update stack watermark
        g_metrics.stack_high_watermark = uxTaskGetStackHighWaterMark(NULL);
        
        // Just wait - data comes via callback
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    
    ESP_LOGI(TAG, "UART worker task stopped");
    g_worker_state = WSS_WORKER_STOPPED;
    g_metrics.worker_state = g_worker_state;
    vTaskDelete(NULL);
}

// Start UART worker
static void uart_worker_start(void)
{
    if (g_worker_state != WSS_WORKER_STOPPED) {
        ESP_LOGW(TAG, "Worker already running or starting");
        return;
    }
    
    ESP_LOGI(TAG, "Starting UART worker");
    g_worker_state = WSS_WORKER_STARTING;
    g_metrics.worker_state = g_worker_state;
    g_stop_requested = false;
    
    // Subscribe to UART broadcast
    g_uart_subscription_id = uart_broadcast_subscribe(on_uart_data, NULL);
    if (g_uart_subscription_id >= 0) {
        ESP_LOGI(TAG, "Subscribed to UART broadcast (id=%d)", g_uart_subscription_id);
    } else {
        ESP_LOGW(TAG, "Failed to subscribe to UART broadcast");
    }
    
    // UART is already managed by uart_service, just create worker task
    if (xTaskCreate(uart_worker_task, "uart_worker", WORKER_STACK_SIZE, NULL, WORKER_TASK_PRIORITY, &g_worker_task) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to create worker task");
        g_worker_state = WSS_WORKER_STOPPED;
        return;
    }
    
    ESP_LOGI(TAG, "UART worker started successfully");
}

// Stop UART worker
static void uart_worker_stop(void)
{
    if (g_worker_state == WSS_WORKER_STOPPED || g_worker_state == WSS_WORKER_STOPPING) {
        return;
    }
    
    ESP_LOGI(TAG, "Stopping UART worker");
    g_worker_state = WSS_WORKER_STOPPING;
    g_metrics.worker_state = g_worker_state;
    
    // Unsubscribe from UART broadcast
    if (g_uart_subscription_id >= 0) {
        uart_broadcast_unsubscribe(g_uart_subscription_id);
        ESP_LOGI(TAG, "Unsubscribed from UART broadcast (id=%d)", g_uart_subscription_id);
        g_uart_subscription_id = -1;
    }
    
    // Request cooperative stop and wait for task to exit
    g_stop_requested = true;
    if (g_worker_task) {
        // Wait up to 1 second for the task to finish
        for (int i = 0; i < 10 && g_worker_state != WSS_WORKER_STOPPED; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        
        // If task is still running, force delete it
        if (g_worker_state != WSS_WORKER_STOPPED) {
            ESP_LOGW(TAG, "Force deleting worker task");
            vTaskDelete(g_worker_task);
            g_worker_state = WSS_WORKER_STOPPED;
            g_metrics.worker_state = g_worker_state;
        }
        
        g_worker_task = NULL;
    }
    
    ESP_LOGI(TAG, "UART worker stopped");
}

// Get metrics
void wss_service_get_metrics(wss_metrics_t *metrics)
{
    if (!metrics) return;
    
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    g_metrics.heap_free = esp_get_free_heap_size();
    *metrics = g_metrics;
    
    xSemaphoreGive(g_mutex);
}

// Stub functions for compatibility
void wss_service_register_api(httpd_handle_t server, wss_auth_cb_t auth_cb)
{
    // Implementation moved to main admin server
}