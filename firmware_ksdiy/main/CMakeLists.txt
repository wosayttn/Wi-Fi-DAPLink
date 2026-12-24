set(srcs
    main.c timer.c tcp_server.c usbip_server.c DAP_handle.c
    uart_bridge.c wifi_handle.c wifi_cli.c led_status.c lcd_status.c)

if(CONFIG_USE_WEBSOCKET_DAP)
    list(APPEND srcs websocket_server.c)
endif()

# Modern registration: IDF v6.1 legacy register_component() ignores
# COMPONENT_ADD_INCLUDEDIRS, so "main/..." and "components/..." includes
# need the project root on the include path explicitly.
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "." "${PROJECT_PATH}"
    REQUIRES DAP USBIP elaphureLink kcp microlink espressif__mdns nvs_flash
             esp_driver_rmt esp_lcd esp_driver_spi esp_driver_gpio
             esp_driver_uart esp_netif)
