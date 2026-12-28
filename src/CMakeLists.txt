include_directories(${lit5v_SOURCE_DIR}/include)

option(LIT5V_ENABLE_OTA "Enable Wi-Fi OTA firmware updater (Pico 2 W)" OFF)
option(LIT5V_ALLOW_NETWORK_OTA "Allow triggering OTA update mode over wireless network CLI" ON)
set(WIFI_SSID "" CACHE STRING "Wi-Fi SSID for Pico 2 W")
set(WIFI_PASSWORD "" CACHE STRING "Wi-Fi Password for Pico 2 W")
set(MQTT_HOST "" CACHE STRING "Home Assistant MQTT broker host/IP")
set(MQTT_PORT "1883" CACHE STRING "Home Assistant MQTT broker TCP port")
set(MQTT_USER "" CACHE STRING "Home Assistant MQTT username")
set(MQTT_PASSWORD "" CACHE STRING "Home Assistant MQTT password")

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
    ha_mqtt.c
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
    if (LIT5V_ALLOW_NETWORK_OTA)
        set(LIT5V_ALLOW_NETWORK_OTA_DEF 1)
    else()
        set(LIT5V_ALLOW_NETWORK_OTA_DEF 0)
    endif()
    if (NOT MQTT_PORT)
        set(MQTT_PORT 1883)
    endif()

    # Escape backslashes and double-quotes for C string literals in generated header
    # (avoids CMake dropping -D macros containing '#' or other special characters)
    foreach(_var WIFI_SSID WIFI_PASSWORD MQTT_HOST MQTT_USER MQTT_PASSWORD)
        string(REPLACE "\\" "\\\\" ${_var}_ESC "${${_var}}")
        string(REPLACE "\"" "\\\"" ${_var}_ESC "${${_var}_ESC}")
    endforeach()

    configure_file(
        ${lit5v_SOURCE_DIR}/include/net_secrets.h.in
        ${CMAKE_CURRENT_BINARY_DIR}/generated/net_secrets.h
        @ONLY
    )

    target_include_directories(lit5v_core PUBLIC
        ${CMAKE_CURRENT_BINARY_DIR}/generated
    )
    target_compile_definitions(lit5v_core PUBLIC
        LIT5V_ENABLE_OTA=1
        LIT5V_ALLOW_NETWORK_OTA=${LIT5V_ALLOW_NETWORK_OTA_DEF}
        PICO_CRT0_IMAGE_TYPE_TBYB=1
        PICO_FLASH_ASSUME_CORE1_SAFE=1
    )
    target_link_libraries(lit5v_core
        pico_cyw43_arch_lwip_poll
        pico_lwip_mqtt
        pico_bootrom
        boot_picobin_headers
        boot_picoboot_headers
        boot_uf2_headers
    )
endif()

# Set up lit5v main
add_executable(lit5v lit5v.c)
if (LIT5V_ENABLE_OTA)
    pico_set_binary_version(lit5v MAJOR 1 MINOR 18)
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
