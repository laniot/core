#ifndef SHARED_H
#define SHARED_H

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"

// Global variables shared between modules
extern EventGroupHandle_t wifi_event_group;
extern QueueHandle_t cert_request_queue;

// Event group bits
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_AP_MODE_BIT BIT1

// Certificate request structure
typedef struct {
    char device_id[32];
    char ip_address[16];
    int days;
} cert_request_t;

// Task management functions
void start_cert_manager_task(void);
void stop_cert_manager_task(void);

// Device naming
void get_device_name(char *out_name, size_t out_len);

#endif // SHARED_H
