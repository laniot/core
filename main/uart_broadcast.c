#include "uart_broadcast.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "app_config.h"
#include <string.h>

static const char *TAG = "UART_BROADCAST";

#define MAX_SUBSCRIBERS 4
#define UART_PORT (APP_CFG_UART_PORT==0?UART_NUM_0:(APP_CFG_UART_PORT==1?UART_NUM_1:UART_NUM_2))
#define UART_BUF_SIZE 1024
#define WORKER_STACK_SIZE 4096

typedef struct {
    uart_data_callback_t callback;
    void *user_data;
    bool active;
} subscriber_t;

static subscriber_t g_subscribers[MAX_SUBSCRIBERS] = {0};
static SemaphoreHandle_t g_mutex = NULL;
static TaskHandle_t g_worker_task = NULL;
static volatile bool g_running = false;

// UART reader task
static void uart_broadcast_task(void *arg)
{
    uint8_t *buffer = malloc(UART_BUF_SIZE);
    if (!buffer) {
        ESP_LOGE(TAG, "Failed to allocate UART buffer");
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "UART broadcast task started");
    g_running = true;

    while (g_running) {
        // Read from UART with timeout
        int len = uart_read_bytes(UART_PORT, buffer, UART_BUF_SIZE, pdMS_TO_TICKS(100));
        
        if (len > 0) {
            // Broadcast to all subscribers
            xSemaphoreTake(g_mutex, portMAX_DELAY);
            
            for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
                if (g_subscribers[i].active && g_subscribers[i].callback) {
                    g_subscribers[i].callback(buffer, len, g_subscribers[i].user_data);
                }
            }
            
            xSemaphoreGive(g_mutex);
        }
        
        // Small delay to prevent tight loop
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    free(buffer);
    ESP_LOGI(TAG, "UART broadcast task stopped");
    g_worker_task = NULL;
    vTaskDelete(NULL);
}

void uart_broadcast_init(void)
{
    if (g_mutex != NULL) {
        ESP_LOGW(TAG, "Already initialized");
        return;
    }

    g_mutex = xSemaphoreCreateMutex();
    if (!g_mutex) {
        ESP_LOGE(TAG, "Failed to create mutex");
        return;
    }

    // Start UART broadcast task
    BaseType_t ret = xTaskCreate(uart_broadcast_task, "uart_broadcast", 
                                  WORKER_STACK_SIZE, NULL, 
                                  configMAX_PRIORITIES - 3, &g_worker_task);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create UART broadcast task");
        return;
    }

    ESP_LOGI(TAG, "UART broadcast service initialized on UART%d", APP_CFG_UART_PORT);
}

int uart_broadcast_subscribe(uart_data_callback_t callback, void *user_data)
{
    if (!callback || !g_mutex) {
        return -1;
    }

    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    int sub_id = -1;
    for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
        if (!g_subscribers[i].active) {
            g_subscribers[i].callback = callback;
            g_subscribers[i].user_data = user_data;
            g_subscribers[i].active = true;
            sub_id = i;
            ESP_LOGI(TAG, "Subscriber %d registered", i);
            break;
        }
    }
    
    xSemaphoreGive(g_mutex);
    
    if (sub_id < 0) {
        ESP_LOGW(TAG, "Max subscribers reached");
    }
    
    return sub_id;
}

void uart_broadcast_unsubscribe(int subscription_id)
{
    if (subscription_id < 0 || subscription_id >= MAX_SUBSCRIBERS || !g_mutex) {
        return;
    }

    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    if (g_subscribers[subscription_id].active) {
        g_subscribers[subscription_id].active = false;
        g_subscribers[subscription_id].callback = NULL;
        g_subscribers[subscription_id].user_data = NULL;
        ESP_LOGI(TAG, "Subscriber %d unregistered", subscription_id);
    }
    
    xSemaphoreGive(g_mutex);
}

int uart_broadcast_get_subscriber_count(void)
{
    if (!g_mutex) {
        return 0;
    }

    xSemaphoreTake(g_mutex, portMAX_DELAY);
    
    int count = 0;
    for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
        if (g_subscribers[i].active) {
            count++;
        }
    }
    
    xSemaphoreGive(g_mutex);
    
    return count;
}
