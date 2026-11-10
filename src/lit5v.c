/**
 * Main application for LIT-5V turntable revitalization.
 * Controls tonearm positioning, tracking, and closed-loop platter speed.
 * Includes interactive serial console for live gear ratio tuning and calibration.
 */

#include "pico/stdlib.h"
#include "lit5v_gpio.h"
#include "button_events.h"
#include "as5600.h"
#include "platter_control.h"
#include "turntable_fsm.h"
#include "ota_updater.h"
#include "wireless_serial.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define FAST_SAMPLE_MS 2  // 500 Hz encoder sampling (up to 15,000 RPM unaliased)
#define LOOP_PERIOD_MS 10 // 100 Hz control & FSM loop

static void console_printf(const char *format, ...)
{
    char buf[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);

    printf("%s", buf);
    wireless_serial_write_str(buf);
}

static void print_help(void)
{
    console_printf("\n--- LIT-5V Live Tuning Commands ---\n");
    console_printf("  + / -       : Nudge reduction ratio by +/- 0.1\n");
    console_printf("  } / {       : Nudge reduction ratio by +/- 0.01\n");
    console_printf("  r <value>   : Set reduction ratio directly (e.g. 'r 41.16')\n");
    console_printf("  cal <rpm>   : Calibrate ratio using observed platter RPM (e.g. 'cal 31.8')\n");
    console_printf("  save        : Save current reduction ratio to persistent flash\n");
    console_printf("  b <ms>      : Set lead-in inward bias time in ms (default: 200)\n");
    console_printf("  kp <val>    : Set platter PI proportional gain (default: 0.015)\n");
    console_printf("  ki <val>    : Set platter PI integral gain (default: 0.012)\n");
    console_printf("  z           : Manually re-zero tonearm tracking sensor offset\n");
    console_printf("  s           : Toggle target speed (33 1/3 vs 45 RPM)\n");
    console_printf("  d <pct>     : Set manual open-loop duty cycle (e.g. 'd 40')\n");
    console_printf("  cl          : Resume closed-loop PI speed control\n");
    console_printf("  m           : Toggle platter motor on/off directly\n");
    console_printf("  net         : Show wireless network status and IP address\n");
    console_printf("  ota         : Enter Wi-Fi Over-The-Air (OTA) firmware update mode\n");
    console_printf("  ? or help   : Show this help menu\n");
    console_printf("------------------------------------\n\n");
}

static void handle_serial_char(int c)
{
    static char line_buf[64];
    static size_t buf_pos = 0;

    if (c == '\r' || c == '\n') {
        if (buf_pos > 0) {
            line_buf[buf_pos] = '\0';

            // Process line command
            if (strcmp(line_buf, "help") == 0 || strcmp(line_buf, "?") == 0) {
                print_help();
            } else if (strcmp(line_buf, "save") == 0) {
                platter_control_save_ratio();
                console_printf("[Flash] Configuration saved to persistent flash.\n");
            } else if (strcmp(line_buf, "z") == 0) {
                turntable_fsm_zero_tracking();
                console_printf("[FSM] Tonearm tracking zero recalibrated.\n");
            } else if (strcmp(line_buf, "s") == 0) {
                platter_control_toggle_speed();
            } else if (strcmp(line_buf, "m") == 0) {
                platter_control_enable(!platter_control_is_enabled());
            } else if (strcmp(line_buf, "cl") == 0) {
                platter_control_set_closed_loop(true);
                console_printf("[Platter] Closed-loop PI speed control resumed.\n");
            } else if (strcmp(line_buf, "net") == 0) {
                console_printf("[Wi-Fi] Status: %s | IP: %s | Port: %d (Core 1)\n",
                               wireless_serial_is_wifi_connected() ? "CONNECTED" : "CONNECTING...",
                               wireless_serial_get_ip(),
                               WIRELESS_SERIAL_PORT);
            } else if (strcmp(line_buf, "ota") == 0) {
                console_printf("[OTA] Stopping wireless serial and entering OTA Mode...\n");
                wireless_serial_stop();
                ota_run_server();
            } else if (strncmp(line_buf, "r ", 2) == 0) {
                float r = (float)atof(&line_buf[2]);
                if (r > 0.1f) platter_control_set_reduction_ratio(r);
            } else if (strncmp(line_buf, "cal ", 4) == 0) {
                float observed = (float)atof(&line_buf[4]);
                platter_control_calibrate_ratio(observed);
            } else if (strncmp(line_buf, "d ", 2) == 0) {
                float d = (float)atof(&line_buf[2]);
                platter_control_set_manual_duty(d);
            } else if (strncmp(line_buf, "b ", 2) == 0) {
                int b = atoi(&line_buf[2]);
                if (b >= 0) turntable_fsm_set_leadin_bias_ms((uint32_t)b);
            } else if (strncmp(line_buf, "kp ", 3) == 0) {
                float kp = (float)atof(&line_buf[3]);
                platter_control_set_pi_gains(kp, -1.0f);
            } else if (strncmp(line_buf, "ki ", 3) == 0) {
                float ki = (float)atof(&line_buf[3]);
                platter_control_set_pi_gains(-1.0f, ki);
            } else {
                console_printf("Unknown command: '%s'. Type '?' for help.\n", line_buf);
            }
            buf_pos = 0;
        }
    } else if (buf_pos == 0 && (c == '+' || c == '-' || c == '}' || c == '{')) {
        // Immediate single-key nudges
        float cur_r = platter_control_get_reduction_ratio();
        if (c == '+') cur_r += 0.10f;
        else if (c == '-') cur_r -= 0.10f;
        else if (c == '}') cur_r += 0.01f;
        else if (c == '{') cur_r -= 0.01f;
        platter_control_set_reduction_ratio(cur_r);
        console_printf("[Platter] Ratio: %.4f:1 (Motor: %.1f RPM)\n",
                       cur_r, platter_control_get_motor_target_rpm());
    } else if (buf_pos == 0 && (c == '?' || c == 'h')) {
        print_help();
    } else if (c == 0x08 || c == 0x7F) { // Backspace
        if (buf_pos > 0) buf_pos--;
    } else if (buf_pos < sizeof(line_buf) - 1) {
        line_buf[buf_pos++] = (char)c;
    }
}

static void process_serial_input(void)
{
    // 1. Drain characters from Wireless Serial (Core 1)
    int wc = wireless_serial_getchar();
    while (wc != -1) {
        handle_serial_char(wc);
        wc = wireless_serial_getchar();
    }

    // 2. Drain characters from USB CDC (Core 0)
    int c = getchar_timeout_us(0);
    while (c != PICO_ERROR_TIMEOUT) {
        handle_serial_char(c);
        c = getchar_timeout_us(0);
    }
}

int main()
{
    stdio_init_all();
    sleep_ms(1000); // Allow USB serial to connect

    printf("\n=========================================\n");
    printf("  Mitsubishi LT-5V Turntable Controller  \n");
    printf("=========================================\n");

    // Confirm boot image to RP2350 bootrom if booted via A/B OTA update
    ota_confirm_boot_image();

    // Initialize hardware abstraction layer (including optical LEDs)
    init_all_gpio();

    // Initialize interrupt-driven button handling
    button_events_init();

    // Initialize closed-loop platter speed control (default: 33 1/3 RPM)
    platter_control_init();

    // Initialize finite state machine
    turntable_fsm_init();

    // Initialize wireless serial bridge on Core 1 (Pico 2 W)
    if (wireless_serial_init()) {
        printf("Wireless serial bridge launched on Core 1 (port %d)\n", WIRELESS_SERIAL_PORT);
    }

    print_help();
    printf("System initialized. Ready for playback.\n\n");

    uint32_t control_timer_ms = 0;
    uint32_t telemetry_timer_ms = 0;
    absolute_time_t next_wake = get_absolute_time();

    while (1) {
        // 0. High-rate 500 Hz (2 ms) encoder unwrap + closed-loop platter PI tick
        platter_control_tick(FAST_SAMPLE_MS);

        control_timer_ms += FAST_SAMPLE_MS;
        if (control_timer_ms >= LOOP_PERIOD_MS) {
            control_timer_ms = 0;

            // 1. Process non-blocking live serial tuning commands
            process_serial_input();

            // 2. Drain all pending button & sensor interrupt events
            tt_event_t event;
            while (button_events_pop(&event)) {
                turntable_fsm_handle_event(event);
            }

            // 3. Step the non-blocking state machine
            turntable_fsm_tick(LOOP_PERIOD_MS);

            // 4. Periodic telemetry reporting (every 500 ms)
            telemetry_timer_ms += LOOP_PERIOD_MS;
            if (telemetry_timer_ms >= 500) {
                telemetry_timer_ms = 0;

                turntable_state_t st = turntable_fsm_get_state();
                if (st == FSM_STATE_PLAYING || st == FSM_STATE_CUED_UP || platter_control_is_enabled()) {
                    console_printf("[Status] %-13s | Platter: %4.1f/%4.1f RPM | Motor: %5.1f/%5.1f RPM | Ratio: %5.2f | DC: %4.1f%% | TrkErr: %ld (Zero: %ld)\n",
                                   turntable_fsm_get_state_name(st),
                                   platter_control_get_platter_target_rpm(),
                                   platter_control_get_platter_measured_rpm(),
                                   platter_control_get_motor_target_rpm(),
                                   platter_control_get_motor_measured_rpm(),
                                   platter_control_get_reduction_ratio(),
                                   platter_control_get_duty_cycle(),
                                   (long)turntable_fsm_get_centered_tracking_error(),
                                   (long)turntable_fsm_get_tracking_offset());
                }
            }
        }

        next_wake = delayed_by_us(next_wake, FAST_SAMPLE_MS * 1000);
        sleep_until(next_wake);
    }

    return 0;
}
