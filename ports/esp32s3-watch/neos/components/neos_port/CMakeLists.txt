# What the watch gives NEos in place of the Pi's: the clock, restart,
# the screen, the flash disk, the TF card, touch, and the Pi-only calls the shell
# makes (each says it is not here), and the battery (the power chip,
# read only).
set(R ${CMAKE_CURRENT_LIST_DIR}/../../../../..)
idf_component_register(SRCS "port.c" "screen.c" "disk.c" "input.c" "battery.c" "sdcard.c"
    INCLUDE_DIRS "include" ${R}/drivers/rpi
    PRIV_INCLUDE_DIRS ${R}/nb
    REQUIRES esp_timer esp_lcd esp_partition esp_driver_sdmmc sdmmc)
