idf_component_register(
    SRCS "app_main.c" "ui.c" "net.c" "portal.c" "charm_config.c" "json_parse.c" "power.c" "display.c" "heap_report.c" "usb_prov.c" "usb_prov_parse.c" "wifi_list.c" "fw_manifest.c" "ota.c" "mic.c" "voice.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_http_server esp-tls mbedtls json
             esp_timer esp_driver_i2c lwip esp_lcd esp_driver_usb_serial_jtag
             app_update esp_app_format esp_driver_i2s)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
