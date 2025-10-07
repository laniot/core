#include "tcp_server_service.h"
#include "uart_service.h"
#include "uart_broadcast.h"
#include "wss_service.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lwip/err.h"
#include "lwip/sockets.h"
#include "lwip/sys.h"
#include "lwip/netdb.h"
#include "lwip/tcp.h"
#include "driver/uart.h"
#include <netinet/tcp.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "TCP_SERVER";

// Configuration
#include "app_config.h"

#define MAX_TCP_CLIENTS       8
#define UART_PORT             (APP_CFG_UART_PORT==0?UART_NUM_0:(APP_CFG_UART_PORT==1?UART_NUM_1:UART_NUM_2))
#define UART_RX_GPIO          APP_CFG_UART_RX_GPIO
#define UART_TX_GPIO          APP_CFG_UART_TX_GPIO
#define UART_BUF_SIZE         1024
#define TCP_RECV_BUF_SIZE     1024
#define WORKER_TASK_PRIORITY  (configMAX_PRIORITIES - 3)
#define WORKER_STACK_SIZE     6144

// Global state
static bool g_enabled = APP_CFG_TCP_SERVER_ENABLED_DEFAULT;
static uint16_t g_port = APP_CFG_TCP_SERVER_PORT_DEFAULT;
static SemaphoreHandle_t g_mutex = NULL;

// Worker state
static volatile tcp_server_state_t g_worker_state = TCP_SERVER_STOPPED;
static TaskHandle_t g_worker_task = NULL;
static volatile uint32_t g_tcp_client_count = 0;
static volatile bool g_stop_requested = false;
static int g_listen_sock = -1;
static int g_uart_subscription_id = -1;

// Metrics
static tcp_server_metrics_t g_metrics = {0};

// Client tracking
typedef struct {
    int sockfd;
    bool active;
    struct sockaddr_in addr;
} tcp_client_t;

static tcp_client_t g_clients[MAX_TCP_CLIENTS] = {0};

// Forward declarations
static void tcp_server_task(void *arg);
static void tcp_server_start(void);
static void tcp_server_stop(void);

// Remove client (requires g_mutex held)
static inline void remove_client_locked(int idx)
{
    if (idx < 0 || idx >= MAX_TCP_CLIENTS) return;
    if (!g_clients[idx].active) return;
    
    int sockfd = g_clients[idx].sockfd;
    g_clients[idx].active = false;
    g_tcp_client_count--;
    g_metrics.tcp_client_count = g_tcp_client_count;
    
    if (sockfd >= 0) {
        close(sockfd);
    }
    
    ESP_LOGI(TAG, "Client removed (slot=%d, sockfd=%d, total=%d)", idx, sockfd, g_tcp_client_count);
}

// UART data callback - called by uart_broadcast when data arrives
static void on_uart_data(const uint8_t *data, size_t len, void *user_data)
{
    // Broadcast to all TCP clients
    tcp_server_service_broadcast(data, len);
}

// Initialize TCP server service
void tcp_server_service_init(void)
{
    // Create mutex for thread safety
    g_mutex = xSemaphoreCreateMutex();
    if (!g_mutex) {
        ESP_LOGE(TAG, "Failed to create mutex");
        return;
    }

    // Load enabled state and port from NVS
    nvs_handle_t h;
    if (nvs_open("tcp_server", NVS_READONLY, &h) == ESP_OK) {
        uint8_t enabled = 0;
        esp_err_t err = nvs_get_u8(h, "enabled", &enabled);
        if (err == ESP_OK) {
            g_enabled = (enabled != 0);
        }
        
        uint16_t port = 0;
        err = nvs_get_u16(h, "port", &port);
        if (err == ESP_OK && port > 0) {
            g_port = port;
        }
        
        nvs_close(h);
    }

    ESP_LOGI(TAG, "TCP server service initialized, enabled=%d, port=%d", g_enabled, g_port);
    
    // Subscribe to UART broadcast
    g_uart_subscription_id = uart_broadcast_subscribe(on_uart_data, NULL);
    if (g_uart_subscription_id >= 0) {
        ESP_LOGI(TAG, "Subscribed to UART broadcast (id=%d)", g_uart_subscription_id);
    } else {
        ESP_LOGW(TAG, "Failed to subscribe to UART broadcast");
    }
    
    // Start server if it was enabled
    if (g_enabled) {
        ESP_LOGI(TAG, "TCP server was enabled, starting automatically");
        tcp_server_start();
    }
}

// Set enabled state and persist
void tcp_server_service_set_enabled(bool enabled)
{
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    if (g_enabled == enabled) {
        xSemaphoreGive(g_mutex);
        return;
    }

    g_enabled = enabled;
    
    // Persist to NVS
    nvs_handle_t h;
    if (nvs_open("tcp_server", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "enabled", enabled ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }

    // Handle state change
    if (enabled) {
        tcp_server_start();
    } else {
        tcp_server_stop();
    }
    
    xSemaphoreGive(g_mutex);
    ESP_LOGI(TAG, "TCP server service %s", enabled ? "enabled" : "disabled");
}

bool tcp_server_service_is_enabled(void)
{
    return g_enabled;
}

// Set TCP server port and persist
void tcp_server_service_set_port(uint16_t port)
{
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    if (g_port == port) {
        xSemaphoreGive(g_mutex);
        return;
    }

    g_port = port;
    
    // Persist to NVS
    nvs_handle_t h;
    if (nvs_open("tcp_server", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, "port", port);
        nvs_commit(h);
        nvs_close(h);
    }

    // Restart server if running
    if (g_enabled && g_worker_state == TCP_SERVER_RUNNING) {
        ESP_LOGI(TAG, "Port changed to %d, restarting server", port);
        tcp_server_stop();
        vTaskDelay(pdMS_TO_TICKS(500));
        tcp_server_start();
    }
    
    xSemaphoreGive(g_mutex);
    ESP_LOGI(TAG, "TCP server port set to %d", port);
}

uint16_t tcp_server_service_get_port(void)
{
    return g_port;
}

tcp_server_state_t tcp_server_service_get_state(void)
{
    return g_worker_state;
}

tcp_server_metrics_t tcp_server_service_get_metrics(void)
{
    return g_metrics;
}

// Broadcast data to all connected TCP clients
esp_err_t tcp_server_service_broadcast(const uint8_t *data, size_t len)
{
    if (!g_enabled || g_worker_state != TCP_SERVER_RUNNING) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    for (int i = 0; i < MAX_TCP_CLIENTS; i++) {
        if (g_clients[i].active) {
            int sent = send(g_clients[i].sockfd, data, len, 0);
            if (sent < 0) {
                ESP_LOGW(TAG, "Failed to send to client %d: errno=%d", i, errno);
                g_metrics.send_errors++;
                remove_client_locked(i);
            } else {
                g_metrics.bytes_sent += sent;
            }
        }
    }
    
    xSemaphoreGive(g_mutex);
    return ESP_OK;
}

// TCP server worker task
static void tcp_server_task(void *arg)
{
    ESP_LOGI(TAG, "=== TCP SERVER TASK STARTING ON PORT %d ===", g_port);
    g_worker_state = TCP_SERVER_STARTING;

    // Create listening socket
    g_listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (g_listen_sock < 0) {
        ESP_LOGE(TAG, "Unable to create socket: errno %d", errno);
        g_worker_state = TCP_SERVER_STOPPED;
        vTaskDelete(NULL);
        return;
    }

    // Set socket to reuse address
    int opt = 1;
    setsockopt(g_listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // Bind socket
    struct sockaddr_in dest_addr;
    dest_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(g_port);

    int err = bind(g_listen_sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
    if (err != 0) {
        ESP_LOGE(TAG, "Socket unable to bind: errno %d", errno);
        close(g_listen_sock);
        g_listen_sock = -1;
        g_worker_state = TCP_SERVER_STOPPED;
        vTaskDelete(NULL);
        return;
    }

    // Listen
    err = listen(g_listen_sock, MAX_TCP_CLIENTS);
    if (err != 0) {
        ESP_LOGE(TAG, "Error occurred during listen: errno %d", errno);
        close(g_listen_sock);
        g_listen_sock = -1;
        g_worker_state = TCP_SERVER_STOPPED;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "=== TCP SERVER LISTENING ON PORT %d ===", g_port);
    g_worker_state = TCP_SERVER_RUNNING;

    // Set socket to non-blocking for accept
    int flags = fcntl(g_listen_sock, F_GETFL, 0);
    fcntl(g_listen_sock, F_SETFL, flags | O_NONBLOCK);

    uint8_t tcp_buffer[TCP_RECV_BUF_SIZE];

    while (!g_stop_requested) {
        // Accept new connections
        struct sockaddr_in source_addr;
        socklen_t addr_len = sizeof(source_addr);
        int new_sock = accept(g_listen_sock, (struct sockaddr *)&source_addr, &addr_len);
        
        if (new_sock >= 0) {
            // Find free slot
            xSemaphoreTake(g_mutex, portMAX_DELAY);
            int slot = -1;
            for (int i = 0; i < MAX_TCP_CLIENTS; i++) {
                if (!g_clients[i].active) {
                    slot = i;
                    break;
                }
            }
            
            if (slot >= 0) {
                g_clients[slot].sockfd = new_sock;
                g_clients[slot].active = true;
                g_clients[slot].addr = source_addr;
                g_tcp_client_count++;
                g_metrics.tcp_client_count = g_tcp_client_count;
                
                ESP_LOGI(TAG, "=== TCP CLIENT CONNECTED === (slot=%d, sockfd=%d, total=%d)", 
                         slot, new_sock, g_tcp_client_count);
                
                // Set socket to non-blocking
                int flags = fcntl(new_sock, F_GETFL, 0);
                fcntl(new_sock, F_SETFL, flags | O_NONBLOCK);
                
                // Disable Nagle's algorithm for immediate send (no buffering)
                int nodelay = 1;
                setsockopt(new_sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
            } else {
                ESP_LOGW(TAG, "Max clients reached, rejecting connection");
                close(new_sock);
            }
            xSemaphoreGive(g_mutex);
        }

        // Note: UART data is now received via uart_broadcast callback
        // No need to read UART here - it's handled by the broadcast service

        // Read from TCP clients and send to UART
        xSemaphoreTake(g_mutex, portMAX_DELAY);
        for (int i = 0; i < MAX_TCP_CLIENTS; i++) {
            if (g_clients[i].active) {
                int len = recv(g_clients[i].sockfd, tcp_buffer, sizeof(tcp_buffer), MSG_DONTWAIT);
                if (len > 0) {
                    g_metrics.bytes_received += len;
                    // Send to UART
                    uart_write_bytes(UART_PORT, (const char*)tcp_buffer, len);
                } else if (len == 0 || (len < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                    // Connection closed or error
                    ESP_LOGI(TAG, "Client %d disconnected", i);
                    remove_client_locked(i);
                }
            }
        }
        xSemaphoreGive(g_mutex);

        // Small delay to prevent tight loop, but keep it responsive
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    // Cleanup
    ESP_LOGI(TAG, "TCP server task stopping");
    g_worker_state = TCP_SERVER_STOPPING;

    xSemaphoreTake(g_mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_TCP_CLIENTS; i++) {
        if (g_clients[i].active) {
            remove_client_locked(i);
        }
    }
    xSemaphoreGive(g_mutex);

    if (g_listen_sock >= 0) {
        close(g_listen_sock);
        g_listen_sock = -1;
    }

    g_worker_state = TCP_SERVER_STOPPED;
    g_worker_task = NULL;
    ESP_LOGI(TAG, "TCP server task stopped");
    vTaskDelete(NULL);
}

// Start TCP server worker
static void tcp_server_start(void)
{
    if (g_worker_state != TCP_SERVER_STOPPED) {
        ESP_LOGW(TAG, "TCP server already running or starting");
        return;
    }

    g_stop_requested = false;
    
    BaseType_t ret = xTaskCreate(tcp_server_task, "tcp_server", WORKER_STACK_SIZE, 
                                  NULL, WORKER_TASK_PRIORITY, &g_worker_task);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create TCP server task");
        g_worker_state = TCP_SERVER_STOPPED;
    }
}

// Stop TCP server worker
static void tcp_server_stop(void)
{
    if (g_worker_state == TCP_SERVER_STOPPED) {
        return;
    }

    ESP_LOGI(TAG, "Stopping TCP server");
    g_stop_requested = true;

    // Wait for task to stop
    int timeout = 50; // 5 seconds
    while (g_worker_state != TCP_SERVER_STOPPED && timeout > 0) {
        vTaskDelay(pdMS_TO_TICKS(100));
        timeout--;
    }

    if (g_worker_state != TCP_SERVER_STOPPED) {
        ESP_LOGW(TAG, "TCP server task did not stop gracefully");
    }
}
