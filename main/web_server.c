#include "web_server.h"
#include "wifi_setup_server.h"
#include "iot_admin_server.h"
#include "shared.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "wifi_manager.h"
#include "cert_manager.h"

static const char *TAG = "WEB_SERVER";

// External event group
extern EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_AP_MODE_BIT BIT1

// Forward declaration of callback
static void on_certificates_available(void);

// Web server management functions
esp_err_t web_server_init(void)
{
    ESP_LOGI(TAG, "Initializing Web Server Manager");
    
    // Register callback to be notified when certificates become available
    cert_manager_register_callback(on_certificates_available);
    
    return ESP_OK;
}

esp_err_t web_server_start_http(void)
{
    ESP_LOGI(TAG, "Starting HTTP server (WiFi Setup)");
    return wifi_setup_server_start();
}

esp_err_t web_server_start_https(void)
{
    ESP_LOGI(TAG, "Starting HTTPS server (IoT Admin)");
    return iot_admin_server_start();
}

esp_err_t web_server_stop(void)
{
    ESP_LOGI(TAG, "Stopping all web servers");
    
    esp_err_t http_err = ESP_OK;
    esp_err_t https_err = ESP_OK;
    
    if (wifi_setup_server_is_running()) {
        http_err = wifi_setup_server_stop();
    }
    
    if (iot_admin_server_is_running()) {
        https_err = iot_admin_server_stop();
    }
    
    if (http_err != ESP_OK || https_err != ESP_OK) {
        return ESP_FAIL;
    }
    
    return ESP_OK;
}

// Web server task
void web_server_task(void* pvParameters)
{
    ESP_LOGI(TAG, "Web Server Task started");
    
    // Wait for initialization
    vTaskDelay(pdMS_TO_TICKS(2000));
    
    // Check if we have certificates (this might cause HTTPS to start instead)
    bool has_certs = cert_manager_has_certificates();
    ESP_LOGI(TAG, "Certificate check: %s", has_certs ? "HAS_CERTIFICATES" : "NO_CERTIFICATES");
    
    // Don't start any server yet - wait for WiFi status
    ESP_LOGI(TAG, "Waiting for WiFi status to determine server type");
    
    // Main task loop
    while (1) {
        EventBits_t bits = xEventGroupWaitBits(
            wifi_event_group,
            WIFI_CONNECTED_BIT | WIFI_AP_MODE_BIT,
            pdTRUE,  // Clear bits after reading
            pdFALSE, // Wait for any bit
            pdMS_TO_TICKS(10000)  // 10 second timeout
        );
        
        if (bits & WIFI_CONNECTED_BIT) {
            // WiFi connected, stop HTTP server first
            if (wifi_setup_server_is_running()) {
                ESP_LOGI(TAG, "WiFi connected, stopping WiFi Setup server");
                wifi_setup_server_stop();
            }
            
            // Wait a moment for certificate request to be processed
            vTaskDelay(pdMS_TO_TICKS(2000));
            
            // Check if we have certificates and start HTTPS server
            if (cert_manager_has_certificates()) {
                if (!iot_admin_server_is_running()) {
                    ESP_LOGI(TAG, "Certificates available, starting IoT Admin HTTPS server");
                    if (iot_admin_server_start() == ESP_OK) {
                        ESP_LOGI(TAG, "HTTPS server started successfully, shutting down certificate manager");
                        stop_cert_manager_task();
                    }
                }
            } else {
                ESP_LOGI(TAG, "No certificates available yet, waiting for certificate request to complete");
                // Wait longer for certificate request to complete
                vTaskDelay(pdMS_TO_TICKS(5000));
                
                // Check again after waiting
                if (cert_manager_has_certificates() && !iot_admin_server_is_running()) {
                    ESP_LOGI(TAG, "Certificates now available, starting IoT Admin HTTPS server");
                    if (iot_admin_server_start() == ESP_OK) {
                        ESP_LOGI(TAG, "HTTPS server started successfully, shutting down certificate manager");
                        stop_cert_manager_task();
                    }
                } else {
                    ESP_LOGW(TAG, "Still no certificates available, will retry later");
                }
            }
        } else if (bits & WIFI_AP_MODE_BIT) {
            // In AP mode, ensure HTTP server is running
            if (!wifi_setup_server_is_running()) {
                ESP_LOGI(TAG, "Starting WiFi Setup server for captive portal");
                wifi_setup_server_start();
            }
        } else {
            // Timeout - check if we're connected but don't have HTTPS server running
            EventBits_t current_bits = xEventGroupGetBits(wifi_event_group);
            if ((current_bits & WIFI_CONNECTED_BIT) && !iot_admin_server_is_running()) {
                // We're connected but no HTTPS server - check for certificates periodically
                if (cert_manager_has_certificates()) {
                    ESP_LOGI(TAG, "Certificates now available, starting IoT Admin HTTPS server");
                    if (iot_admin_server_start() == ESP_OK) {
                        ESP_LOGI(TAG, "HTTPS server started successfully, shutting down certificate manager");
                        stop_cert_manager_task();
                    }
                }
            }
        }
    }
}

// Callback function called when certificates become available
static void on_certificates_available(void)
{
    ESP_LOGI(TAG, "Certificates are now available! Starting HTTPS server...");
    
    // Check if we're connected to WiFi using reliable persistent status
    if (wifi_manager_is_connected()) {
        ESP_LOGI(TAG, "WiFi is connected, proceeding to start HTTPS server");
        
        // Stop HTTP server if running
        if (wifi_setup_server_is_running()) {
            ESP_LOGI(TAG, "Stopping WiFi Setup HTTP server");
            wifi_setup_server_stop();
        }
        
        // Start HTTPS server if not already running
        if (!iot_admin_server_is_running()) {
            ESP_LOGI(TAG, "Starting IoT Admin HTTPS server");
            if (iot_admin_server_start() == ESP_OK) {
                ESP_LOGI(TAG, "HTTPS server started successfully");
                // Stop certificate manager task as we now have certificates
                stop_cert_manager_task();
            } else {
                ESP_LOGE(TAG, "Failed to start HTTPS server");
            }
        } else {
            ESP_LOGI(TAG, "HTTPS server is already running");
        }
    } else {
        ESP_LOGI(TAG, "Certificates available but WiFi not connected yet");
    }
}