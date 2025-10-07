#ifndef CERT_MANAGER_H
#define CERT_MANAGER_H

#include "esp_err.h"
#include "esp_tls.h"

#ifdef __cplusplus
extern "C" {
#endif

// Certificate data structure
typedef struct {
    char* device_key_pem;
    char* server_crt_pem;
    bool is_valid;
} cert_data_t;

// Callback function type for certificate availability notification
typedef void (*cert_available_callback_t)(void);

// Function declarations
esp_err_t cert_manager_init(void);
esp_err_t cert_manager_request_certificates(const char* device_id, const char* ip_address, int days);
esp_err_t cert_manager_save_certificates(const cert_data_t* cert_data);
esp_err_t cert_manager_load_certificates(cert_data_t* cert_data);
bool cert_manager_has_certificates(void);
void cert_manager_cleanup(cert_data_t* cert_data);
void cert_request_task(void* pvParameters);
// Request graceful stop of the certificate task
void cert_manager_request_stop(void);
// Query running state (true while task is executing)
bool cert_manager_is_running(void);
// Reset NTP sync status (call when WiFi connects)
void cert_manager_reset_ntp_sync(void);
// Register callback to be notified when certificates become available
void cert_manager_register_callback(cert_available_callback_t callback);

#ifdef __cplusplus
}
#endif

#endif // CERT_MANAGER_H
