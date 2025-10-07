#include "wifi_setup_server.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_http_server.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "wifi_manager.h"
#include "string.h"
#include "stdlib.h"
#include "esp_system.h"

static const char *TAG = "WIFI_SETUP_SERVER";

// Server instance
static httpd_handle_t wifi_setup_server = NULL;

// External event group
extern EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_AP_MODE_BIT BIT1

// WiFi scan task and queue
#define SCAN_QUEUE_SIZE 5
#define SCAN_TASK_STACK_SIZE 4096
#define SCAN_TASK_PRIORITY 5

typedef struct {
    httpd_req_t *req;
    bool is_request;
    SemaphoreHandle_t completion_sem;
    cJSON **result_ptr;
    esp_err_t *error_ptr;
} scan_queue_item_t;

static QueueHandle_t scan_queue = NULL;
static TaskHandle_t scan_task_handle = NULL;
static SemaphoreHandle_t scan_mutex = NULL;

// Forward declarations
static void wifi_scan_task(void *pvParameters);
static esp_err_t send_scan_response(httpd_req_t *req, cJSON *response);
static esp_err_t perform_wifi_scan(cJSON **response);

// WiFi Setup Portal HTML
static const char* wifi_setup_html = 
"<!DOCTYPE html>"
"<html>"
"<head>"
"<meta charset='utf-8'>"
"<title>LAN-IOT WiFi Setup</title>"
"<meta name='viewport' content='width=device-width, initial-scale=1'>"
"<style>"
"body { font-family: Arial, sans-serif; margin: 20px; background: #f0f0f0; }"
".container { max-width: 400px; margin: 0 auto; background: white; padding: 20px; border-radius: 10px; }"
"h1 { text-align: center; color: #333; }"
".form-group { margin-bottom: 15px; }"
"label { display: block; margin-bottom: 5px; font-weight: bold; }"
"select, input[type='password'] { width: 100%; padding: 10px; border: 1px solid #ddd; border-radius: 5px; box-sizing: border-box; }"
"/* Make action buttons fixed-height and center content */"
"button { width: 100%; min-height: 44px; padding: 12px 16px; background: #007bff; color: white; border: none; border-radius: 5px; cursor: pointer; font-size: 16px; position: relative; display: inline-flex; align-items: center; justify-content: center; box-sizing: border-box; }"
"button:hover { background: #0056b3; }"
"button:disabled { background: #ccc; cursor: not-allowed; }"
".status { margin-top: 15px; padding: 10px; border-radius: 5px; display: none; }"
".success { background: #d4edda; color: #155724; }"
".error { background: #f8d7da; color: #721c24; }"
"/* Absolutely-positioned spinner so it doesn't affect button height */"
".spinner { position: absolute; left: 16px; top: 50%; transform: translateY(-50%); width: 16px; height: 16px; border: 3px solid #f3f3f3; border-top: 3px solid #fff; border-radius: 50%; animation: spin 1s linear infinite; pointer-events: none; }"
"@keyframes spin { 0% { transform: translateY(-50%) rotate(0deg); } 100% { transform: translateY(-50%) rotate(360deg); } }"
"</style>"
"</head>"
"<body>"
"<div class='container'>"
"<h1>LAN-IOT WiFi Setup</h1>"
"<form id='wifiForm'>"
"<div class='form-group'>"
"<label for='ssid'>Select WiFi Network:</label>"
"<select id='ssid' required>"
"<option value=''>Loading networks...</option>"
"</select>"
"</div>"
"<div class='form-group'>"
"<button type='button' id='scanButton'>"
"<span id='scanSpinner' class='spinner' style='display: none;'></span>"
"<span id='scanText'>Scan Networks</span>"
"</button>"
"</div>"
"<div class='form-group'>"
"<label for='password'>Password:</label>"
"<input type='password' id='password' placeholder='Enter WiFi password'>"
"</div>"
"<button type='submit' id='connectButton'>Connect</button>"
"</form>"
"<div id='status' class='status'></div>"
"</div>"
"<script>"
"document.addEventListener('DOMContentLoaded', function() {"
"    scanNetworks();"
"    document.getElementById('scanButton').addEventListener('click', scanNetworks);"
"    document.getElementById('wifiForm').addEventListener('submit', function(e) {"
"        e.preventDefault();"
"        connectToWiFi();"
"    });"
"});"
""
"function scanNetworks() {"
"    const scanButton = document.getElementById('scanButton');"
"    const scanSpinner = document.getElementById('scanSpinner');"
"    const scanText = document.getElementById('scanText');"
"    const select = document.getElementById('ssid');"
"    "
"    scanButton.disabled = true;"
"    scanSpinner.style.display = 'inline-block';"
"    scanText.textContent = 'Scanning...';"
"    select.innerHTML = '<option value=\"\">Scanning...</option>';"
"    "
"    fetch('/api/wifi/scan')"
"        .then(response => {"
"            console.log('Response status:', response.status);"
"            console.log('Response headers:', response.headers);"
"            if (!response.ok) {"
"                throw new Error('HTTP ' + response.status + ': ' + response.statusText);"
"            }"
"            return response.text();"
"        })"
"        .then(text => {"
"            console.log('Raw response:', text);"
"            try {"
"                const data = JSON.parse(text);"
"                console.log('Parsed JSON:', data);"
"                select.innerHTML = '<option value=\"\">Select a network</option>';"
"                if (data.networks && data.networks.length > 0) {"
"                    data.networks.forEach(network => {"
"                        const option = document.createElement('option');"
"                        option.value = network.ssid;"
"                        const signal = network.rssi ? ' (' + network.rssi + ' dBm)' : '';"
"                        const security = network.auth && network.auth !== 'Open' ? ' 🔒' : '';"
"                        option.textContent = network.ssid + signal + security;"
"                        select.appendChild(option);"
"                    });"
"                    showStatus('Found ' + data.networks.length + ' networks', 'success');"
"                } else {"
"                    select.innerHTML = '<option value=\"\">No networks found</option>';"
"                    showStatus('No networks found', 'error');"
"                }"
"            } catch (e) {"
"                console.error('JSON parse error:', e);"
"                select.innerHTML = '<option value=\"\">Parse error</option>';"
"                showStatus('Parse error: ' + e.message, 'error');"
"            }"
"        })"
"        .catch(error => {"
"            console.error('Fetch error:', error);"
"            select.innerHTML = '<option value=\"\">Error scanning</option>';"
"            showStatus('Error: ' + error.message, 'error');"
"        })"
"        .finally(() => {"
"            scanButton.disabled = false;"
"            scanSpinner.style.display = 'none';"
"            scanText.textContent = 'Scan Networks';"
"        });"
"}"
""
"function connectToWiFi() {"
"    const ssid = document.getElementById('ssid').value;"
"    const password = document.getElementById('password').value;"
"    const connectButton = document.getElementById('connectButton');"
"    "
"    if (!ssid) {"
"        showStatus('Please select a network', 'error');"
"        return;"
"    }"
"    "
"    connectButton.disabled = true;"
"    connectButton.textContent = 'Connecting...';"
"    showStatus('Connecting to ' + ssid + '...', 'success');"
"    "
"    fetch('/api/wifi/connect', {"
"        method: 'POST',"
"        headers: { 'Content-Type': 'application/json' },"
"        body: JSON.stringify({ ssid: ssid, password: password })"
"    })"
"    .then(response => response.json())"
"    .then(data => {"
"        if (data.success) {"
"            showStatus('Connected! Restarting...', 'success');"
"            setTimeout(() => window.location.reload(), 3000);"
"        } else {"
"            showStatus('Failed: ' + (data.error || 'Unknown error'), 'error');"
"            connectButton.disabled = false;"
"            connectButton.textContent = 'Connect';"
"        }"
"    })"
"    .catch(error => {"
"        showStatus('Error: ' + error.message, 'error');"
"        connectButton.disabled = false;"
"        connectButton.textContent = 'Connect';"
"    });"
"}"
""
"function showStatus(message, type) {"
"    const statusDiv = document.getElementById('status');"
"    statusDiv.textContent = message;"
"    statusDiv.className = 'status ' + type;"
"    statusDiv.style.display = 'block';"
"    if (type === 'success') {"
"        setTimeout(() => statusDiv.style.display = 'none', 5000);"
"    }"
"}"
"</script>"
"</body>"
"</html>";

// WiFi scan task implementation
static void wifi_scan_task(void *pvParameters)
{
    scan_queue_item_t item;
    
    ESP_LOGI(TAG, "WiFi scan task started");
    
    while (1) {
        // Wait for scan request
        if (xQueueReceive(scan_queue, &item, portMAX_DELAY) == pdTRUE) {
            if (item.is_request && item.req != NULL) {
                ESP_LOGI(TAG, "Processing WiFi scan request");
                
                cJSON *response = NULL;
                esp_err_t ret = perform_wifi_scan(&response);
                
                // Store result using pointers for the HTTP handler to use
                if (item.result_ptr != NULL) {
                    *(item.result_ptr) = response;
                }
                if (item.error_ptr != NULL) {
                    *(item.error_ptr) = ret;
                }
                
                // Signal completion
                if (item.completion_sem != NULL) {
                    xSemaphoreGive(item.completion_sem);
                }
            }
        }
    }
}

static esp_err_t perform_wifi_scan(cJSON **response)
{
    if (response == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    
    ESP_LOGI(TAG, "Starting WiFi scan in dedicated task...");
    
    // Configure scan parameters
    wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time = {
            .active = {
                .min = 100,
                .max = 300
            }
        }
    };
    
    // Start scan and wait for completion
    esp_err_t ret = esp_wifi_scan_start(&scan_config, true);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start WiFi scan: %s", esp_err_to_name(ret));
        return ret;
    }
    
    ESP_LOGI(TAG, "WiFi scan completed successfully");
    
    // Get number of APs found
    uint16_t ap_count = 0;
    ret = esp_wifi_scan_get_ap_num(&ap_count);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get AP count: %s", esp_err_to_name(ret));
        return ret;
    }
    
    ESP_LOGI(TAG, "Found %d access points", ap_count);
    
    // Create JSON response
    *response = cJSON_CreateObject();
    cJSON *networks = cJSON_CreateArray();
    cJSON_AddItemToObject(*response, "networks", networks);
    
    if (ap_count == 0) {
        cJSON_AddStringToObject(*response, "message", "No networks found");
        return ESP_OK;
    }
    
    // Allocate memory for AP records
    wifi_ap_record_t *ap_records = malloc(ap_count * sizeof(wifi_ap_record_t));
    if (ap_records == NULL) {
        ESP_LOGE(TAG, "Failed to allocate memory for AP records");
        cJSON_Delete(*response);
        *response = NULL;
        return ESP_ERR_NO_MEM;
    }
    
    // Get AP records
    ret = esp_wifi_scan_get_ap_records(&ap_count, ap_records);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get AP records: %s", esp_err_to_name(ret));
        free(ap_records);
        cJSON_Delete(*response);
        *response = NULL;
        return ret;
    }
    
    // Process AP records
    for (int i = 0; i < ap_count; i++) {
        // Skip empty SSIDs
        if (strlen((char*)ap_records[i].ssid) == 0) {
            continue;
        }
        
        cJSON *network = cJSON_CreateObject();
        cJSON_AddStringToObject(network, "ssid", (char*)ap_records[i].ssid);
        cJSON_AddNumberToObject(network, "rssi", ap_records[i].rssi);
        cJSON_AddNumberToObject(network, "channel", ap_records[i].primary);
        
        // Convert auth mode to string
        const char* auth_str = "Unknown";
        switch (ap_records[i].authmode) {
            case WIFI_AUTH_OPEN:
                auth_str = "Open";
                break;
            case WIFI_AUTH_WEP:
                auth_str = "WEP";
                break;
            case WIFI_AUTH_WPA_PSK:
                auth_str = "WPA-PSK";
                break;
            case WIFI_AUTH_WPA2_PSK:
                auth_str = "WPA2-PSK";
                break;
            case WIFI_AUTH_WPA_WPA2_PSK:
                auth_str = "WPA/WPA2-PSK";
                break;
            case WIFI_AUTH_WPA2_ENTERPRISE:
                auth_str = "WPA2-Enterprise";
                break;
            case WIFI_AUTH_WPA3_PSK:
                auth_str = "WPA3-PSK";
                break;
            case WIFI_AUTH_WPA2_WPA3_PSK:
                auth_str = "WPA2/WPA3-PSK";
                break;
            default:
                auth_str = "Secured";
                break;
        }
        cJSON_AddStringToObject(network, "auth", auth_str);
        cJSON_AddItemToArray(networks, network);
        
        ESP_LOGI(TAG, "Found network: %s (RSSI: %d, Auth: %s)", 
                 ap_records[i].ssid, ap_records[i].rssi, auth_str);
    }
    
    cJSON_AddNumberToObject(*response, "count", cJSON_GetArraySize(networks));
    
    free(ap_records);
    ESP_LOGI(TAG, "WiFi scan completed, found %d networks", cJSON_GetArraySize(networks));
    return ESP_OK;
}

static esp_err_t send_scan_response(httpd_req_t *req, cJSON *response)
{
    if (req == NULL || response == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    
    char *response_string = cJSON_Print(response);
    if (response_string == NULL) {
        ESP_LOGE(TAG, "Failed to create JSON string");
        return ESP_ERR_NO_MEM;
    }
    
    // Debug: Log the JSON response being sent
    ESP_LOGI(TAG, "Sending JSON response: %s", response_string);
    
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    esp_err_t ret = httpd_resp_send(req, response_string, HTTPD_RESP_USE_STRLEN);
    
    free(response_string);
    return ret;
}

// HTTP handlers
esp_err_t wifi_setup_root_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "WiFi setup root page requested");
    
    // Always serve the WiFi setup page (this server only runs in AP mode)
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, wifi_setup_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// Redirect to portal handler (for probe URLs)
static esp_err_t redirect_to_portal(httpd_req_t *req) {
    ESP_LOGI(TAG, "=== CAPTIVE PORTAL PROBE REQUEST ===");
    ESP_LOGI(TAG, "URI: %s", req->uri);
    ESP_LOGI(TAG, "Method: %s", req->method == HTTP_GET ? "GET" : "POST");
    ESP_LOGI(TAG, "=====================================");
    
    // Handle different probe URLs with appropriate responses
    if (strcmp(req->uri, "/generate_204") == 0) {
        // Android/ChromeOS connectivity check - return 204 No Content
        httpd_resp_set_status(req, "204 No Content");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    } else if (strcmp(req->uri, "/connecttest.txt") == 0 || 
               strcmp(req->uri, "/ncsi.txt") == 0 ||
               strcmp(req->uri, "/connectivitycheck.txt") == 0) {
        // Windows connectivity check - return 200 OK with simple content
        httpd_resp_set_status(req, "200 OK");
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, "Microsoft Connect Test", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    } else if (strcmp(req->uri, "/") == 0) {
        // Root path - serve the actual portal page
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, wifi_setup_html, HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    } else {
        // All other probe URLs - redirect to portal
        const char *portal = "http://192.168.75.1/";
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", portal);
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(req, "Connection", "close");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }
}

// Portal meta-refresh handler (for catch-all)
static esp_err_t portal_meta(httpd_req_t *req) {
    ESP_LOGI(TAG, "=== CAPTIVE PORTAL CATCH-ALL REQUEST ===");
    ESP_LOGI(TAG, "URI: %s", req->uri);
    ESP_LOGI(TAG, "Method: %s", req->method == HTTP_GET ? "GET" : "POST");
    ESP_LOGI(TAG, "=========================================");
    
    const char *html =
        "<!doctype html><html><head>"
        "<meta http-equiv='refresh' content='0;url=/'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "</head><body>Opening captive portal… <a href='/'>Continue</a></body></html>";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// Register captive portal probe routes (call this FIRST, before other routes)
static void register_captive_probe_routes(httpd_handle_t server) {
    const char *paths[] = {
        // Android/ChromeOS
        "/generate_204",
        // Apple
        "/hotspot-detect.html",
        "/library/test/success.html",
        "/success.html",
        "/hotspot.html",
        // Windows
        "/connecttest.txt",
        "/ncsi.txt",
        "/connectivitycheck.txt",
        // Linux NM
        "/check_network_status.txt",
        // Kindle
        "/app.html",
        // Common probe URLs
        "/",
        "/index.html",
        "/wifi",
        "/portal"
    };
    
    for (size_t i = 0; i < sizeof(paths)/sizeof(paths[0]); ++i) {
        httpd_uri_t uri = {
            .uri       = paths[i],
            .method    = HTTP_GET,
            .handler   = redirect_to_portal,
            .user_ctx  = NULL
        };
        httpd_register_uri_handler(server, &uri);
        ESP_LOGI(TAG, "Registered captive probe route: %s", paths[i]);
    }
    
    // Catch-all last: send portal for any other GET to unknown host/path
    httpd_uri_t any = {
        .uri      = "/*",
        .method   = HTTP_GET,
        .handler  = portal_meta,
        .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &any);
    ESP_LOGI(TAG, "Registered catch-all route: /*");
}

// Simple test handler
esp_err_t wifi_test_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "Test endpoint called");
    const char* response = "HTTP server is working!";
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t wifi_scan_get_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "WiFi scan requested - URI: %s, Method: %s", req->uri, 
             (req->method == HTTP_GET) ? "GET" : "POST");
    
    // Check if scan task is available
    if (scan_queue == NULL || scan_task_handle == NULL) {
        ESP_LOGE(TAG, "WiFi scan task not initialized");
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    // Check if WiFi is in the right mode for scanning
    wifi_mode_t mode;
    esp_err_t mode_ret = esp_wifi_get_mode(&mode);
    if (mode_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get WiFi mode: %s", esp_err_to_name(mode_ret));
    } else {
        ESP_LOGI(TAG, "Current WiFi mode: %s", (mode == WIFI_MODE_APSTA) ? "AP+STA" : "Other");
    }
    
    // Create completion semaphore
    SemaphoreHandle_t completion_sem = xSemaphoreCreateBinary();
    if (completion_sem == NULL) {
        ESP_LOGE(TAG, "Failed to create completion semaphore");
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    // Variables to hold scan results
    cJSON *scan_result = NULL;
    esp_err_t scan_error = ESP_FAIL;
    
    // Queue scan request
    scan_queue_item_t item = {
        .req = req,
        .is_request = true,
        .completion_sem = completion_sem,
        .result_ptr = &scan_result,
        .error_ptr = &scan_error
    };
    
    if (xQueueSend(scan_queue, &item, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to queue scan request");
        vSemaphoreDelete(completion_sem);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    ESP_LOGI(TAG, "WiFi scan request queued successfully, waiting for completion...");
    
    // Wait for scan completion (with timeout)
    if (xSemaphoreTake(completion_sem, pdMS_TO_TICKS(30000)) == pdTRUE) {
        ESP_LOGI(TAG, "WiFi scan completed, sending response");
        
        // Send response from the HTTP handler task
        if (scan_error == ESP_OK && scan_result != NULL) {
            send_scan_response(req, scan_result);
            cJSON_Delete(scan_result);
        } else {
            // Send error response
            cJSON *error_response = cJSON_CreateObject();
            cJSON *networks = cJSON_CreateArray();
            cJSON_AddItemToObject(error_response, "networks", networks);
            cJSON_AddStringToObject(error_response, "error", "Scan failed");
            cJSON_AddStringToObject(error_response, "details", esp_err_to_name(scan_error));
            
            send_scan_response(req, error_response);
            cJSON_Delete(error_response);
        }
        
        vSemaphoreDelete(completion_sem);
        return ESP_OK;
    } else {
        ESP_LOGE(TAG, "WiFi scan timed out");
        vSemaphoreDelete(completion_sem);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
}

esp_err_t wifi_connect_post_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "WiFi connect requested");
    
    char content[256];
    int ret = httpd_req_recv(req, content, sizeof(content) - 1);
    if (ret <= 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    content[ret] = '\0';
    
    // Parse JSON
    cJSON *json = cJSON_Parse(content);
    if (json == NULL) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    cJSON *ssid = cJSON_GetObjectItem(json, "ssid");
    cJSON *password = cJSON_GetObjectItem(json, "password");
    
    if (!cJSON_IsString(ssid)) {
        cJSON_Delete(json);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    const char* password_str = cJSON_IsString(password) ? password->valuestring : "";
    
    // Save credentials
    esp_err_t err = wifi_manager_save_credentials(ssid->valuestring, password_str);
    
    cJSON *response = cJSON_CreateObject();
    if (err == ESP_OK) {
        cJSON_AddBoolToObject(response, "success", true);
        cJSON_AddStringToObject(response, "message", "Credentials saved, device will restart...");
        
        // Send response first
        char *response_string = cJSON_Print(response);
        httpd_resp_set_type(req, "application/json; charset=utf-8");
        httpd_resp_send(req, response_string, HTTPD_RESP_USE_STRLEN);
        
        free(response_string);
        cJSON_Delete(response);
        cJSON_Delete(json);
        
        // Restart device after a short delay to ensure response is sent
        vTaskDelay(pdMS_TO_TICKS(1000));
        ESP_LOGI(TAG, "Restarting device to connect to WiFi");
        esp_restart();
        
        return ESP_OK;
    } else {
        cJSON_AddBoolToObject(response, "success", false);
        cJSON_AddStringToObject(response, "error", "Failed to save credentials");
        
        char *response_string = cJSON_Print(response);
        httpd_resp_set_type(req, "application/json; charset=utf-8");
        httpd_resp_send(req, response_string, HTTPD_RESP_USE_STRLEN);
        
        free(response_string);
        cJSON_Delete(response);
        cJSON_Delete(json);
        
        return ESP_OK;
    }
}

esp_err_t wifi_setup_status_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "WiFi setup status requested");
    
    EventBits_t bits = xEventGroupGetBits(wifi_event_group);
    
    cJSON *response = cJSON_CreateObject();
    cJSON_AddBoolToObject(response, "ap_mode", (bits & WIFI_AP_MODE_BIT) ? true : false);
    cJSON_AddBoolToObject(response, "connected", (bits & WIFI_CONNECTED_BIT) ? true : false);
    cJSON_AddStringToObject(response, "mode", (bits & WIFI_AP_MODE_BIT) ? "setup" : "connected");
    
    char *response_string = cJSON_Print(response);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_send(req, response_string, HTTPD_RESP_USE_STRLEN);
    
    free(response_string);
    cJSON_Delete(response);
    
    return ESP_OK;
}

// Server management functions
esp_err_t wifi_setup_server_start(void)
{
    ESP_LOGI(TAG, "Starting WiFi Setup Server");
    
    // Initialize scan task and queue
    scan_queue = xQueueCreate(SCAN_QUEUE_SIZE, sizeof(scan_queue_item_t));
    if (scan_queue == NULL) {
        ESP_LOGE(TAG, "Failed to create scan queue");
        return ESP_FAIL;
    }
    
    scan_mutex = xSemaphoreCreateMutex();
    if (scan_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create scan mutex");
        vQueueDelete(scan_queue);
        return ESP_FAIL;
    }
    
    // Create scan task
    BaseType_t ret = xTaskCreate(wifi_scan_task, "wifi_scan_task", SCAN_TASK_STACK_SIZE, 
                                 NULL, SCAN_TASK_PRIORITY, &scan_task_handle);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create WiFi scan task");
        vQueueDelete(scan_queue);
        vSemaphoreDelete(scan_mutex);
        return ESP_FAIL;
    }
    
    ESP_LOGI(TAG, "WiFi scan task and queue initialized");
    
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 20;  // Increased from 10 to 20
    config.max_resp_headers = 8;
    config.backlog_conn = 5;
    
    ESP_LOGI(TAG, "WiFi Setup Server config: port=%d, max_handlers=%d", config.server_port, config.max_uri_handlers);
    
    if (httpd_start(&wifi_setup_server, &config) == ESP_OK) {
        ESP_LOGI(TAG, "HTTP server started, registering routes...");
        
        // CRITICAL: Register captive portal routes FIRST, before any other routes
        register_captive_probe_routes(wifi_setup_server);
        
        // Now register our application routes
        httpd_uri_t root_uri = {
            .uri = "/",
            .method = HTTP_GET,
            .handler = wifi_setup_root_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(wifi_setup_server, &root_uri);
        ESP_LOGI(TAG, "Registered root route: /");
        
        httpd_uri_t scan_uri = {
            .uri = "/api/wifi/scan",
            .method = HTTP_GET,
            .handler = wifi_scan_get_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(wifi_setup_server, &scan_uri);
        ESP_LOGI(TAG, "Registered scan route: /api/wifi/scan");
        
        httpd_uri_t connect_uri = {
            .uri = "/api/wifi/connect",
            .method = HTTP_POST,
            .handler = wifi_connect_post_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(wifi_setup_server, &connect_uri);
        ESP_LOGI(TAG, "Registered connect route: /api/wifi/connect");
        
        httpd_uri_t status_uri = {
            .uri = "/api/status",
            .method = HTTP_GET,
            .handler = wifi_setup_status_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(wifi_setup_server, &status_uri);
        ESP_LOGI(TAG, "Registered status route: /api/status");
        
        // Test endpoint
        httpd_uri_t test_uri = {
            .uri = "/test",
            .method = HTTP_GET,
            .handler = wifi_test_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(wifi_setup_server, &test_uri);
        ESP_LOGI(TAG, "Registered test route: /test");
        
        ESP_LOGI(TAG, "WiFi Setup Server started on port %d with captive portal support", config.server_port);
        return ESP_OK;
    }
    
    ESP_LOGE(TAG, "Failed to start WiFi Setup Server");
    return ESP_FAIL;
}

esp_err_t wifi_setup_server_stop(void)
{
    if (wifi_setup_server != NULL) {
        ESP_LOGI(TAG, "Stopping WiFi Setup Server");
        httpd_stop(wifi_setup_server);
        wifi_setup_server = NULL;
    }
    
    // Clean up scan task and resources
    if (scan_task_handle != NULL) {
        ESP_LOGI(TAG, "Deleting WiFi scan task");
        vTaskDelete(scan_task_handle);
        scan_task_handle = NULL;
    }
    
    if (scan_queue != NULL) {
        vQueueDelete(scan_queue);
        scan_queue = NULL;
    }
    
    if (scan_mutex != NULL) {
        vSemaphoreDelete(scan_mutex);
        scan_mutex = NULL;
    }
    
    ESP_LOGI(TAG, "WiFi Setup Server stopped and cleaned up");
    return ESP_OK;
}

bool wifi_setup_server_is_running(void)
{
    return (wifi_setup_server != NULL);
}
