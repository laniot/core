#ifndef IOT_ADMIN_SERVER_H
#define IOT_ADMIN_SERVER_H

#include "esp_err.h"
#include "esp_https_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the IoT Admin Server (HTTPS, port 443)
 * 
 * This server runs when WiFi is connected and certificates are available.
 * It provides:
 * - Secure admin portal
 * - Device status and information
 * - System monitoring
 * - Administrative functions
 * 
 * @return ESP_OK on success, ESP_FAIL on error
 */
esp_err_t iot_admin_server_start(void);

/**
 * @brief Stop the IoT Admin Server
 * 
 * @return ESP_OK on success, ESP_FAIL on error
 */
esp_err_t iot_admin_server_stop(void);

/**
 * @brief Check if IoT Admin Server is running
 * 
 * @return true if running, false otherwise
 */
bool iot_admin_server_is_running(void);

#ifdef __cplusplus
}
#endif

#endif // IOT_ADMIN_SERVER_H
