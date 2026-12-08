idf_component_register(
    SRCS "neos_main.c" "port_wifi.c" "port_net.c" "port_tls.c" "port_crash.c"
    PRIV_REQUIRES neos_core neos_port esp_timer esp_wifi esp_netif esp_event nvs_flash lwip esp_eth mbedtls esp_system)
# the restart note: port_crash.c sees a crash before ESP-IDF's handler
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
# a test build that crashes on the first restart-note ask: idf.py -D NEOS_CRASH_TEST=1
if(NEOS_CRASH_TEST)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NEOS_CRASH_TEST)
endif()
