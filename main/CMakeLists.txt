idf_component_register(SRCS "main.c"
                             "wifi_manager.c"
                             "cert_manager.c"
                             "web_server.c"
                             "wifi_setup_server.c"
                             "iot_admin_server.c"
                             "wss_service.c"
                             "tcp_server_service.c"
                             "button_service.c"
                             "uart_service.c"
                             "uart_broadcast.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_wifi esp_http_server esp_https_server esp-tls esp_http_client json nvs_flash esp_netif esp_event esp_timer
                    PRIV_REQUIRES esp_driver_gpio esp_driver_uart driver)