/**
 * test_platter.c
 *
 * Standalone hardware verification test for:
 * 1. Platter Drive Motor (40 kHz ultrasonic PWM on GPIO 14)
 * 2. AS5600 Magnetic Encoder (I2C0 on GPIO 12 SDA / GPIO 13 SCL)
 *
 * Provides real-time sensor diagnostics, manual motor duty control,
 * and speed/angle readout over USB CDC serial and UART0.
 */

#include "pico/stdlib.h"
#include "lit5v_gpio.h"
#include "as5600.h"
#include "hardware/i2c.h"
#include <stdio.h>
#include <math.h>

static float motor_duty = 0.0f;
static float saved_duty = 30.0f;
static bool motor_running = false;

static void print_help(void)
{
    printf("\n=== Platter & Encoder Verification Console ===\n");
    printf("  + / -       : Adjust motor PWM duty cycle by +/- 5.0%%\n");
    printf("  } / {       : Adjust motor PWM duty cycle by +/- 1.0%%\n");
    printf("  0           : Stop motor (0%% duty)\n");
    printf("  1 - 9       : Set motor duty directly (10%%, 20%%, ... 90%%)\n");
    printf("  SPACE       : Toggle motor ON / OFF\n");
    printf("  r           : Run automated motor ramp sweep (0%% -> 60%% -> 0%%)\n");
    printf("  ? or h      : Show this help menu\n");
    printf("==============================================\n\n");
}

static void apply_duty(float duty)
{
    if (duty < 0.0f) duty = 0.0f;
    if (duty > 100.0f) duty = 100.0f;
    motor_duty = duty;
    motor_running = (motor_duty > 0.0f);
    if (motor_running) saved_duty = motor_duty;
    set_turntable_duty(motor_duty);
}

static void sample_delay_ms(uint32_t duration_ms)
{
    uint32_t steps = duration_ms / 2;
    for (uint32_t i = 0; i < steps; i++) {
        sleep_ms(2);
        uint64_t now = to_us_since_boot(get_absolute_time());
        as5600_update_rpm(now);
    }
}

static void run_ramp_test(void)
{
    printf("\n>>> Running automated motor ramp test (0%% -> 60%% -> 0%%) <<<\n");
    for (float d = 0.0f; d <= 60.0f; d += 5.0f) {
        apply_duty(d);
        sample_delay_ms(250);
        float rpm = as5600_get_rpm();
        printf("  Ramp UP: PWM %4.1f%% | Motor RPM: %6.1f\n", d, rpm);
    }
    sample_delay_ms(1000);
    for (float d = 60.0f; d >= 0.0f; d -= 5.0f) {
        apply_duty(d);
        sample_delay_ms(250);
        float rpm = as5600_get_rpm();
        printf("  Ramp DOWN: PWM %4.1f%% | Motor RPM: %6.1f\n", d, rpm);
    }
    apply_duty(0.0f);
    printf(">>> Ramp test complete. Motor stopped. <<<\n\n");
}

int main(void)
{
    stdio_init_all();
    sleep_ms(1200); // Allow USB serial to enumerate

    printf("\n\n");
    printf("########################################################\n");
    printf("#      LIT-5V Platter Motor & AS5600 Encoder Test      #\n");
    printf("########################################################\n");
    printf("Hardware Pinout:\n");
    printf("  - Platter Motor PWM : GPIO 14 (Physical Pin 19, 40 kHz)\n");
    printf("  - AS5600 I2C0 SDA   : GPIO 12 (Physical Pin 16)\n");
    printf("  - AS5600 I2C0 SCL   : GPIO 13 (Physical Pin 17)\n");
    printf("  - Ground            : Physical Pin 18 (GND)\n");
    printf("  - Serial Debug      : USB CDC & UART0 (GPIO 0 TX, GPIO 1 RX)\n");
    printf("  - Encoder Sample    : 500 Hz (2 ms, up to 15,000 RPM unaliased)\n");
    printf("--------------------------------------------------------\n");

    // Initialize Motor PWM on GPIO 14
    init_turntable_gpio();
    apply_duty(0.0f);
    printf("[1/2] Motor PWM initialized at 40 kHz on GPIO 14 (0%% Duty).\n");

    // Initialize AS5600 Encoder
    printf("[2/2] Probing AS5600 on i2c0 (GPIO 12/13)...\n");
    bool enc_ok = as5600_init();
    if (enc_ok) {
        bool md = false, ml = false, mh = false;
        as5600_check_magnet(&md, &ml, &mh);
        printf("  -> AS5600 detected at address 0x36!\n");
        printf("  -> Magnet Detected : %s\n", md ? "YES (OK)" : "NO (Check magnet placement!)");
        printf("  -> Field Too Weak  : %s\n", ml ? "YES (Magnet too far)" : "NO");
        printf("  -> Field Too Strong: %s\n", mh ? "YES (Magnet too close)" : "NO");
    } else {
        printf("  -> AS5600 NOT DETECTED at address 0x36!\n");
        printf("     Please verify wiring: 3.3V, GND, SDA->Pin 16, SCL->Pin 17.\n");
    }

#ifdef PICO_DEFAULT_LED_PIN
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_LED_PIN, 1);
#endif

    print_help();

    uint32_t tick_count = 0;
    bool led_state = false;

    while (1) {
        // 1. High-rate 500 Hz (2 ms) encoder angle unwrap & RPM update
        uint64_t now_us = to_us_since_boot(get_absolute_time());
        float motor_rpm = as5600_update_rpm(now_us);

        // 2. Process non-blocking keyboard input and telemetry every 50 ticks (100 ms / 10 Hz)
        tick_count++;
        if (tick_count % 50 == 0) {
            int c = getchar_timeout_us(0);
            while (c != PICO_ERROR_TIMEOUT) {
                if (c == '+' || c == '=') {
                    apply_duty(motor_duty + 5.0f);
                } else if (c == '-' || c == '_') {
                    apply_duty(motor_duty - 5.0f);
                } else if (c == '}' || c == ']') {
                    apply_duty(motor_duty + 1.0f);
                } else if (c == '{' || c == '[') {
                    apply_duty(motor_duty - 1.0f);
                } else if (c >= '1' && c <= '9') {
                    apply_duty((float)(c - '0') * 10.0f);
                } else if (c == '0') {
                    apply_duty(0.0f);
                } else if (c == ' ' || c == 's' || c == 't') {
                    if (motor_running) {
                        apply_duty(0.0f);
                    } else {
                        apply_duty(saved_duty > 0.0f ? saved_duty : 30.0f);
                    }
                } else if (c == 'r' || c == 'R') {
                    run_ramp_test();
                } else if (c == '?' || c == 'h' || c == 'H') {
                    print_help();
                }
                c = getchar_timeout_us(0);
            }

            uint16_t raw_angle = as5600_get_last_angle();
            float angle_deg = ((float)raw_angle / AS5600_CPR) * 360.0f;
            float signed_rpm = as5600_get_signed_rpm();
            const char *dir_str = (motor_rpm < 1.0f) ? "---" : ((signed_rpm >= 0.0f) ? "INC" : "DEC");

            // Query magnet status flags
            bool md = false, ml = false, mh = false;
            as5600_check_magnet(&md, &ml, &mh);

            const char *mag_str = "NO SENSOR";
            if (md) {
                if (ml) mag_str = "TOO FAR";
                else if (mh) mag_str = "TOO CLOSE";
                else mag_str = "GOOD";
            } else if (enc_ok) {
                mag_str = "NO MAGNET";
            }

            // Print live telemetry line every 100 ms (10 Hz)
            printf("[MOTOR] PWM: %4.1f%% (%s) | [AS5600] Angle: %4u (%5.1f deg, %s) | Motor RPM: %6.1f | Magnet: %-9s\r",
                   motor_duty,
                   motor_running ? "RUN" : "OFF",
                   raw_angle,
                   angle_deg,
                   dir_str,
                   motor_rpm,
                   mag_str);
        }

        // Heartbeat LED toggle every 250 ticks (500 ms)
        if (tick_count % 250 == 0) {
            led_state = !led_state;
#ifdef PICO_DEFAULT_LED_PIN
            gpio_put(PICO_DEFAULT_LED_PIN, led_state);
#endif
        }

        sleep_ms(2);
    }

    return 0;
}
