include_directories(${lit5v_SOURCE_DIR}/include)

option(LIT5V_ENABLE_OTA "Enable Wi-Fi OTA firmware updater (Pico 2 W)" OFF)
set(WIFI_SSID "" CACHE STRING "Wi-Fi SSID for OTA updates")
set(WIFI_PASSWORD "" CACHE STRING "Wi-Fi Password for OTA updates")

# Core turntable controller library
add_library(lit5v_core
    lit5v_gpio.c
    button_events.c
    as5600.c
    platter_control.c
    turntable_fsm.c
    ota_updater.c
    spsc_ring.c
    wireless_serial.c
)

target_link_libraries(lit5v_core
    pico_stdlib
    hardware_pwm
    hardware_adc
    hardware_i2c
    hardware_flash
    hardware_sync
    pico_util
    pico_multicore
)

if (LIT5V_ENABLE_OTA)
    target_compile_definitions(lit5v_core PUBLIC
        LIT5V_ENABLE_OTA=1
        PICO_CRT0_IMAGE_TYPE_TBYB=1
        PICO_FLASH_ASSUME_CORE1_SAFE=1
        WIFI_SSID="${WIFI_SSID}"
        WIFI_PASSWORD="${WIFI_PASSWORD}"
    )
    target_link_libraries(lit5v_core
        pico_cyw43_arch_lwip_poll
        pico_bootrom
        boot_picobin_headers
        boot_picoboot_headers
        boot_uf2_headers
    )
endif()

# Set up lit5v main
add_executable(lit5v lit5v.c)
if (LIT5V_ENABLE_OTA)
    pico_set_binary_version(lit5v MAJOR 1 MINOR 14)
    pico_set_uf2_family(lit5v "rp2350-arm-s")
endif()
target_link_libraries(lit5v
    pico_stdlib
    lit5v_core
)

# Enable USB CDC serial stdio output and UART
pico_enable_stdio_usb(lit5v 1)
pico_enable_stdio_uart(lit5v 1)

# Create map/bin/hex/uf2 output files
pico_add_extra_outputs(lit5v)

# Standalone verification executable for Platter Motor & AS5600 Encoder
add_executable(test_platter test_platter.c)
target_link_libraries(test_platter
    pico_stdlib
    lit5v_core
)
pico_enable_stdio_usb(test_platter 1)
pico_enable_stdio_uart(test_platter 1)
pico_add_extra_outputs(test_platter)
