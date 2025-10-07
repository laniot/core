#include "cert_manager.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "string.h"
#include "stdlib.h"
#include "app_config.h"

static const char *TAG = "CERT_MANAGER";

// Global response buffer for HTTP responses
static char http_response_buffer[8192];
static size_t http_response_length = 0;
static volatile bool s_stop_requested = false;
static volatile bool s_running = false;

// NTP synchronization status
static volatile bool s_ntp_synced = false;

// Callback for certificate availability notification
static cert_available_callback_t s_cert_available_callback = NULL;

// Convert JSON escape sequences to actual characters (like Arduino code)
static char* convertJsonEscapes(const char* input) {
    if (!input) return NULL;
    
    size_t input_len = strlen(input);
    char* output = malloc(input_len + 1);
    if (!output) return NULL;
    
    size_t out_pos = 0;
    bool escaped = false;
    
    for (size_t i = 0; i < input_len; i++) {
        char c = input[i];
        
        if (escaped) {
            switch (c) {
                case 'n': output[out_pos++] = '\n'; break;
                case 'r': output[out_pos++] = '\r'; break;
                case 't': output[out_pos++] = '\t'; break;
                case '\\': output[out_pos++] = '\\'; break;
                case '"': output[out_pos++] = '"'; break;
                default: output[out_pos++] = c; break;
            }
            escaped = false;
        } else {
            if (c == '\\') {
                escaped = true;
            } else {
                output[out_pos++] = c;
            }
        }
    }
    
    output[out_pos] = '\0';
    return output;
}

// Remote signer configuration (from Kconfig)
#define SIGNER_URL   APP_CFG_SIGNER_URL
#define SECRET_TOKEN APP_CFG_SIGNER_TOKEN

// NVS namespace and keys
#define NVS_NAMESPACE "certificates"
#define NVS_DEVICE_KEY_KEY "device_key"
#define NVS_SERVER_CRT_KEY "server_crt"
#define NVS_VALID_KEY "valid"

// External queue
extern QueueHandle_t cert_request_queue;

// HTTP client event handler
static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id) {
        case HTTP_EVENT_ERROR:
            ESP_LOGD(TAG, "HTTP_EVENT_ERROR");
            break;
        case HTTP_EVENT_ON_CONNECTED:
            ESP_LOGD(TAG, "HTTP_EVENT_ON_CONNECTED");
            break;
        case HTTP_EVENT_HEADER_SENT:
            ESP_LOGD(TAG, "HTTP_EVENT_HEADER_SENT");
            break; 
        case HTTP_EVENT_ON_HEADER:
            ESP_LOGD(TAG, "HTTP_EVENT_ON_HEADER, key=%s, value=%s", evt->header_key, evt->header_value);
            break;
        case HTTP_EVENT_ON_DATA:
            ESP_LOGD(TAG, "HTTP_EVENT_ON_DATA, len=%d", evt->data_len);
            // Capture response data
            if (evt->data && evt->data_len > 0) {
                size_t copy_len = evt->data_len;
                if (http_response_length + copy_len >= sizeof(http_response_buffer)) {
                    copy_len = sizeof(http_response_buffer) - http_response_length - 1;
                }
                if (copy_len > 0) {
                    memcpy(http_response_buffer + http_response_length, evt->data, copy_len);
                    http_response_length += copy_len;
                    http_response_buffer[http_response_length] = '\0'; // Null terminate
                }
            }
            break;
        case HTTP_EVENT_ON_FINISH:
            ESP_LOGD(TAG, "HTTP_EVENT_ON_FINISH");
            break;
        case HTTP_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "HTTP_EVENT_DISCONNECTED");
            break;
        default:
            break;
    }
    return ESP_OK;
}

esp_err_t cert_manager_init(void)
{
    ESP_LOGI(TAG, "Initializing Certificate Manager");
    s_stop_requested = false;
    s_running = false;
    s_ntp_synced = false; // Reset NTP sync status
    return ESP_OK;
}

// Function to reset NTP sync status (call when WiFi connects)
void cert_manager_reset_ntp_sync(void)
{
    ESP_LOGI(TAG, "Resetting NTP sync status for new WiFi connection");
    s_ntp_synced = false;
}


esp_err_t cert_manager_request_certificates(const char* device_id, const char* ip_address, int days)
{
    ESP_LOGI(TAG, "Requesting certificates for device: %s, IP: %s", device_id, ip_address);
    ESP_LOGI(TAG, "NTP synchronization should already be complete from WiFi manager");
    
    // Reset response buffer
    memset(http_response_buffer, 0, sizeof(http_response_buffer));
    http_response_length = 0;

    // Yield to other tasks before starting HTTP operations
    vTaskDelay(pdMS_TO_TICKS(100));

    // Create JSON payload
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "device_id", device_id);
    cJSON_AddStringToObject(json, "ip", ip_address);
    cJSON_AddNumberToObject(json, "days", days);

    char *json_string = cJSON_Print(json);
    ESP_LOGI(TAG, "Request payload: %s", json_string);

    // Configure HTTP client with ESP-IDF 5.5 certificate bundle
    esp_http_client_config_t config = {
        .url = SIGNER_URL,
        .method = HTTP_METHOD_POST,
        .event_handler = http_event_handler,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .timeout_ms = 20000,
        .crt_bundle_attach = esp_crt_bundle_attach,  // Use ESP-IDF 5.5 certificate bundle
        .user_agent = APP_CFG_USER_AGENT,
    };
    
    ESP_LOGI(TAG, "HTTP client configured for URL: %s", SIGNER_URL);

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize HTTP client");
        cJSON_Delete(json);
        free(json_string);
        return ESP_FAIL;
    }

    // Set headers
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "User-Agent", APP_CFG_USER_AGENT);
    
    // Create Authorization header with Bearer prefix
    char auth_header[128];
    snprintf(auth_header, sizeof(auth_header), "Bearer %s", SECRET_TOKEN);
    esp_http_client_set_header(client, "Authorization", auth_header);
    ESP_LOGI(TAG, "Authorization header: %s", auth_header);

    // Set post data
    esp_http_client_set_post_field(client, json_string, strlen(json_string));

    // Perform request
    ESP_LOGI(TAG, "Performing HTTP POST request to: %s", SIGNER_URL);
    ESP_LOGI(TAG, "POST data: %s", json_string);
    esp_err_t err = esp_http_client_perform(client);
    ESP_LOGI(TAG, "HTTP perform result: %s", esp_err_to_name(err));
    
    // Yield to other tasks after HTTP operation
    vTaskDelay(pdMS_TO_TICKS(100));
    
    if (err == ESP_OK) {
        int status_code = esp_http_client_get_status_code(client);
        int content_length = esp_http_client_get_content_length(client);
        ESP_LOGI(TAG, "HTTP Status = %d, content_length = %d", status_code, content_length);

        if (status_code == 200) {
            // Use the response data captured in the event handler
            ESP_LOGI(TAG, "Response: %s", http_response_buffer);
            ESP_LOGI(TAG, "Response length: %d", http_response_length);

            // Parse response
            cJSON *response_json = cJSON_Parse(http_response_buffer);
            if (response_json != NULL) {
                cJSON *device_key = cJSON_GetObjectItem(response_json, "device_key_pem");
                cJSON *server_crt = cJSON_GetObjectItem(response_json, "server_crt_pem");

                if (cJSON_IsString(device_key) && cJSON_IsString(server_crt)) {
                    // Create certificate data structure
                    cert_data_t cert_data = {0};
                    
                    // Convert JSON escape sequences to actual characters (like Arduino code)
                    cert_data.device_key_pem = convertJsonEscapes(device_key->valuestring);
                    cert_data.server_crt_pem = convertJsonEscapes(server_crt->valuestring);
                    cert_data.is_valid = true;
                    
                    // Ensure certificates end with newline (like Arduino code)
                    if (cert_data.device_key_pem && cert_data.device_key_pem[strlen(cert_data.device_key_pem)-1] != '\n') {
                        char *new_key = realloc(cert_data.device_key_pem, strlen(cert_data.device_key_pem) + 2);
                        if (new_key) {
                            cert_data.device_key_pem = new_key;
                            strcat(cert_data.device_key_pem, "\n");
                        }
                    }
                    if (cert_data.server_crt_pem && cert_data.server_crt_pem[strlen(cert_data.server_crt_pem)-1] != '\n') {
                        char *new_crt = realloc(cert_data.server_crt_pem, strlen(cert_data.server_crt_pem) + 2);
                        if (new_crt) {
                            cert_data.server_crt_pem = new_crt;
                            strcat(cert_data.server_crt_pem, "\n");
                        }
                    }

                    // Save certificates
                    err = cert_manager_save_certificates(&cert_data);
                    if (err == ESP_OK) {
                        ESP_LOGI(TAG, "Certificates saved successfully");
                    } else {
                        ESP_LOGE(TAG, "Failed to save certificates");
                    }

                    // Cleanup
                    free(cert_data.device_key_pem);
                    free(cert_data.server_crt_pem);
                } else {
                    ESP_LOGE(TAG, "Invalid response format");
                    err = ESP_FAIL;
                }
                cJSON_Delete(response_json);
            } else {
                ESP_LOGE(TAG, "Failed to parse response JSON");
                err = ESP_FAIL;
            }
        } else {
            ESP_LOGE(TAG, "HTTP request failed with status: %d", status_code);
            err = ESP_FAIL;
        }
    } else {
        ESP_LOGE(TAG, "HTTP request failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    cJSON_Delete(json);
    free(json_string);

    return err;
}

esp_err_t cert_manager_save_certificates(const cert_data_t* cert_data)
{
    ESP_LOGI(TAG, "Saving certificates to NVS");

    nvs_handle_t nvs_handle;
    esp_err_t err;

    // Open NVS (this will create the namespace if it doesn't exist)
    err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error opening NVS handle: %s", esp_err_to_name(err));
        return err;
    }

    // Save device key
    err = nvs_set_str(nvs_handle, NVS_DEVICE_KEY_KEY, cert_data->device_key_pem);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error saving device key: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    // Save server certificate
    err = nvs_set_str(nvs_handle, NVS_SERVER_CRT_KEY, cert_data->server_crt_pem);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error saving server certificate: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    // Mark as valid
    uint8_t valid = 1;
    err = nvs_set_u8(nvs_handle, NVS_VALID_KEY, valid);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error marking certificates as valid: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    // Commit changes
    err = nvs_commit(nvs_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error committing NVS: %s", esp_err_to_name(err));
    }

    nvs_close(nvs_handle);
    
    // Notify callback if certificates were saved successfully
    if (err == ESP_OK && s_cert_available_callback != NULL) {
        ESP_LOGI(TAG, "Notifying certificate availability callback");
        s_cert_available_callback();
    }
    
    return err;
}

esp_err_t cert_manager_load_certificates(cert_data_t* cert_data)
{
    ESP_LOGI(TAG, "Loading certificates from NVS");

    nvs_handle_t nvs_handle;
    esp_err_t err;

    // Open NVS
    err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs_handle);
    if (err != ESP_OK) {
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGI(TAG, "Certificates namespace not found - no certificates stored yet");
        } else {
            ESP_LOGE(TAG, "Error opening NVS handle: %s", esp_err_to_name(err));
        }
        return err;
    }

    // Check if valid
    uint8_t valid = 0;
    err = nvs_get_u8(nvs_handle, NVS_VALID_KEY, &valid);
    if (err != ESP_OK || valid == 0) {
        ESP_LOGI(TAG, "No valid certificates found");
        nvs_close(nvs_handle);
        return ESP_ERR_NOT_FOUND;
    }

    // Load device key
    size_t device_key_len = 0;
    err = nvs_get_str(nvs_handle, NVS_DEVICE_KEY_KEY, NULL, &device_key_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error getting device key length: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    cert_data->device_key_pem = malloc(device_key_len);
    if (cert_data->device_key_pem == NULL) {
        ESP_LOGE(TAG, "Failed to allocate memory for device key");
        nvs_close(nvs_handle);
        return ESP_ERR_NO_MEM;
    }

    err = nvs_get_str(nvs_handle, NVS_DEVICE_KEY_KEY, cert_data->device_key_pem, &device_key_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error loading device key: %s", esp_err_to_name(err));
        free(cert_data->device_key_pem);
        nvs_close(nvs_handle);
        return err;
    }

    // Load server certificate
    size_t server_crt_len = 0;
    err = nvs_get_str(nvs_handle, NVS_SERVER_CRT_KEY, NULL, &server_crt_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error getting server certificate length: %s", esp_err_to_name(err));
        free(cert_data->device_key_pem);
        nvs_close(nvs_handle);
        return err;
    }

    cert_data->server_crt_pem = malloc(server_crt_len);
    if (cert_data->server_crt_pem == NULL) {
        ESP_LOGE(TAG, "Failed to allocate memory for server certificate");
        free(cert_data->device_key_pem);
        nvs_close(nvs_handle);
        return ESP_ERR_NO_MEM;
    }

    err = nvs_get_str(nvs_handle, NVS_SERVER_CRT_KEY, cert_data->server_crt_pem, &server_crt_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error loading server certificate: %s", esp_err_to_name(err));
        free(cert_data->device_key_pem);
        free(cert_data->server_crt_pem);
        nvs_close(nvs_handle);
        return err;
    }

    cert_data->is_valid = true;
    nvs_close(nvs_handle);
    return ESP_OK;
}

bool cert_manager_has_certificates(void)
{
    cert_data_t cert_data;
    esp_err_t err = cert_manager_load_certificates(&cert_data);
    if (err == ESP_OK) {
        cert_manager_cleanup(&cert_data);
        return true;
    }
    return false;
}

void cert_manager_cleanup(cert_data_t* cert_data)
{
    if (cert_data->device_key_pem) {
        free(cert_data->device_key_pem);
        cert_data->device_key_pem = NULL;
    }
    if (cert_data->server_crt_pem) {
        free(cert_data->server_crt_pem);
        cert_data->server_crt_pem = NULL;
    }
    cert_data->is_valid = false;
}

void cert_request_task(void* pvParameters)
{
    ESP_LOGI(TAG, "Certificate Request Task started");
    s_running = true;

    // Certificate request structure
    struct {
        char device_id[32];
        char ip_address[16];
        int days;
    } cert_req;

    while (!s_stop_requested) {
        // Wait for certificate request with timeout
        if (xQueueReceive(cert_request_queue, &cert_req, pdMS_TO_TICKS(30000)) == pdTRUE) {
            // Check if we're in STA mode before processing certificate requests
            wifi_mode_t current_mode;
            esp_wifi_get_mode(&current_mode);
            
            if (current_mode != WIFI_MODE_STA) {
                ESP_LOGW(TAG, "Ignoring certificate request - not in STA mode (current mode: %s)", 
                         (current_mode == WIFI_MODE_AP) ? "AP" : 
                         (current_mode == WIFI_MODE_APSTA) ? "AP+STA" : "Unknown");
                continue;
            }
            
            ESP_LOGI(TAG, "Received certificate request for device: %s", cert_req.device_id);
            
            // Request certificates
            esp_err_t err = cert_manager_request_certificates(
                cert_req.device_id, 
                cert_req.ip_address, 
                cert_req.days
            );
            
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Certificates requested and saved successfully");
            } else {
                ESP_LOGW(TAG, "Failed to request certificates: %s (will retry later)", esp_err_to_name(err));
                // Don't restart the device, just log the error and continue
            }
        }
        // Cooperative yield
        taskYIELD();
    }
    ESP_LOGI(TAG, "Certificate Request Task exiting on stop request");
    s_running = false;
    vTaskDelete(NULL);
}

void cert_manager_request_stop(void)
{
    s_stop_requested = true;
}

bool cert_manager_is_running(void)
{
    return s_running;
}

void cert_manager_register_callback(cert_available_callback_t callback)
{
    s_cert_available_callback = callback;
    ESP_LOGI(TAG, "Certificate availability callback registered");
}