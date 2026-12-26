idf_component_register(
    SRCS "receiver.c" "spectrum.c" "rx_recalibration.c" "rx_calibration_state.c" "rx_gain_verify.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    PRIV_REQUIRES esp_phy esp_wifi esp_event esp_timer esp_hw_support heap nvs_flash)

# Fail the link if static data or code reaches the capture bank.
target_link_options(${COMPONENT_LIB} INTERFACE "-T${CMAKE_CURRENT_LIST_DIR}/sram_guard.ld")

# Hooks into the PHY library, as in ESP-SDR's S3 build. They depend on the exact PHY archives:
# see "Changing the ESP-IDF version" in the README.
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=chip_v7_set_chan_ana"
    "-Wl,--wrap=set_rx_gain_cal_dc"
    "-Wl,--wrap=set_rx_gain_table")
