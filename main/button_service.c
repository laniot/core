#include "button_service.h"
#include "app_config.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include <limits.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "wss_service.h"
#include "uart_service.h"
#include "tcp_server_service.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_system.h"

// Configuration
#define BUTTON_GPIO             APP_CFG_BUTTON_GPIO
#define BUTTON_ACTIVE_LEVEL     APP_CFG_BUTTON_ACTIVE_LEVEL
#define DEBOUNCE_MS             40
#define HOLD_MS                 3000

// UART configuration for sending messages
#define UART_PORT               UART_NUM_2
#define UART_TX_GPIO            19
#define UART_RX_GPIO            18

static const char *TAG = "BUTTON_SERVICE";
static TaskHandle_t s_button_task = NULL;
static volatile bool s_running = false;

// Helper function to broadcast message to all services
static void broadcast_to_all_services(const char *message)
{
    // Send to WSS clients
    wss_service_broadcast_text(message);
    
    // Send to TCP clients (need to convert string to bytes)
    tcp_server_service_broadcast((const uint8_t *)message, strlen(message));
}

static bool read_button_level(void)
{
    int level = gpio_get_level(BUTTON_GPIO);
    return (BUTTON_ACTIVE_LEVEL == 0) ? (level == 0) : (level != 0);
}

static void send_uart_message(void)
{
    // Ensure UART driver is installed by uart_service before writing
    const char *message = "One small step for man, one giant leap for mankind\n";
    int bytes_written = uart_write_bytes(UART_PORT, message, strlen(message));
    ESP_LOGI(TAG, "Sent %d bytes to UART2 (TX=%d) via button press", bytes_written, UART_TX_GPIO);
    
    // Wait a bit for any response
    vTaskDelay(pdMS_TO_TICKS(100));
    
    // Try to read any response
    uint8_t data[256];
    int len = uart_read_bytes(UART_PORT, data, sizeof(data) - 1, pdMS_TO_TICKS(500));
    if (len > 0) {
        data[len] = '\0';
        ESP_LOGI(TAG, "Received %d bytes from UART2: %s", len, (char*)data);
    } else {
        ESP_LOGI(TAG, "No response received from UART2");
    }
}

static void perform_wipe_and_reboot(void)
{
    // Erase WiFi credentials
    nvs_handle_t h;
    if (nvs_open("wifi_config", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "password");
        nvs_erase_key(h, "configured");
        nvs_commit(h);
        nvs_close(h);
    }
    // Erase certificates namespace as well
    if (nvs_open("certificates", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h); // remove device_key, server_crt, valid flag
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "Certificates erased from NVS");
    }
    // Reset admin credentials to default
    if (nvs_open("admin", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "user", "admin");
        nvs_set_str(h, "pass", "admin");
        nvs_commit(h);
        nvs_close(h);
    }
    // Clear WSS namespace so boot uses Kconfig default
    if (nvs_open("wss", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "WSS state erased from NVS");
    }
    // Broadcast to all services (WSS and TCP)
    broadcast_to_all_services("Wipe & Reset: credentials cleared, rebooting…\r\n");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static void button_task(void *arg)
{
    (void)arg;
    TickType_t last_change = 0;
    bool prev = false;
    int64_t pressed_since_ms = -1;
    bool threshold_reached = false;
    for (;;) {
        bool now = read_button_level();
        TickType_t now_ticks = xTaskGetTickCount();
        if (now != prev) {
            if (last_change == 0 || (now_ticks - last_change) * portTICK_PERIOD_MS >= DEBOUNCE_MS) {
                last_change = now_ticks;
                prev = now;
                if (now) {
                    pressed_since_ms = (int64_t)(esp_timer_get_time() / 1000);
                    threshold_reached = false;
                    // Broadcast to all services (WSS and TCP)
                    broadcast_to_all_services("Hold button 3s then release to Wipe & Reboot\r\n");
                } else {
                    // Released
                    if (threshold_reached) {
                        perform_wipe_and_reboot();
                    } else {
                        // Short press - send UART message
                        send_uart_message();
                    }
                    pressed_since_ms = -1;
                    threshold_reached = false;
                }
            }
        }

        if (pressed_since_ms > 0 && !threshold_reached) {
            int64_t elapsed = (int64_t)(esp_timer_get_time() / 1000) - pressed_since_ms;
            if (elapsed >= HOLD_MS) {
                threshold_reached = true;
                // Broadcast to all services (WSS and TCP)
                broadcast_to_all_services("Release button to Wipe & Reboot\r\n");
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void button_service_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = (BUTTON_ACTIVE_LEVEL == 0) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = (BUTTON_ACTIVE_LEVEL != 0) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    ESP_LOGI(TAG, "Button initialized on GPIO %d", BUTTON_GPIO);
}

void button_service_start(void)
{
    if (s_button_task || s_running) return;
    s_running = true;
    xTaskCreatePinnedToCore(button_task, "button_task", 3072, NULL, 4, &s_button_task, 0);
}

void button_service_stop(void)
{
    if (!s_button_task) return;
    vTaskDelete(s_button_task);
    s_button_task = NULL;
    s_running = false;
}


