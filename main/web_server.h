#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

// Function declarations
esp_err_t web_server_init(void);
esp_err_t web_server_start_http(void);
esp_err_t web_server_start_https(void);
esp_err_t web_server_stop(void);
void web_server_task(void* pvParameters);

// HTTP server handlers
esp_err_t root_get_handler(httpd_req_t *req);
esp_err_t wifi_scan_get_handler(httpd_req_t *req);
esp_err_t wifi_connect_post_handler(httpd_req_t *req);
esp_err_t status_get_handler(httpd_req_t *req);

#ifdef __cplusplus
}
#endif

#endif // WEB_SERVER_H
