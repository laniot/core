#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_err.h"
#include "esp_wifi.h"
#include "esp_event.h"

#ifdef __cplusplus
extern "C" {
#endif

// WiFi configuration structure
typedef struct {
    char ssid[32];
    char password[64];
    bool is_configured;
} wifi_credentials_t;

// Function declarations
esp_err_t wifi_manager_init(void);
esp_err_t wifi_manager_start_ap_mode(void);
esp_err_t wifi_manager_connect_sta(const char* ssid, const char* password);
esp_err_t wifi_manager_connect_sta_only(const char* ssid, const char* password);
esp_err_t wifi_manager_save_credentials(const char* ssid, const char* password);
esp_err_t wifi_manager_load_credentials(wifi_credentials_t* config);
bool wifi_manager_has_credentials(void);
bool wifi_manager_is_connected(void);
void wifi_management_task(void* pvParameters);

#ifdef __cplusplus
}
#endif

#endif // WIFI_MANAGER_H
