idf_component_register(
    SRCS "main.cpp" "screen.cpp" "lte.cpp" "network.cpp" "nr.cpp" "phones.cpp"
    INCLUDE_DIRS "."
    REQUIRES receiver driver esp_lcd esp_adc esp_mm esp_timer efuse nvs_flash esp_driver_usb_serial_jtag esp_driver_sdspi fatfs sdmmc vfs)
