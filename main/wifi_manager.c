#include "wifi_manager.h"
#include "shared.h"
#include "cert_manager.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "freertos/event_groups.h"
#include "esp_sntp.h"
#include "time.h"
// #include "esp_captive_portal.h"  // This might not be available in all ESP-IDF versions
// #include "esp_dns.h"  // This header doesn't exist in ESP-IDF v5.5.1
#include "lwip/err.h"
#include "lwip/sys.h"
#include "lwip/netdb.h"
#include "lwip/dns.h"
#include "lwip/udp.h"
#include "lwip/ip_addr.h"
#include "cJSON.h"
#include "web_server.h"

static const char *TAG = "WIFI_MANAGER";

// NTP synchronization status
static volatile bool s_ntp_synced = false;

// WiFi connection status
static volatile bool s_wifi_connected = false;

// NTP callback function
static void sntp_notification_cb(struct timeval *tv)
{
    ESP_LOGI(TAG, "NTP time synchronized: %s", ctime(&tv->tv_sec));
    s_ntp_synced = true;
}

// Wait for NTP synchronization with timeout
static esp_err_t wait_for_ntp_sync(uint32_t timeout_ms)
{
    ESP_LOGI(TAG, "Waiting for NTP synchronization before certificate requests...");
    
    // Set callback for NTP sync notification
    esp_sntp_set_time_sync_notification_cb(sntp_notification_cb);
    
    uint32_t start_time = xTaskGetTickCount();
    uint32_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    
    while (!s_ntp_synced && (xTaskGetTickCount() - start_time) < timeout_ticks) {
        vTaskDelay(pdMS_TO_TICKS(100));
        
        // Check if SNTP is running and try to get current time
        time_t now;
        time(&now);
        struct tm timeinfo;
        localtime_r(&now, &timeinfo);
        
        // If time is reasonable (after year 2020), consider it synced
        if (timeinfo.tm_year > (2020 - 1900)) {
            ESP_LOGI(TAG, "Time appears to be synchronized: %s", ctime(&now));
            s_ntp_synced = true;
            break;
        }
    }
    
    if (s_ntp_synced) {
        time_t now;
        time(&now);
        ESP_LOGI(TAG, "NTP synchronization successful. Current time: %s", ctime(&now));
        return ESP_OK;
    } else {
        ESP_LOGW(TAG, "NTP synchronization timeout after %d ms", timeout_ms);
        return ESP_ERR_TIMEOUT;
    }
}

// Forward declarations
static void cleanup_ap_services(void);

// NVS namespace and keys
#define NVS_NAMESPACE "wifi_config"
#define NVS_SSID_KEY "ssid"
#define NVS_PASSWORD_KEY "password"
#define NVS_CONFIGURED_KEY "configured"

// WiFi AP configuration - Use different subnet to avoid conflicts with client WiFi
#include "shared.h"
static char g_ap_ssid[32] = {0};
#include "app_config.h"
#define AP_PASSWORD APP_CFG_AP_PASSWORD
#define AP_CHANNEL  APP_CFG_AP_CHANNEL
#define AP_MAX_CONNECTIONS 4
#define AP_IP_ADDR APP_CFG_AP_IP
#define AP_NETMASK "255.255.255.0"
#define AP_GATEWAY APP_CFG_AP_IP

// Bit definitions are now in shared.h

// WiFi state
static bool wifi_ap_mode = false;
static bool wifi_connected = false;
static esp_netif_t* ap_netif = NULL;
static esp_netif_t* sta_netif = NULL;

// DNS server for captive portal detection
static struct udp_pcb *dns_pcb = NULL;
static TaskHandle_t dns_task_handle = NULL;

// Simple DNS response structure
typedef struct {
    uint16_t id;        // Transaction ID
    uint16_t flags;     // Response flags
    uint16_t qdcount;   // Question count
    uint16_t ancount;   // Answer count
    uint16_t nscount;   // Authority count
    uint16_t arcount;   // Additional count
} dns_header_t;

static void dns_server_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
    if (p == NULL) return;
    
    ESP_LOGI(TAG, "DNS query from %s:%d, len=%d", ipaddr_ntoa(addr), port, p->len);
    
    // Check if it's a valid DNS query (at least 12 bytes for header)
    if (p->len < 12) {
        ESP_LOGW(TAG, "DNS query too short: %d bytes", p->len);
        pbuf_free(p);
        return;
    }
    
    // Parse DNS header
    uint8_t *data = (uint8_t *)p->payload;
    uint16_t id = (data[0] << 8) | data[1];
    uint16_t flags = (data[2] << 8) | data[3];
    uint16_t qdcount = (data[4] << 8) | data[5];
    
    // Only respond to queries (not responses)
    if (flags & 0x8000) {
        ESP_LOGD(TAG, "Ignoring DNS response");
        pbuf_free(p);
        return;
    }
    
    // Must have at least one question
    if (qdcount == 0) {
        ESP_LOGD(TAG, "No questions in DNS query");
        pbuf_free(p);
        return;
    }
    
    // Parse the question section to get the domain name and query type
    uint8_t *qname = data + 12;
    uint16_t qtype = 0;
    uint16_t qclass = 0;
    
    // Find the end of the question name (null-terminated)
    uint8_t *qend = qname;
    while (*qend != 0 && qend < data + p->len) {
        qend++;
    }
    
    if (qend >= data + p->len - 4) {
        ESP_LOGW(TAG, "Invalid DNS query format");
        pbuf_free(p);
        return;
    }
    
    // Get query type and class
    qtype = (qend[1] << 8) | qend[2];
    qclass = (qend[3] << 8) | qend[4];
    
    ESP_LOGI(TAG, "DNS query: type=%d, class=%d", qtype, qclass);
    
    // Create DNS response - redirect ALL queries to our AP IP
    struct pbuf *resp = pbuf_alloc(PBUF_TRANSPORT, 128, PBUF_RAM);
    if (resp == NULL) {
        ESP_LOGE(TAG, "Failed to allocate response buffer");
        pbuf_free(p);
        return;
    }
    
    uint8_t *resp_data = (uint8_t *)resp->payload;
    int pos = 0;
    
    // DNS Header
    resp_data[pos++] = (id >> 8) & 0xFF;  // Transaction ID
    resp_data[pos++] = id & 0xFF;
    resp_data[pos++] = 0x81;  // Response flag, recursion desired
    resp_data[pos++] = 0x80;  // Recursion available
    resp_data[pos++] = 0x00;  // Questions count (high byte)
    resp_data[pos++] = 0x01;  // Questions count (low byte) - always 1
    resp_data[pos++] = 0x00;  // Answer count (high byte)
    resp_data[pos++] = 0x01;  // Answer count (low byte) - always 1
    resp_data[pos++] = 0x00;  // Authority count (high byte)
    resp_data[pos++] = 0x00;  // Authority count (low byte)
    resp_data[pos++] = 0x00;  // Additional count (high byte)
    resp_data[pos++] = 0x00;  // Additional count (low byte)
    
    // Copy the question section
    int qlen = (qend - qname) + 5;  // name + null + type + class
    memcpy(resp_data + pos, data + 12, qlen);  // Copy from original question
    pos += qlen;
    
    // Add answer section - redirect to AP IP
    resp_data[pos++] = 0xC0;  // Name compression pointer to question name
    resp_data[pos++] = 0x0C;  // Points to question name (12 bytes from start)
    resp_data[pos++] = (qtype >> 8) & 0xFF;  // Type (copy from question)
    resp_data[pos++] = qtype & 0xFF;
    resp_data[pos++] = (qclass >> 8) & 0xFF;  // Class (copy from question)
    resp_data[pos++] = qclass & 0xFF;
    resp_data[pos++] = 0x00;  // TTL (30 seconds for faster updates)
    resp_data[pos++] = 0x00;  // TTL
    resp_data[pos++] = 0x00;  // TTL
    resp_data[pos++] = 0x1E;  // TTL
    
    // For A records, return IPv4 address
    if (qtype == 1) {  // A record
        resp_data[pos++] = 0x00;  // Data length
        resp_data[pos++] = 0x04;  // Data length (4 bytes for IPv4)
        resp_data[pos++] = 192;   // IP: 192.168.75.1 (AP IP)
        resp_data[pos++] = 168;
        resp_data[pos++] = 75;
        resp_data[pos++] = 1;
    } else if (qtype == 28) {  // AAAA record (IPv6)
        resp_data[pos++] = 0x00;  // Data length
        resp_data[pos++] = 0x10;  // Data length (16 bytes for IPv6)
        // Return IPv6 loopback (::1) as a simple redirect
        for (int i = 0; i < 15; i++) {
            resp_data[pos++] = 0x00;
        }
        resp_data[pos++] = 0x01;
    } else {
        // For other record types, return empty data
        resp_data[pos++] = 0x00;  // Data length
        resp_data[pos++] = 0x00;  // Data length (0 bytes)
    }
    
    // Set actual length
    resp->len = pos;
    resp->tot_len = pos;
    
    // Send response
    esp_err_t err = udp_sendto(pcb, resp, addr, port);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to send DNS response: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "DNS response sent to %s:%d (ID: %d, type: %d)", ipaddr_ntoa(addr), port, id, qtype);
    }
    
    pbuf_free(resp);
    pbuf_free(p);
}

static void dns_task(void *pvParameters)
{
    ESP_LOGI(TAG, "DNS task started");
    
    while (1) {
        if (dns_pcb != NULL) {
            // DNS server is running, just wait
            vTaskDelay(pdMS_TO_TICKS(1000));
        } else {
            // DNS server stopped, wait longer
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }
}

static esp_err_t start_dns_server(void)
{
    ESP_LOGI(TAG, "Starting DNS server for captive portal");
    
    dns_pcb = udp_new_ip_type(IPADDR_TYPE_ANY);
    if (dns_pcb == NULL) {
        ESP_LOGE(TAG, "Failed to create DNS PCB");
        return ESP_FAIL;
    }
    
    // Bind to all interfaces on port 53
    err_t err = udp_bind(dns_pcb, IP_ANY_TYPE, 53);
    if (err != ERR_OK) {
        ESP_LOGE(TAG, "Failed to bind DNS server to port 53: %d", err);
        udp_remove(dns_pcb);
        dns_pcb = NULL;
        return ESP_FAIL;
    }
    
    // Set receive callback
    udp_recv(dns_pcb, dns_server_recv, NULL);
    
    // Create DNS task
    if (dns_task_handle == NULL) {
        xTaskCreatePinnedToCore(dns_task, "dns_task", 2048, NULL, 2, &dns_task_handle, 0);
    }
    
    ESP_LOGI(TAG, "DNS server started on port 53, bound to all interfaces");
    return ESP_OK;
}

static void stop_dns_server(void)
{
    if (dns_pcb != NULL) {
        ESP_LOGI(TAG, "Stopping DNS server");
        udp_remove(dns_pcb);
        dns_pcb = NULL;
    }
    
    if (dns_task_handle != NULL) {
        vTaskDelete(dns_task_handle);
        dns_task_handle = NULL;
    }
}

// Captive portal is handled by HTTP server with redirects

// WiFi event handler
static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                              int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_AP_START:
                ESP_LOGI(TAG, "WiFi AP started");
                wifi_ap_mode = true;
                xEventGroupSetBits(wifi_event_group, WIFI_AP_MODE_BIT);
                break;
            case WIFI_EVENT_AP_STOP:
                ESP_LOGI(TAG, "WiFi AP stopped");
                wifi_ap_mode = false;
                xEventGroupClearBits(wifi_event_group, WIFI_AP_MODE_BIT);
                break;
            case WIFI_EVENT_STA_START:
                ESP_LOGD(TAG, "WiFi STA started");
                esp_wifi_connect();
                break;
            case WIFI_EVENT_STA_DISCONNECTED:
                {
                    static int retry_count = 0;
                    const int max_retries = 5;
                    
                    ESP_LOGI(TAG, "WiFi disconnected, retry %d/%d", retry_count + 1, max_retries);
                    wifi_connected = false;
                    s_wifi_connected = false;  // Clear persistent connection status
                    xEventGroupClearBits(wifi_event_group, WIFI_CONNECTED_BIT);
                    
                    if (retry_count < max_retries) {
                        retry_count++;
                        vTaskDelay(pdMS_TO_TICKS(5000)); // Wait 5 seconds before retry
                        esp_wifi_connect();
                    } else {
                        ESP_LOGW(TAG, "Max retries reached, starting AP mode for captive portal");
                        retry_count = 0;
                        wifi_manager_start_ap_mode();
                    }
                }
                break;
            default:
                break;
        }
    } else if (event_base == IP_EVENT) {
        switch (event_id) {
            case IP_EVENT_STA_GOT_IP:
                {
                    ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
                    
                    // Check current WiFi mode
                    wifi_mode_t current_mode;
                    esp_wifi_get_mode(&current_mode);
                    ESP_LOGI(TAG, "Current WiFi mode: %s", 
                             (current_mode == WIFI_MODE_STA) ? "STA" : 
                             (current_mode == WIFI_MODE_AP) ? "AP" : 
                             (current_mode == WIFI_MODE_APSTA) ? "AP+STA" : "Unknown");
                    
                    ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
                    ESP_LOGI(TAG, "Gateway: " IPSTR, IP2STR(&event->ip_info.gw));
                    ESP_LOGI(TAG, "Netmask: " IPSTR, IP2STR(&event->ip_info.netmask));
                    
                    // Check if we're getting the correct gateway from DHCP
                    if (event->ip_info.gw.addr == 0) {
                        ESP_LOGW(TAG, "Gateway is 0.0.0.0 - this might indicate a network configuration issue");
                    } else if (event->ip_info.gw.addr == 0x014BA8C0) {  // 192.168.75.1 in network byte order
                        ESP_LOGW(TAG, "Gateway is still showing AP mode gateway (192.168.75.1) - network interface not properly reset");
                    } else {
                        ESP_LOGI(TAG, "Gateway looks correct: " IPSTR, IP2STR(&event->ip_info.gw));
                    }
                    
                    wifi_connected = true;
                    s_wifi_connected = true;  // Set persistent connection status
                    xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
                    
                    // Reset NTP sync status for new WiFi connection
                    s_ntp_synced = false;
                    cert_manager_reset_ntp_sync();
                    
                    // Wait for NTP synchronization before making certificate requests
                    ESP_LOGI(TAG, "WiFi connected, waiting for NTP synchronization...");
                    esp_err_t ntp_err = wait_for_ntp_sync(15000); // Wait up to 15 seconds
                    if (ntp_err != ESP_OK) {
                        ESP_LOGW(TAG, "NTP synchronization failed or timeout, proceeding with certificate request anyway");
                    }
                    
                    // Start certificate manager task now that WiFi is connected and NTP is synced
                    start_cert_manager_task();
                    
                    // Send certificate request (only after NTP sync)
                    if (cert_request_queue != NULL) {
                        // Get device IP
                        char ip_str[16];
                        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&event->ip_info.ip));
                        
                        // Create certificate request
                        struct {
                            char device_id[32];
                            char ip_address[16];
                            int days;
                        } cert_req;
                        
                        get_device_name(cert_req.device_id, sizeof(cert_req.device_id));
                        strcpy(cert_req.ip_address, ip_str);
                        cert_req.days = APP_CFG_CERT_VALID_DAYS;
                        
                        xQueueSend(cert_request_queue, &cert_req, portMAX_DELAY);
                    }
                }
                break;
            default:
                break;
        }
    }
}

esp_err_t wifi_manager_init(void)
{
    ESP_LOGI(TAG, "Initializing WiFi Manager");

    // TCP/IP adapter and event loop are initialized in main.c

    // Create default WiFi
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    // Register event handlers
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    // WiFi mode will be set later based on whether we have credentials or not
    // Don't set mode here - let the management task decide

    // Create network interfaces - we'll create them as needed
    // Don't create both interfaces upfront to avoid gateway confusion
    ap_netif = NULL;
    sta_netif = NULL;

    return ESP_OK;
}

esp_err_t wifi_manager_start_ap_mode(void)
{
    ESP_LOGI(TAG, "Starting AP mode");

    // Destroy existing AP interface if it exists to ensure clean configuration
    if (ap_netif != NULL) {
        esp_netif_dhcps_stop(ap_netif);
        esp_netif_destroy(ap_netif);
        ap_netif = NULL;
        ESP_LOGI(TAG, "Destroyed existing AP interface");
    }
    
    // Create fresh AP interface
    ap_netif = esp_netif_create_default_wifi_ap();
    ESP_LOGI(TAG, "Created fresh AP interface");
    
    // Immediately stop the auto-started DHCP server
    esp_netif_dhcps_stop(ap_netif);
    ESP_LOGI(TAG, "Stopped auto-started DHCP server");
    
    // Configure AP interface IP address
    esp_netif_ip_info_t ip_info;
    IP4_ADDR(&ip_info.ip, 192, 168, 75, 1);
    IP4_ADDR(&ip_info.gw, 192, 168, 75, 1);
    IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
    esp_netif_set_ip_info(ap_netif, &ip_info);
    ESP_LOGI(TAG, "AP interface configured with IP: 192.168.75.1");
    
    // Create STA interface for scanning if not already created
    if (sta_netif == NULL) {
        sta_netif = esp_netif_create_default_wifi_sta();

    }

    // Set WiFi mode to AP+STA to allow scanning while serving captive portal
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));

    // Configure AP
    if (g_ap_ssid[0] == '\0') {
        get_device_name(g_ap_ssid, sizeof(g_ap_ssid));
    }
    wifi_config_t wifi_config = { 0 };
    strncpy((char*)wifi_config.ap.ssid, g_ap_ssid, sizeof(wifi_config.ap.ssid));
    wifi_config.ap.ssid_len = strlen((char*)wifi_config.ap.ssid);
    wifi_config.ap.channel = AP_CHANNEL;
    strncpy((char*)wifi_config.ap.password, AP_PASSWORD, sizeof(wifi_config.ap.password));
    wifi_config.ap.max_connection = AP_MAX_CONNECTIONS;
    wifi_config.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    
    // Initialize STA interface for scanning (no connection needed)
    wifi_config_t sta_config = {0};  // Empty STA config - we won't connect
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_config));
    
    ESP_ERROR_CHECK(esp_wifi_start());

    // Note: DHCP Option 114 (Captive Portal) would be configured here if supported
    // For now, we rely on DNS hijacking and HTTP probe URL handling
    ESP_LOGI(TAG, "AP+STA mode started - DNS hijacking and probe URL handling enabled");

    // Configure DHCP server to use our custom subnet
    esp_netif_dns_info_t dns_info;
    dns_info.ip.u_addr.ip4.addr = ip_info.ip.addr;  // Use AP IP as DNS
    esp_netif_set_dns_info(ap_netif, ESP_NETIF_DNS_MAIN, &dns_info);
    
    // Configure DHCP server lease time
    uint32_t lease_time = 3600; // 1 hour
    esp_netif_dhcps_option(ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_IP_ADDRESS_LEASE_TIME, &lease_time, 4);
    
    // Start DHCP server on AP interface
    esp_err_t dhcp_err = esp_netif_dhcps_start(ap_netif);
    if (dhcp_err == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
        ESP_LOGI(TAG, "DHCP server already running on AP interface");
    } else if (dhcp_err == ESP_OK) {
        ESP_LOGI(TAG, "DHCP server started on AP interface with 192.168.75.x range");
    } else {
        ESP_LOGE(TAG, "Failed to start DHCP server: %s", esp_err_to_name(dhcp_err));
    }

    // Start DNS server for captive portal detection
    start_dns_server();

    // Set AP mode flag and signal event group
    wifi_ap_mode = true;
    xEventGroupSetBits(wifi_event_group, WIFI_AP_MODE_BIT);
    ESP_LOGI(TAG, "AP mode started and event bit set");

    return ESP_OK;
}


// Clean up all AP-related services
static void cleanup_ap_services(void)
{
    ESP_LOGI(TAG, "Cleaning up AP services for STA-only mode");
    
    // Stop DNS server
    stop_dns_server();
    
    // Stop DHCP server on AP interface if running
    if (ap_netif != NULL) {
        esp_netif_dhcps_stop(ap_netif);
        ESP_LOGI(TAG, "Stopped DHCP server on AP interface");
    }
    
    // Destroy AP interface completely
    if (ap_netif != NULL) {
        esp_netif_destroy(ap_netif);
        ap_netif = NULL;
        ESP_LOGI(TAG, "Destroyed AP interface");
    }
    
    // Clear AP mode flag
    wifi_ap_mode = false;
    xEventGroupClearBits(wifi_event_group, WIFI_AP_MODE_BIT);
}

esp_err_t wifi_manager_connect_sta_only(const char* ssid, const char* password)
{
    ESP_LOGI(TAG, "Connecting to WiFi in STA-only mode: %s", ssid);

    // Stop any running WiFi first
    esp_wifi_stop();
    
    // Clean up all AP services
    cleanup_ap_services();
    
    // Destroy and recreate STA interface to ensure clean state
    if (sta_netif != NULL) {
        esp_netif_destroy(sta_netif);
        sta_netif = NULL;
    }
    
    // Create fresh STA interface
    sta_netif = esp_netif_create_default_wifi_sta();
    ESP_LOGI(TAG, "Created fresh STA interface");

    // Configure STA interface to use DHCP
    ESP_ERROR_CHECK(esp_netif_dhcpc_start(sta_netif));
    ESP_LOGI(TAG, "STA interface configured for DHCP");

    // Set WiFi mode to STA only
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_LOGI(TAG, "WiFi mode set to STA-only");

    // Configure STA
    wifi_config_t wifi_config = {0};
    strncpy((char*)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char*)wifi_config.sta.password, password, sizeof(wifi_config.sta.password) - 1);

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    
    ESP_LOGI(TAG, "WiFi started in STA-only mode");

    return ESP_OK;
}

esp_err_t wifi_manager_connect_sta(const char* ssid, const char* password)
{
    ESP_LOGI(TAG, "Connecting to WiFi: %s", ssid);

    // Create STA interface if not already created
    if (sta_netif == NULL) {
        sta_netif = esp_netif_create_default_wifi_sta();
    }

    // Ensure AP interface is not created when connecting as STA
    if (ap_netif != NULL) {
        ESP_LOGI(TAG, "Cleaning up AP interface for STA-only mode");
        esp_netif_destroy(ap_netif);
        ap_netif = NULL;
    }

    // Configure STA interface to use DHCP
    ESP_ERROR_CHECK(esp_netif_dhcpc_start(sta_netif));
    ESP_LOGI(TAG, "STA interface configured for DHCP");

    // Configure STA
    wifi_config_t wifi_config = {0};
    strncpy((char*)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char*)wifi_config.sta.password, password, sizeof(wifi_config.sta.password) - 1);

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    return ESP_OK;
}

esp_err_t wifi_manager_save_credentials(const char* ssid, const char* password)
{
    ESP_LOGI(TAG, "Saving WiFi credentials");

    nvs_handle_t nvs_handle;
    esp_err_t err;

    // Open NVS
    err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error opening NVS handle: %s", esp_err_to_name(err));
        return err;
    }

    // Save SSID
    err = nvs_set_str(nvs_handle, NVS_SSID_KEY, ssid);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error saving SSID: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    // Save password
    err = nvs_set_str(nvs_handle, NVS_PASSWORD_KEY, password);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error saving password: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    // Mark as configured
    uint8_t configured = 1;
    err = nvs_set_u8(nvs_handle, NVS_CONFIGURED_KEY, configured);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error marking as configured: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    // Commit changes
    err = nvs_commit(nvs_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error committing NVS: %s", esp_err_to_name(err));
    }

    nvs_close(nvs_handle);
    return err;
}

esp_err_t wifi_manager_load_credentials(wifi_credentials_t* config)
{
    ESP_LOGI(TAG, "Loading WiFi credentials");

    nvs_handle_t nvs_handle;
    esp_err_t err;

    // Open NVS
    err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error opening NVS handle: %s", esp_err_to_name(err));
        return err;
    }

    // Check if configured
    uint8_t configured = 0;
    err = nvs_get_u8(nvs_handle, NVS_CONFIGURED_KEY, &configured);
    if (err != ESP_OK || configured == 0) {
        ESP_LOGI(TAG, "No WiFi credentials found");
        nvs_close(nvs_handle);
        return ESP_ERR_NOT_FOUND;
    }

    // Load SSID
    size_t ssid_len = sizeof(config->ssid);
    err = nvs_get_str(nvs_handle, NVS_SSID_KEY, config->ssid, &ssid_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error loading SSID: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    // Load password
    size_t password_len = sizeof(config->password);
    err = nvs_get_str(nvs_handle, NVS_PASSWORD_KEY, config->password, &password_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error loading password: %s", esp_err_to_name(err));
        nvs_close(nvs_handle);
        return err;
    }

    config->is_configured = true;
    nvs_close(nvs_handle);
    return ESP_OK;
}

bool wifi_manager_has_credentials(void)
{
    wifi_credentials_t config;
    return wifi_manager_load_credentials(&config) == ESP_OK;
}

bool wifi_manager_is_connected(void)
{
    return s_wifi_connected;
}

void wifi_management_task(void* pvParameters)
{
    ESP_LOGI(TAG, "WiFi Management Task started");

    // Wait for initialization
    vTaskDelay(pdMS_TO_TICKS(1000));

    // Check if we have stored credentials
    wifi_credentials_t config;
    if (wifi_manager_load_credentials(&config) == ESP_OK) {
        ESP_LOGI(TAG, "Found stored credentials, connecting to: %s", config.ssid);
        // Only start STA mode when we have credentials - never start AP mode
        wifi_manager_connect_sta_only(config.ssid, config.password);
    } else {
        ESP_LOGI(TAG, "No stored credentials, starting AP mode for captive portal");
        wifi_manager_start_ap_mode();
    }

    // Main task loop
    while (1) {
        // Wait for WiFi events with timeout
        EventBits_t bits = xEventGroupWaitBits(
            wifi_event_group,
            WIFI_CONNECTED_BIT | WIFI_AP_MODE_BIT,
            pdFALSE,  // Don't clear bits
            pdFALSE,  // Wait for any bit
            pdMS_TO_TICKS(10000)  // 10 second timeout
        );
        
        if (bits & WIFI_CONNECTED_BIT) {
            // WiFi is connected, stop AP mode if it's running
            if (wifi_ap_mode) {
                ESP_LOGI(TAG, "WiFi connected, stopping AP mode");
                stop_dns_server();  // Stop DNS server
                
                // Stop WiFi completely to clean up interfaces
                esp_wifi_stop();
                
                // Switch to STA only mode
                esp_wifi_set_mode(WIFI_MODE_STA);
                
                // Restart WiFi in STA mode only
                esp_wifi_start();
                
                wifi_ap_mode = false;
                xEventGroupClearBits(wifi_event_group, WIFI_AP_MODE_BIT);
            }
            // Only log once when connected
            static bool connected_logged = false;
            if (!connected_logged) {
                ESP_LOGI(TAG, "WiFi connected, ready for secure operations");
                connected_logged = true;
            }
        } else if (bits & WIFI_AP_MODE_BIT) {
            // In AP mode, serve captive portal - only log once
            static bool ap_logged = false;
            if (!ap_logged) {
                ESP_LOGI(TAG, "AP mode active, serving captive portal");
                ap_logged = true;
            }
        }
        // Remove timeout logging to reduce verbosity
    }
}
