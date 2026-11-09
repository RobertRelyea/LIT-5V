include_directories(${lit5v_SOURCE_DIR}/include)

# Core turntable controller library
add_library(lit5v_core
    lit5v_gpio.c
    button_events.c
    as5600.c
    platter_control.c
    turntable_fsm.c
)

target_link_libraries(lit5v_core
    pico_stdlib
    hardware_pwm
    hardware_adc
    hardware_i2c
    hardware_flash
    hardware_sync
    pico_util
)

# Set up lit5v main
add_executable(lit5v lit5v.c)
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
