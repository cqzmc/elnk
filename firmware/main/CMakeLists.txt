idf_component_register(
    SRCS "main.c" "panel.c" "frame.c" "web.c" "weather.c" "usb_upload.c" "wifi.c" "wifi_setup.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_uart esp_event esp_http_client
        esp_http_server esp_netif esp_timer esp_wifi espressif__mdns
        joltwallet__littlefs json mbedtls nvs_flash
    EMBED_TXTFILES "web/index.html" "web/style.css" "web/app.js")
