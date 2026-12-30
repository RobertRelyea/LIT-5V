/**
 * Main application for LIT-5V turntable revitalization.
 * Controls tonearm positioning, tracking, and closed-loop platter speed.
 * Includes interactive serial console for live gear ratio tuning and calibration.
 *
 * RP2350 Dual-Core Architecture (Pico 2 W):
 *   Core 0: USB CDC stdio, CYW43 Wi-Fi management, lwIP raw TCP server (port 4243),
 *           and Over-The-Air firmware updater server (port 4242).
 *   Core 1: Dedicated hard real-time turntable engine: 500 Hz closed-loop PI platter motor,
 *           optical sensor sampling, and button interrupt FSM.
 *   Inter-Core Comm: Lockless Single-Producer Single-Consumer (SPSC) ring buffers.
 */

#include "pico/stdlib.h"
#include "lit5v_gpio.h"
#include "button_events.h"
#include "as5600.h"
#include "platter_control.h"
#include "turntable_fsm.h"
#include "ota_updater.h"
#include "wireless_serial.h"
#include "ha_mqtt.h"
#include <stdio.h>

#ifndef LIT5V_ALLOW_NETWORK_OTA
#define LIT5V_ALLOW_NETWORK_OTA 1
#endif
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040
#include "pico/multicore.h"
#include "pico/bootrom.h"
#endif

#define FAST_SAMPLE_MS 2  // 500 Hz encoder sampling (up to 15,000 RPM unaliased)
#define LOOP_PERIOD_MS 10 // 100 Hz control & FSM loop

static void console_printf(const char *format, ...)
{
    char buf[256];
    va_list args;
    va_start(args, format);
    int len = vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);

    if (len <= 0) return;

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040
    wireless_serial_write(buf, (size_t)len);
#else
    printf("%s", buf);
#endif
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
    console_printf("  kp <val>    : Set platter PI proportional gain (default: 0.055)\n");
    console_printf("  ki <val>    : Set platter PI integral gain (default: 0.060)\n");
    console_printf("  kph <val>   : Set platter Quartz-PLL phase gain (default: 0.0)\n");
    console_printf("  kr <val>    : Set narrowband PR harmonic canceller gain (default: 0.25)\n");
    console_printf("  fr <hz>     : Set PR canceller base frequency at 33 1/3 RPM (default: 0.49)\n");
    console_printf("  prp <deg>   : Set PR canceller phase lead in degrees (default: 30.0)\n");
    console_printf("  z           : Manually re-zero tonearm tracking sensor offset\n");
    console_printf("  s           : Toggle target speed (33 1/3 vs 45 RPM)\n");
    console_printf("  d <pct>     : Set manual open-loop duty cycle (e.g. 'd 40')\n");
    console_printf("  cl          : Resume closed-loop PI speed control\n");
    console_printf("  m           : Toggle platter motor on/off directly\n");
    console_printf("  net         : Show wireless network, IP, and Home Assistant MQTT status\n");
    console_printf("  diag        : Show live FSM state, limit switches, photodiodes, buttons & AS5600\n");
    console_printf("  ver         : Show current firmware version and build date\n");
#if LIT5V_ALLOW_NETWORK_OTA
    console_printf("  ota         : Enter Wi-Fi Over-The-Air (OTA) firmware update mode\n");
#endif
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
#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040
                platter_control_request_save_ratio();
#else
                platter_control_save_ratio();
#endif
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
                console_printf("[Wi-Fi] Status: %s | IP: %s | Port: %d\n",
                               wireless_serial_is_wifi_connected() ? "CONNECTED" : "CONNECTING...",
                               wireless_serial_get_ip(),
                               WIRELESS_SERIAL_PORT);
                console_printf("[MQTT]  Status: %s | Broker: %s | LastErr: %s\n",
                               ha_mqtt_get_status_str(),
                               ha_mqtt_get_broker(),
                               ha_mqtt_get_last_error());
            } else if (strcmp(line_buf, "diag") == 0 || strcmp(line_buf, "status") == 0) {
                bool mag_det = false, mag_weak = false, mag_strong = false;
                bool as_ok = as5600_check_magnet(&mag_det, &mag_weak, &mag_strong);
                console_printf("[Diag] State: %s | Repeat: %d | PlatterEn: %d | DC: %.1f%% | Platter: %.1f/%.1f RPM\n",
                               turntable_fsm_get_state_name(turntable_fsm_get_state()),
                               turntable_fsm_is_repeat_enabled() ? 1 : 0,
                               platter_control_is_enabled() ? 1 : 0,
                               platter_control_get_duty_cycle(),
                               platter_control_get_platter_target_rpm(),
                               platter_control_get_platter_measured_rpm());
                console_printf("[Diag] Sensors: REST=%d LEADIN=%d STOP_OPT=%d LIFT_UP=%d LIFT_DOWN=%d\n",
                               is_pos_rest_active() ? 1 : 0,
                               is_pos_leadin_active() ? 1 : 0,
                               is_pos_stop_active() ? 1 : 0,
                               is_lift_up_active() ? 1 : 0,
                               is_lift_down_active() ? 1 : 0);
                console_printf("[Diag] Buttons(deb): START=%d STOP=%d CUE=%d SPEED=%d REPEAT=%d | Raw: START=%d STOP=%d CUE=%d SPEED=%d REPEAT=%d\n",
                               is_start_button_down() ? 1 : 0,
                               is_stop_button_down() ? 1 : 0,
                               is_cue_button_down() ? 1 : 0,
                               is_speed_button_down() ? 1 : 0,
                               is_repeat_button_down() ? 1 : 0,
                               get_raw_start_button() ? 1 : 0,
                               get_raw_stop_button() ? 1 : 0,
                               get_raw_cue_button() ? 1 : 0,
                               get_raw_speed_button() ? 1 : 0,
                               get_raw_repeat_button() ? 1 : 0);
                uint16_t trk_in = get_tracking_in_adc();
                uint16_t trk_out = get_tracking_out_adc();
                int32_t trk_diff = (int32_t)trk_in - (int32_t)trk_out;
                int32_t trk_zero = turntable_fsm_get_tracking_offset();
                console_printf("[Diag] Tracking: In=%u Out=%u Diff=%ld Err=%ld Zero=%ld | AS5600: %s (angle=%u mag=%d weak=%d strong=%d)\n",
                               (unsigned)trk_in,
                               (unsigned)trk_out,
                               (long)trk_diff,
                               (long)(trk_diff - trk_zero),
                               (long)trk_zero,
                               as_ok ? "OK" : "NO_RESP",
                               (unsigned)as5600_get_last_angle(),
                               mag_det ? 1 : 0,
                               mag_weak ? 1 : 0,
                               mag_strong ? 1 : 0);
            } else if (strcmp(line_buf, "ver") == 0 || strcmp(line_buf, "version") == 0) {
#if LIT5V_ENABLE_OTA
                boot_info_t binfo;
                int part = -1;
                if (rom_get_boot_info(&binfo)) {
                    part = binfo.partition;
                }
                console_printf("[System] LIT-5V Firmware Version: %s (Partition #%d, Built: %s %s)\n",
                               LIT5V_FIRMWARE_VERSION, part, __DATE__, __TIME__);
#else
                console_printf("[System] LIT-5V Firmware Version: %s (Built: %s %s)\n",
                               LIT5V_FIRMWARE_VERSION, __DATE__, __TIME__);
#endif
            } else if (strcmp(line_buf, "ota") == 0) {
#if LIT5V_ALLOW_NETWORK_OTA
                console_printf("[OTA] Entering OTA Update Mode...\n");
                ota_request_server();
#else
                console_printf("[OTA] Remote network OTA trigger is disabled in this build.\n");
                console_printf("[OTA] Use physical STOP + REPEAT while at REST_DOWN to enter OTA mode.\n");
#endif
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
            } else if (strncmp(line_buf, "kph ", 4) == 0) {
                float kph = (float)atof(&line_buf[4]);
                platter_control_set_phase_gain(kph);
            } else if (strncmp(line_buf, "kr ", 3) == 0) {
                float kr = (float)atof(&line_buf[3]);
                platter_control_set_resonant_gain(kr);
            } else if (strncmp(line_buf, "fr ", 3) == 0) {
                float fr = (float)atof(&line_buf[3]);
                platter_control_set_resonant_freq(fr);
            } else if (strncmp(line_buf, "prp ", 4) == 0) {
                float prp = (float)atof(&line_buf[4]);
                platter_control_set_resonant_phase(prp);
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
    } else if (c >= 0x20 && c <= 0x7E && buf_pos < sizeof(line_buf) - 1) {
        line_buf[buf_pos++] = (char)c;
    }
}

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040

static volatile bool core1_stop_requested = false;
static volatile bool core1_stopped = false;
static volatile int  core0_save_result = 0; // 0=idle, 1=ok, -1=err

static void publish_ha_snapshot(void)
{
    ha_telemetry_snapshot_t snap;
    snap.state           = turntable_fsm_get_state();
    snap.target_speed    = platter_control_get_speed();
    snap.repeat_enabled  = turntable_fsm_is_repeat_enabled();
    snap.platter_enabled = platter_control_is_enabled();
    snap.platter_rpm     = platter_control_get_platter_measured_rpm();
    snap.reduction_ratio = platter_control_get_reduction_ratio();
    snprintf(snap.fault_reason, sizeof(snap.fault_reason), "%s",
             turntable_fsm_get_last_fault_reason());
    ha_mqtt_update_snapshot(&snap);
}

static void dispatch_ha_command(const ha_cmd_t *cmd)
{
    switch (cmd->type) {
    case HA_CMD_BTN_START:
        turntable_fsm_virtual_start();
        break;
    case HA_CMD_BTN_STOP:
        turntable_fsm_virtual_stop();
        break;
    case HA_CMD_BTN_CUE:
        turntable_fsm_handle_event(EVT_BTN_CUE_PRESS);
        break;
    case HA_CMD_BTN_SPEED:
        turntable_fsm_handle_event(EVT_SPEED_TOGGLE);
        break;
    case HA_CMD_BTN_REPEAT:
        turntable_fsm_toggle_repeat();
        break;
    case HA_CMD_PANIC_STOP:
        turntable_fsm_panic_stop();
        break;
    case HA_CMD_SET_SPEED:
        platter_control_set_speed((tt_speed_t)cmd->arg_int);
        break;
    case HA_CMD_SET_REPEAT:
        turntable_fsm_set_repeat_enabled(cmd->arg_int != 0);
        break;
    case HA_CMD_SET_RATIO:
        platter_control_set_reduction_ratio(cmd->arg_float);
        break;
    case HA_CMD_SAVE_RATIO:
        platter_control_request_save_ratio();
        break;
    default:
        break;
    }
}

/**
 * Core 1: Dedicated Real-Time Turntable Engine
 * Runs completely isolated from Wi-Fi interrupts and USB CDC polling.
 */
static void core1_turntable_main(void)
{
    // Enable lockout victim so Core 0 can safely lock out Core 1 during flash operations
    multicore_lockout_victim_init();

    // Initialize hardware abstraction layer (including optical LEDs)
    init_all_gpio();

    // Initialize interrupt-driven button handling on Core 1
    button_events_init();

    // Initialize closed-loop platter speed control (default: 33 1/3 RPM)
    platter_control_init();

    // Initialize finite state machine
    turntable_fsm_init();

    // Seed initial Home Assistant telemetry snapshot
    publish_ha_snapshot();

    print_help();
    console_printf("System initialized. Ready for playback.\n\n");

    uint32_t control_timer_ms = 0;
    uint32_t telemetry_timer_ms = 0;
    uint32_t ha_snap_timer_ms = 0;
    turntable_state_t last_ha_state = turntable_fsm_get_state();
    absolute_time_t next_wake = get_absolute_time();

    while (1) {
        if (core1_stop_requested) {
            set_turntable_dc(0);
            set_strobe_led_enabled(false);
            set_tonearm_transport_dc(0, true);
            set_tonearm_lift_dc(0, true);
            irq_set_enabled(IO_IRQ_BANK0, false);
            __dmb();
            core1_stopped = true;
            while (1) {
                tight_loop_contents();
            }
        }

        // 0. High-rate 500 Hz (2 ms) encoder unwrap + closed-loop platter PI tick + debounced buttons
        platter_control_tick(FAST_SAMPLE_MS);
        button_events_poll(FAST_SAMPLE_MS);

        control_timer_ms += FAST_SAMPLE_MS;
        if (control_timer_ms >= LOOP_PERIOD_MS) {
            control_timer_ms = 0;

            // 1. Process non-blocking live serial tuning commands (drains from SPSC rx_ring)
            int c = wireless_serial_getchar();
            while (c != -1) {
                handle_serial_char(c);
                c = wireless_serial_getchar();
            }

            if (core0_save_result != 0) {
                int res = core0_save_result;
                core0_save_result = 0;
                if (res > 0) {
                    console_printf("[FLASH] Saved reduction ratio %.4f:1 to persistent flash (Motor Target @ 33 1/3: %.1f RPM)\n",
                                   platter_control_get_reduction_ratio(),
                                   33.3333f * platter_control_get_reduction_ratio());
                } else {
                    console_printf("[FLASH] ERROR: Failed to verify saved reduction ratio in flash!\n");
                }
            }

            // 2. Drain all pending button, sensor, and Home Assistant MQTT commands
            tt_event_t event;
            while (button_events_pop(&event)) {
                turntable_fsm_handle_event(event);
            }

            ha_cmd_t ha_cmd;
            bool ha_cmd_handled = false;
            while (ha_mqtt_pop_command(&ha_cmd)) {
                dispatch_ha_command(&ha_cmd);
                ha_cmd_handled = true;
            }

            // 3. Step the non-blocking state machine
            turntable_fsm_tick(LOOP_PERIOD_MS);

            // 3b. Refresh lockless Home Assistant telemetry snapshot (50 ms or on change)
            ha_snap_timer_ms += LOOP_PERIOD_MS;
            turntable_state_t cur_ha_state = turntable_fsm_get_state();
            if (ha_cmd_handled || cur_ha_state != last_ha_state || ha_snap_timer_ms >= 50) {
                ha_snap_timer_ms = 0;
                last_ha_state = cur_ha_state;
                publish_ha_snapshot();
            }

            // 4. Periodic telemetry reporting (every 500 ms)
            telemetry_timer_ms += LOOP_PERIOD_MS;
            if (telemetry_timer_ms >= 500) {
                telemetry_timer_ms = 0;

                turntable_state_t st = turntable_fsm_get_state();
                if (st == FSM_STATE_PLAYING || st == FSM_STATE_CUED_UP || platter_control_is_enabled()) {
                    uint16_t trk_in = get_tracking_in_adc();
                    uint16_t trk_out = get_tracking_out_adc();
                    int32_t trk_zero = turntable_fsm_get_tracking_offset();
                    int32_t trk_err = ((int32_t)trk_in - (int32_t)trk_out) - trk_zero;
                    console_printf("[Status] %-13s | Platter: %4.1f/%4.1f RPM | Motor: %5.1f/%5.1f RPM | Ratio: %5.2f | DC: %4.1f%% | Ph:%+5.1fd | TrkErr: %ld (In:%u Out:%u Zero:%ld)\n",
                                   turntable_fsm_get_state_name(st),
                                   platter_control_get_platter_target_rpm(),
                                   platter_control_get_platter_measured_rpm(),
                                   platter_control_get_motor_target_rpm(),
                                   platter_control_get_motor_measured_rpm(),
                                   platter_control_get_reduction_ratio(),
                                   platter_control_get_duty_cycle(),
                                   platter_control_get_phase_error_deg(),
                                   (long)trk_err,
                                   (unsigned)trk_in,
                                   (unsigned)trk_out,
                                   (long)trk_zero);
                }
            }
        }

        next_wake = delayed_by_us(next_wake, FAST_SAMPLE_MS * 1000);
        sleep_until(next_wake);
    }
}

#endif // LIT5V_ENABLE_OTA && !PICO_RP2040

int main()
{
    stdio_init_all();
    sleep_ms(500); // Allow USB serial to connect

    printf("\n=========================================\n");
    printf("  Mitsubishi LT-5V Turntable Controller  \n");
    printf("  Firmware Version: %s                   \n", LIT5V_FIRMWARE_VERSION);
    printf("=========================================\n");

    // Confirm boot image to RP2350 bootrom if booted via A/B OTA update
    ota_confirm_boot_image();

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040
    // 0. Initialize inter-core SPSC rings & HA IPC before launching Core 1
    wireless_serial_init_rings();
    ha_mqtt_init_ipc();

    // 1. Launch Core 1: dedicated hard real-time turntable engine & 500 Hz motor loop
    multicore_launch_core1(core1_turntable_main);

    // 2. Initialize Wi-Fi, Wireless CLI, and Home Assistant MQTT on Core 0 (Pico SDK requirement)
    wireless_serial_init();
    ha_mqtt_init();

    // 3. Core 0 Main Loop: Wi-Fi management, lwIP network polling, MQTT, USB CDC & wireless serial
    while (1) {
        wireless_serial_poll();
        ha_mqtt_poll();

        if (platter_control_consume_save_request()) {
            bool ok = platter_control_save_ratio();
            core0_save_result = ok ? 1 : -1;
        }

        if (ota_is_requested()) {
            printf("[OTA] Entering OTA Update Mode. Stopping Core 1 and motors...\n");
            ha_mqtt_disconnect();

            // Cooperatively park Core 1 so it holds no SDK spinlocks before reset
            core1_stopped = false;
            __dmb();
            core1_stop_requested = true;
            for (uint32_t waited = 0; waited < 250 && !core1_stopped; waited++) {
                wireless_serial_poll();
                sleep_ms(1);
            }

            multicore_reset_core1();
            core1_stop_requested = false;
            core1_stopped = false;

            set_turntable_dc(0);
            set_tonearm_transport_dc(0, true);
            set_tonearm_lift_dc(0, true);

            ota_run_server();

            // If OTA aborted, relaunch Core 1 and resume MQTT
            multicore_launch_core1(core1_turntable_main);
            ha_mqtt_resume();
        }

        sleep_ms(2);
    }

#else // Non-OTA / Single-Core Build (RP2040 / RP2350 non-W)
    init_all_gpio();
    button_events_init();
    platter_control_init();
    turntable_fsm_init();
    print_help();
    printf("System initialized. Ready for playback.\n\n");

    uint32_t control_timer_ms = 0;
    uint32_t telemetry_timer_ms = 0;
    absolute_time_t next_wake = get_absolute_time();

    while (1) {
        platter_control_tick(FAST_SAMPLE_MS);
        button_events_poll(FAST_SAMPLE_MS);

        control_timer_ms += FAST_SAMPLE_MS;
        if (control_timer_ms >= LOOP_PERIOD_MS) {
            control_timer_ms = 0;

            int c = getchar_timeout_us(0);
            while (c != PICO_ERROR_TIMEOUT) {
                handle_serial_char(c);
                c = getchar_timeout_us(0);
            }

            tt_event_t event;
            while (button_events_pop(&event)) {
                turntable_fsm_handle_event(event);
            }

            turntable_fsm_tick(LOOP_PERIOD_MS);

            telemetry_timer_ms += LOOP_PERIOD_MS;
            if (telemetry_timer_ms >= 500) {
                telemetry_timer_ms = 0;

                turntable_state_t st = turntable_fsm_get_state();
                if (st == FSM_STATE_PLAYING || st == FSM_STATE_CUED_UP || platter_control_is_enabled()) {
                    uint16_t trk_in = get_tracking_in_adc();
                    uint16_t trk_out = get_tracking_out_adc();
                    int32_t trk_zero = turntable_fsm_get_tracking_offset();
                    int32_t trk_err = ((int32_t)trk_in - (int32_t)trk_out) - trk_zero;
                    console_printf("[Status] %-13s | Platter: %4.1f/%4.1f RPM | Motor: %5.1f/%5.1f RPM | Ratio: %5.2f | DC: %4.1f%% | Ph:%+5.1fd | TrkErr: %ld (In:%u Out:%u Zero:%ld)\n",
                                   turntable_fsm_get_state_name(st),
                                   platter_control_get_platter_target_rpm(),
                                   platter_control_get_platter_measured_rpm(),
                                   platter_control_get_motor_target_rpm(),
                                   platter_control_get_motor_measured_rpm(),
                                   platter_control_get_reduction_ratio(),
                                   platter_control_get_duty_cycle(),
                                   platter_control_get_phase_error_deg(),
                                   (long)trk_err,
                                   (unsigned)trk_in,
                                   (unsigned)trk_out,
                                   (long)trk_zero);
                }
            }
        }

        next_wake = delayed_by_us(next_wake, FAST_SAMPLE_MS * 1000);
        sleep_until(next_wake);
    }
#endif

    return 0;
}
