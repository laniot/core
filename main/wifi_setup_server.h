#ifndef WIFI_SETUP_SERVER_H
#define WIFI_SETUP_SERVER_H

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the WiFi Setup Server (HTTP, port 80)
 * 
 * This server runs in AP mode and provides:
 * - Captive portal for WiFi configuration
 * - WiFi network scanning
 * - WiFi connection setup
 * - Captive portal detection handlers
 * 
 * @return ESP_OK on success, ESP_FAIL on error
 */
esp_err_t wifi_setup_server_start(void);

/**
 * @brief Stop the WiFi Setup Server
 * 
 * @return ESP_OK on success, ESP_FAIL on error
 */
esp_err_t wifi_setup_server_stop(void);

/**
 * @brief Check if WiFi Setup Server is running
 * 
 * @return true if running, false otherwise
 */
bool wifi_setup_server_is_running(void);

#ifdef __cplusplus
}
#endif

#endif // WIFI_SETUP_SERVER_H
