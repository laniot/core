#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include "cJSON.h"
#include "lwip/err.h"
#include "lwip/sys.h"
#include "lwip/netdb.h"
#include "lwip/dns.h"
#include "esp_sntp.h"
// #include "esp_captive_portal.h"  // This might not be available in all ESP-IDF versions
#include "wifi_manager.h"
#include "cert_manager.h"
#include "web_server.h"
#include "shared.h"
#include "app_config.h"
#include "esp_mac.h"
#include "button_service.h"
#include "uart_service.h"
#include "uart_broadcast.h"
#include "wss_service.h"
#include "tcp_server_service.h"

static const char *TAG = "MAIN";
void get_device_name(char *out_name, size_t out_len)
{
    if (!out_name || out_len == 0) {
        return;
    }
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out_name, out_len, APP_CFG_DEVICE_NAME_PREFIX"%02X%02X", mac[4], mac[5]);
}

// Task handles
static TaskHandle_t wifi_task_handle = NULL;
static TaskHandle_t web_server_task_handle = NULL;
static TaskHandle_t cert_request_task_handle = NULL;

// Global variables (defined in shared.h)
EventGroupHandle_t wifi_event_group;
QueueHandle_t cert_request_queue;

void app_main(void)
{
    //esp_log_level_set("*", ESP_LOG_NONE);
    ESP_LOGI(TAG, "Starting LAN-IOT Multi-tasking System");

    // Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Apply log verbosity level early based on NVS setting
    nvs_handle_t h;
    uint8_t log_level = APP_CFG_LOG_VERBOSITY_DEFAULT;
    if (nvs_open("admin", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "log_verbosity", &log_level);
        nvs_close(h);
    }
    
    // Map numeric level to ESP log level
    esp_log_level_t esp_level;
    const char* level_name;
    switch (log_level) {
        case 0: esp_level = ESP_LOG_ERROR; level_name = "ERROR"; break;
        case 1: esp_level = ESP_LOG_WARN; level_name = "WARN"; break;
        case 2: esp_level = ESP_LOG_INFO; level_name = "INFO"; break;
        case 3: esp_level = ESP_LOG_DEBUG; level_name = "DEBUG"; break;
        case 4: esp_level = ESP_LOG_VERBOSE; level_name = "VERBOSE"; break;
        default: esp_level = ESP_LOG_ERROR; level_name = "ERROR"; break;
    }
    
    esp_log_level_set("*", esp_level);
    ESP_LOGI(TAG, "Log verbosity set to %s (level %d)", level_name, log_level);

    // Initialize network interface
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    
    // Initialize SNTP for proper certificate validation
    ESP_LOGI(TAG, "Initializing SNTP for certificate validation");
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.nist.gov");
    esp_sntp_setservername(2, "time.google.com");
    esp_sntp_init();
    
    // Built-in certificate bundle will be used for TLS verification
    ESP_LOGI(TAG, "Built-in certificate bundle will be used for TLS verification");

    // Create event group
    wifi_event_group = xEventGroupCreate();

    // Create certificate request queue
    cert_request_queue = xQueueCreate(5, sizeof(cert_request_t));

    // Initialize WiFi manager
    wifi_manager_init();

    // Initialize certificate manager
    cert_manager_init();

    // Initialize web server
    web_server_init();

    // Initialize button service (GPIO + task later)
    button_service_init();

    // Initialize UART service early so button short-press can write to UART
    uart_service_init();
    
    // Initialize UART broadcast service (must be before WSS and TCP)
    uart_broadcast_init();
    
    // Initialize WSS service
    wss_service_init();
    
    // Initialize TCP server service
    tcp_server_service_init();

    // Create WiFi management task
    xTaskCreatePinnedToCore(
        wifi_management_task,
        "wifi_task",
        4096,
        NULL,
        5,
        &wifi_task_handle,
        0
    );

    // Create web server task
    xTaskCreatePinnedToCore(
        web_server_task,
        "web_server_task",
        8192,
        NULL,
        4,
        &web_server_task_handle,
        1
    );

    // Start button task (independent of AP/STA mode)
    button_service_start();

    // Certificate request task will be created later when WiFi connects
    // This prevents it from running during AP mode

    ESP_LOGI(TAG, "All tasks created successfully");
}

// Function to start certificate manager task (called when WiFi connects)
void start_cert_manager_task(void)
{
    if (cert_request_task_handle == NULL) {
        ESP_LOGI(TAG, "Starting Certificate Manager Task");
        xTaskCreatePinnedToCore(
            cert_request_task,
            "cert_request_task",
            8192,  // Increased from 4096 to handle HTTPS operations with certificate bundle
            NULL,
            3,
            &cert_request_task_handle,
            1
        );
    }
}

// Function to stop certificate manager task (called after HTTPS server starts)
void stop_cert_manager_task(void)
{
    if (cert_request_task_handle != NULL) {
        ESP_LOGI(TAG, "Stopping Certificate Manager Task");
        // Request cooperative stop
        cert_manager_request_stop();
        // Give it up to 2s to exit
        for (int i = 0; i < 20 && cert_manager_is_running(); i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        // If still running, do not force-delete immediately (can crash if inside TLS).
        // Defer force delete to a later safe point.
        if (cert_manager_is_running()) {
            ESP_LOGW(TAG, "Certificate task still running; deferring forced delete");
        } else if (cert_request_task_handle != NULL) {
            // Task self-deleted but handle not cleared yet
            cert_request_task_handle = NULL;
        }
        
        // Clean up certificate request queue safely
        if (cert_request_queue != NULL) {
            // Clear any pending items in the queue
            cert_request_t dummy;
            while (xQueueReceive(cert_request_queue, &dummy, 0) == pdTRUE) {
                // Empty the queue
            }
            
            // Delete and recreate the queue
            vQueueDelete(cert_request_queue);
            cert_request_queue = xQueueCreate(5, sizeof(cert_request_t));
        }
        
        ESP_LOGI(TAG, "Certificate Manager Task stopped and resources cleaned up");
    }
}