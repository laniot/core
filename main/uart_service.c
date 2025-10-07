#include "uart_service.h"
#include "esp_log.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>

static const char *TAG = "UART_SERVICE";

#include "app_config.h"
#define UART_PORT       (APP_CFG_UART_PORT==0?UART_NUM_0:(APP_CFG_UART_PORT==1?UART_NUM_1:UART_NUM_2))
#define UART_RX_GPIO    APP_CFG_UART_RX_GPIO
#define UART_TX_GPIO    APP_CFG_UART_TX_GPIO
#define UART_BUF_SZ     1024

static bool s_streaming = false;

static uart_service_cfg_t s_cfg = { .baud_rate = 9600, .data_bits = 8, .parity = 0, .stop_bits = 1 };

static void load_cfg(void)
{
    nvs_handle_t h; if (nvs_open("uart", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v;
    if (nvs_get_i32(h, "baud", &v) == ESP_OK) s_cfg.baud_rate = v;
    if (nvs_get_i32(h, "dbits", &v) == ESP_OK) s_cfg.data_bits = v;
    if (nvs_get_i32(h, "parity", &v) == ESP_OK) s_cfg.parity = v;
    if (nvs_get_i32(h, "sbits", &v) == ESP_OK) s_cfg.stop_bits = v;
    nvs_close(h);
}

static void save_cfg(void)
{
    nvs_handle_t h; if (nvs_open("uart", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "baud", s_cfg.baud_rate);
    nvs_set_i32(h, "dbits", s_cfg.data_bits);
    nvs_set_i32(h, "parity", s_cfg.parity);
    nvs_set_i32(h, "sbits", s_cfg.stop_bits);
    nvs_commit(h); nvs_close(h);
    ESP_LOGI(TAG, "Saved UART cfg: baud=%d dbits=%d parity=%d sbits=%d", s_cfg.baud_rate, s_cfg.data_bits, s_cfg.parity, s_cfg.stop_bits);
}

static uart_parity_t map_parity(int p)
{
    switch (p) {
        case 1: return UART_PARITY_EVEN;
        case 2: return UART_PARITY_ODD;
        case 3: // Mark (stick 1) not directly supported; approximate as odd
            return UART_PARITY_ODD;
        case 4: // Space (stick 0) approximate as even
            return UART_PARITY_EVEN;
        default: return UART_PARITY_DISABLE;
    }
}

static uart_word_length_t map_word_len(int d)
{
    switch (d) {
        case 5: return UART_DATA_5_BITS;
        case 6: return UART_DATA_6_BITS;
        case 7: return UART_DATA_7_BITS;
        default: return UART_DATA_8_BITS;
    }
}

static uart_stop_bits_t map_stop_bits(int s)
{
    return (s == 2) ? UART_STOP_BITS_2 : UART_STOP_BITS_1;
}

static void apply_uart_cfg(void)
{
    uart_config_t uc = {
        .baud_rate = s_cfg.baud_rate,
        .data_bits = map_word_len(s_cfg.data_bits),
        .parity    = map_parity(s_cfg.parity),
        .stop_bits = map_stop_bits(s_cfg.stop_bits),
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_param_config(UART_PORT, &uc);
    uart_set_pin(UART_PORT, UART_TX_GPIO, UART_RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    ESP_LOGI(TAG, "Applied UART2 cfg (RX=%d, TX=%d): %d-%d%c%d", UART_RX_GPIO, UART_TX_GPIO,
             s_cfg.baud_rate, s_cfg.data_bits,
             (s_cfg.parity==0?'N':(s_cfg.parity==1?'E':(s_cfg.parity==2?'O':(s_cfg.parity==3?'M':'S')))),
             s_cfg.stop_bits);
}

// Server-Sent Events endpoint for UART data streaming
esp_err_t uart_service_stream(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/event-stream; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "Connection", "keep-alive");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    char *buf = malloc(UART_BUF_SZ); if (!buf) return ESP_FAIL;
    char *line_buf = malloc(UART_BUF_SZ); if (!line_buf) { free(buf); return ESP_FAIL; }
    int line_pos = 0;
    
    int keepalive_count = 0;
    while (s_streaming) {
        int n = uart_read_bytes(UART_PORT, (uint8_t*)buf, UART_BUF_SZ-2, pdMS_TO_TICKS(100));
        if (n > 0) {
            // Process each character to build complete lines
            for (int i = 0; i < n; i++) {
                char c = buf[i];
                if (c == '\n' || c == '\r') {
                    // End of line - send the complete line
                    if (line_pos > 0) {
                        line_buf[line_pos] = '\0';
                        
                        
                        // Format as Server-Sent Event: "data: <content>\n\n"
                        char sse_buf[UART_BUF_SZ + 20];
                        int sse_len = snprintf(sse_buf, sizeof(sse_buf), "data: %s\n\n", line_buf);
                        
                        esp_err_t ret = httpd_resp_send_chunk(req, sse_buf, sse_len);
                        if (ret != ESP_OK) {
                            ESP_LOGW(TAG, "Stream connection lost, stopping");
                            s_streaming = false;
                            free(buf); free(line_buf);
                            return ESP_OK;
                        }
                        
                        ESP_LOGI(TAG, "Sent line to terminal: %s", line_buf);
                        line_pos = 0; // Reset for next line
                    }
                } else if (c >= 32 && c <= 126) { // Printable characters only
                    if (line_pos < UART_BUF_SZ - 1) {
                        line_buf[line_pos++] = c;
                    }
                }
            }
            
            keepalive_count = 0;
        } else {
            keepalive_count++;
            // send keepalive every 10 iterations (1 second)
            if (keepalive_count >= 10) {
                const char *ka = "data: \n\n";
                esp_err_t ret = httpd_resp_send_chunk(req, ka, strlen(ka));
                if (ret != ESP_OK) {
                    ESP_LOGW(TAG, "Stream connection lost during keepalive, stopping");
                    s_streaming = false;
                    break;
                }
                keepalive_count = 0;
            }
        }
        taskYIELD();
    }
    free(buf);
    free(line_buf);
    httpd_resp_send_chunk(req, NULL, 0);
    ESP_LOGI(TAG, "Stream ended");
    return ESP_OK;
}
void uart_service_init(void)
{
    load_cfg();
    
    // Initialize UART2 driver on startup so it's available for button service
    uart_config_t uc = {
        .baud_rate = s_cfg.baud_rate,
        .data_bits = map_word_len(s_cfg.data_bits),
        .parity    = map_parity(s_cfg.parity),
        .stop_bits = map_stop_bits(s_cfg.stop_bits),
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    
    // Install driver only if not installed yet
    if (uart_is_driver_installed(UART_PORT) == false) {
        uart_driver_install(UART_PORT, UART_BUF_SZ, UART_BUF_SZ, 0, NULL, 0);
    }
    uart_param_config(UART_PORT, &uc);
    uart_set_pin(UART_PORT, UART_TX_GPIO, UART_RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    
    ESP_LOGI(TAG, "UART2 initialized (TX=%d, RX=%d): %d-%d%c%d", 
             UART_TX_GPIO, UART_RX_GPIO, s_cfg.baud_rate, s_cfg.data_bits,
             (s_cfg.parity==0?'N':(s_cfg.parity==1?'E':(s_cfg.parity==2?'O':(s_cfg.parity==3?'M':'S')))),
             s_cfg.stop_bits);
}

// Backend API used by admin server
void uart_service_get_cfg(uart_service_cfg_t *out)
{ if (!out) return; out->baud_rate=s_cfg.baud_rate; out->data_bits=s_cfg.data_bits; out->parity=s_cfg.parity; out->stop_bits=s_cfg.stop_bits; }
void uart_service_set_cfg(const uart_service_cfg_t *in)
{ if (!in) return; s_cfg=*in; save_cfg(); }
void uart_service_apply(void)
{ apply_uart_cfg(); }
void uart_service_connect(void)
{ 
    if (!s_streaming){ 
        // Apply any configuration changes
        apply_uart_cfg(); 
        s_streaming=true; 
        ESP_LOGI(TAG, "Terminal open (streaming ON)");
        
        // Send test message to UART2 TX (GPIO 19)
        const char *test_msg = "One small step for man, one giant leap for mankind\n";
        uart_write_bytes(UART_PORT, test_msg, strlen(test_msg));
        ESP_LOGI(TAG, "Sent test message via UART2 TX (GPIO 19)");
    } 
}
void uart_service_disconnect(void)
{ s_streaming=false; ESP_LOGI(TAG, "Terminal close (streaming OFF)"); }
bool uart_service_is_streaming(void)
{ return s_streaming; }



