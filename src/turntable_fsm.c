#include "turntable_fsm.h"
#include "lit5v_gpio.h"
#include "platter_control.h"
#include "ota_updater.h"
#include "wireless_serial.h"
#include <stdio.h>

#define TIMEOUT_LIFT_MS      12000 // Max allowed time for tonearm lift motor (lowering takes ~5.5s at 65%)
#define TIMEOUT_SEEK_MS      15000 // Max allowed time for tonearm transport seek
#define TIMEOUT_RETURN_MS    15000 // Max allowed time for tonearm transport return
#define LEADIN_DEBOUNCE_MS   40    // Require lead-in photodiode HIGH for 40 ms continuously
#define STOP_OPT_DEBOUNCE_MS 40    // Require end-of-record photodiode HIGH for 40 ms continuously

static turntable_state_t current_state = FSM_STATE_REST_DOWN;
static turntable_state_t next_state_after_raise = FSM_STATE_REST_UP;
static turntable_state_t next_state_after_lower = FSM_STATE_REST_DOWN;

static uint32_t state_time_ms = 0;
static bool repeat_enabled = false;
static uint32_t leadin_bias_ms = DEFAULT_LEADIN_BIAS_MS;
static uint32_t leadin_bias_elapsed_ms = 0;
static uint32_t leadin_high_ms = 0;
static uint32_t leadin_low_ms = 0;
static uint32_t stop_opt_high_ms = 0;
static bool leadin_sensor_latched = false;
static bool leadin_while_rest_logged = false;
static bool cued_saw_leadin = false;
static uint32_t virtual_jog_in_ms = 0;
static uint32_t virtual_jog_out_ms = 0;
static int32_t tracking_zero_offset = 0;
static bool tracking_zeroed_this_drop = false;
static char last_fault_reason[48] = "None";

static const char* state_names[] = {
    "REST_DOWN",
    "REST_UP",
    "STARTING",
    "LIFT_RAISING",
    "LIFT_LOWERING",
    "SEEK_LEADIN",
    "PLAYING",
    "CUED_UP",
    "RETURNING_LIFT",
    "RETURNING_MOVE",
    "RETURNING_LOWER",
    "REPEAT_SEEK",
    "FAULT"
};

const char* turntable_fsm_get_state_name(turntable_state_t state)
{
    if ((size_t)state < sizeof(state_names) / sizeof(state_names[0])) {
        return state_names[state];
    }
    return "UNKNOWN";
}

static const char* button_event_name(tt_event_t event)
{
    switch (event) {
    case EVT_BTN_START_PRESS:   return "START_PRESS";
    case EVT_BTN_START_RELEASE: return "START_RELEASE";
    case EVT_BTN_STOP_PRESS:    return "STOP_PRESS";
    case EVT_BTN_STOP_RELEASE:  return "STOP_RELEASE";
    case EVT_BTN_CUE_PRESS:     return "CUE_PRESS";
    case EVT_BTN_REPEAT_PRESS:  return "REPEAT_PRESS";
    case EVT_SPEED_TOGGLE:      return "SPEED_TOGGLE";
    default:                    return NULL;
    }
}

static void transition_to(turntable_state_t new_state)
{
    wireless_serial_printf("[FSM] %s -> %s\n", turntable_fsm_get_state_name(current_state),
                                               turntable_fsm_get_state_name(new_state));
    if (current_state == FSM_STATE_FAULT && new_state != FSM_STATE_FAULT) {
        snprintf(last_fault_reason, sizeof(last_fault_reason), "None");
    }
    current_state = new_state;
    state_time_ms = 0;
    leadin_bias_elapsed_ms = 0;
    leadin_high_ms = 0;
    leadin_low_ms = 0;
    stop_opt_high_ms = 0;
    leadin_sensor_latched = false;
    leadin_while_rest_logged = false;
    cued_saw_leadin = false;
    virtual_jog_in_ms = 0;
    virtual_jog_out_ms = 0;
    tracking_zeroed_this_drop = false;
}

void turntable_fsm_zero_tracking(void)
{
    int32_t sum = 0;
    for (int i = 0; i < 16; i++) {
        sum += get_tracking_error();
    }
    tracking_zero_offset = sum / 16;
    wireless_serial_printf("[FSM] Auto-zeroed tracking sensor offset: %ld\n", (long)tracking_zero_offset);
}

int32_t turntable_fsm_get_tracking_offset(void)
{
    return tracking_zero_offset;
}

int32_t turntable_fsm_get_centered_tracking_error(void)
{
    return get_tracking_error() - tracking_zero_offset;
}

static void trigger_fault(const char* reason)
{
    snprintf(last_fault_reason, sizeof(last_fault_reason), "%s", reason ? reason : "Unknown fault");
    wireless_serial_printf("[FSM ERROR] %s! Entering FAULT safe shutdown.\n", last_fault_reason);
    set_tonearm_transport_dc(0, true);
    set_tonearm_lift_dc(0, true);
    platter_control_enable(false);
    transition_to(FSM_STATE_FAULT);
}

static void start_lift_raising(turntable_state_t destination)
{
    next_state_after_raise = destination;
    set_tonearm_lift_dc(80, true);
    transition_to(FSM_STATE_LIFT_RAISING);
}

static void start_lift_lowering(turntable_state_t destination)
{
    next_state_after_lower = destination;
    set_tonearm_lift_dc(65, false);
    transition_to(FSM_STATE_LIFT_LOWERING);
}

void turntable_fsm_init(void)
{
    current_state = FSM_STATE_REST_DOWN;
    state_time_ms = 0;
    repeat_enabled = false;

    // Ensure all motors are off initially
    set_tonearm_transport_dc(0, true);
    set_tonearm_lift_dc(0, true);
    platter_control_enable(false);

    // Initial tracking sensor zero reference
    turntable_fsm_zero_tracking();

    // Check physical sensors at startup
    if (!is_pos_rest_active()) {
        wireless_serial_printf("[FSM] Tonearm not on rest post at startup. Initiating safe return...\n");
        start_lift_raising(FSM_STATE_RETURNING_MOVE);
    } else {
        wireless_serial_printf("[FSM] Initialized at REST_DOWN.\n");
    }
}

void turntable_fsm_handle_event(tt_event_t event)
{
    if (event == EVT_NONE) return;

    const char *btn_name = button_event_name(event);
    if (btn_name) {
        wireless_serial_printf("[FSM] Button: %s (state=%s)\n",
                               btn_name, turntable_fsm_get_state_name(current_state));
    }

    // Global events applicable across states
    if (event == EVT_BTN_REPEAT_PRESS) {
        if (current_state == FSM_STATE_REST_DOWN && is_stop_button_down()) {
            wireless_serial_printf("[FSM] STOP + REPEAT combo detected in REST_DOWN -> Requesting OTA Mode...\n");
            ota_request_server();
            return;
        }
        repeat_enabled = !repeat_enabled;
        wireless_serial_printf("[FSM] Repeat: %s\n", repeat_enabled ? "ENABLED" : "DISABLED");
        return;
    }

    if (event == EVT_SPEED_TOGGLE) {
        platter_control_toggle_speed();
        return;
    }

    switch (current_state) {
    case FSM_STATE_REST_DOWN:
        if (event == EVT_BTN_START_PRESS) {
            platter_control_enable(true);
            start_lift_raising(FSM_STATE_SEEK_LEADIN);
        } else if (event == EVT_BTN_CUE_PRESS) {
            start_lift_raising(FSM_STATE_REST_UP);
        }
        break;

    case FSM_STATE_REST_UP:
        if (event == EVT_BTN_START_PRESS) {
            platter_control_enable(true);
            set_tonearm_transport_dc(80, true);
            transition_to(FSM_STATE_SEEK_LEADIN);
        } else if (event == EVT_BTN_CUE_PRESS || event == EVT_BTN_STOP_PRESS) {
            start_lift_lowering(FSM_STATE_REST_DOWN);
        }
        break;

    case FSM_STATE_PLAYING:
        if (event == EVT_BTN_STOP_PRESS) {
            set_tonearm_transport_dc(0, true);
            start_lift_raising(FSM_STATE_RETURNING_MOVE);
        } else if (event == EVT_BTN_CUE_PRESS) {
            set_tonearm_transport_dc(0, true);
            start_lift_raising(FSM_STATE_CUED_UP);
        }
        break;

    case FSM_STATE_CUED_UP:
        if (event == EVT_BTN_CUE_PRESS) {
            set_tonearm_transport_dc(0, true);
            start_lift_lowering(FSM_STATE_PLAYING);
        }
        // START and STOP while cued up are handled as hold-to-jog in turntable_fsm_tick()
        break;

    case FSM_STATE_SEEK_LEADIN:
    case FSM_STATE_REPEAT_SEEK:
        if (event == EVT_BTN_STOP_PRESS) {
            set_tonearm_transport_dc(80, false);
            transition_to(FSM_STATE_RETURNING_MOVE);
        }
        break;

    case FSM_STATE_FAULT:
        if (event == EVT_BTN_STOP_PRESS) {
            wireless_serial_printf("[FSM] Clearing fault, returning to safe rest.\n");
            start_lift_raising(FSM_STATE_RETURNING_MOVE);
        }
        break;

    default:
        break;
    }
}

void turntable_fsm_tick(uint32_t dt_ms)
{
    state_time_ms += dt_ms;

    switch (current_state) {
    case FSM_STATE_LIFT_RAISING:
        if (is_lift_up_active()) {
            set_tonearm_lift_dc(0, true);
            wireless_serial_printf("[FSM] Lift UP reached in %lu ms\n", (unsigned long)state_time_ms);
            if (next_state_after_raise == FSM_STATE_SEEK_LEADIN) {
                set_tonearm_transport_dc(80, true);
            } else if (next_state_after_raise == FSM_STATE_RETURNING_MOVE) {
                set_tonearm_transport_dc(80, false);
            }
            transition_to(next_state_after_raise);
        } else if (state_time_ms > TIMEOUT_LIFT_MS) {
            trigger_fault("Lift raising timeout");
        }
        break;

    case FSM_STATE_LIFT_LOWERING:
        // Auto-zero tracking sensor 250 ms after carriage stops, while stylus is still aloft
        if (next_state_after_lower == FSM_STATE_PLAYING &&
            !tracking_zeroed_this_drop &&
            state_time_ms >= 250) {
            turntable_fsm_zero_tracking();
            tracking_zeroed_this_drop = true;
        }
        if (is_lift_down_active()) {
            set_tonearm_lift_dc(0, true);
            wireless_serial_printf("[FSM] Lift DOWN reached in %lu ms\n", (unsigned long)state_time_ms);
            transition_to(next_state_after_lower);
        } else if (state_time_ms > TIMEOUT_LIFT_MS) {
            trigger_fault("Lift lowering timeout");
        }
        break;

    case FSM_STATE_SEEK_LEADIN:
        if (!leadin_sensor_latched) {
            if (is_pos_rest_active()) {
                // Ignore lead-in sensor until carriage has physically left the rest post
                leadin_high_ms = 0;
                if (is_pos_leadin_active() && !leadin_while_rest_logged) {
                    wireless_serial_printf("[FSM] Ignoring LEADIN=1 while still on REST post\n");
                    leadin_while_rest_logged = true;
                }
            } else if (is_pos_leadin_active()) {
                leadin_high_ms += dt_ms;
                if (leadin_high_ms >= LEADIN_DEBOUNCE_MS) {
                    leadin_sensor_latched = true;
                    leadin_bias_elapsed_ms = 0;
                    wireless_serial_printf("[FSM] Lead-in sensor detected after %lu ms\n",
                                           (unsigned long)state_time_ms);
                }
            } else {
                leadin_high_ms = 0;
            }
        }
        if (leadin_sensor_latched) {
            if (leadin_bias_elapsed_ms >= leadin_bias_ms) {
                set_tonearm_transport_dc(0, true);
                start_lift_lowering(FSM_STATE_PLAYING);
            } else {
                leadin_bias_elapsed_ms += dt_ms;
            }
        } else if (state_time_ms > TIMEOUT_SEEK_MS) {
            trigger_fault("Lead-in seek timeout");
        }
        break;

    case FSM_STATE_PLAYING:
        // Check for end of record (debounced to reject motor EMI glitches)
        if (is_pos_stop_active()) {
            stop_opt_high_ms += dt_ms;
            if (stop_opt_high_ms >= STOP_OPT_DEBOUNCE_MS) {
                set_tonearm_transport_dc(0, true);
                if (repeat_enabled) {
                    wireless_serial_printf("[FSM] End of record. Repeat active -> Returning to leadin.\n");
                    start_lift_raising(FSM_STATE_REPEAT_SEEK);
                } else {
                    wireless_serial_printf("[FSM] End of record. Auto-returning tonearm...\n");
                    start_lift_raising(FSM_STATE_RETURNING_MOVE);
                }
                break;
            }
        } else {
            stop_opt_high_ms = 0;
        }

        // Closed-loop tonearm tracking relative to auto-zeroed center
        {
            int32_t centered_error = turntable_fsm_get_centered_tracking_error();
            int32_t scaled_error = centered_error / 40;

            if (scaled_error > 1) {
                set_tonearm_transport_dc((uint32_t)(scaled_error + 30), true);
            } else if (scaled_error < -1) {
                set_tonearm_transport_dc((uint32_t)(-scaled_error + 30), false);
            } else {
                set_tonearm_transport_dc(0, true); // Deadband within +-79 ADC counts
            }
        }
        break;

    case FSM_STATE_CUED_UP:
        // Manual jog while paused over record (physical hold OR virtual timed pulse):
        //   START -> jog inward up to inner end-of-record limit
        //   STOP  -> jog outward; once passing outward past the LP lead-in sensor
        //            (or reaching REST), automatically finish returning to rest
        {
        bool jog_in  = is_start_button_down() || (virtual_jog_in_ms > 0);
        bool jog_out = is_stop_button_down()  || (virtual_jog_out_ms > 0);

        if (virtual_jog_in_ms > 0) {
            virtual_jog_in_ms = (virtual_jog_in_ms > dt_ms) ? (virtual_jog_in_ms - dt_ms) : 0;
        }
        if (virtual_jog_out_ms > 0) {
            virtual_jog_out_ms = (virtual_jog_out_ms > dt_ms) ? (virtual_jog_out_ms - dt_ms) : 0;
        }

        if (jog_in) {
            cued_saw_leadin = false;
            leadin_high_ms = 0;
            leadin_low_ms = 0;
            if (is_pos_stop_active()) {
                stop_opt_high_ms += dt_ms;
            } else {
                stop_opt_high_ms = 0;
            }
            if (stop_opt_high_ms < STOP_OPT_DEBOUNCE_MS) {
                set_tonearm_transport_dc(60, true);  // Jog forward (inward)
            } else {
                set_tonearm_transport_dc(0, true);   // Reached inner record limit
            }
        } else if (jog_out) {
            stop_opt_high_ms = 0;
            if (is_pos_rest_active()) {
                wireless_serial_printf("[FSM] Reached rest post while jogging outward -> returning.\n");
                set_tonearm_transport_dc(0, true);
                transition_to(FSM_STATE_RETURNING_MOVE);
                break;
            }
            if (!cued_saw_leadin) {
                if (is_pos_leadin_active()) {
                    leadin_high_ms += dt_ms;
                    if (leadin_high_ms >= LEADIN_DEBOUNCE_MS) {
                        cued_saw_leadin = true;
                        leadin_low_ms = 0;
                        wireless_serial_printf("[FSM] Outward jog reached LP lead-in zone.\n");
                    }
                } else {
                    leadin_high_ms = 0;
                }
                set_tonearm_transport_dc(60, false); // Jog backward (outward)
            } else {
                if (!is_pos_leadin_active()) {
                    leadin_low_ms += dt_ms;
                    if (leadin_low_ms >= LEADIN_DEBOUNCE_MS) {
                        wireless_serial_printf("[FSM] Passed LP start limit while jogging outward -> returning to rest.\n");
                        set_tonearm_transport_dc(80, false);
                        transition_to(FSM_STATE_RETURNING_MOVE);
                        break;
                    }
                } else {
                    leadin_low_ms = 0;
                }
                set_tonearm_transport_dc(60, false); // Continue jogging outward across LP edge
            }
        } else {
            set_tonearm_transport_dc(0, true);   // Stopped
            stop_opt_high_ms = 0;
            leadin_low_ms = 0;
            // Latch if currently stationary inside the LP lead-in zone
            if (!cued_saw_leadin && is_pos_leadin_active()) {
                leadin_high_ms += dt_ms;
                if (leadin_high_ms >= LEADIN_DEBOUNCE_MS) {
                    cued_saw_leadin = true;
                }
            } else if (!is_pos_leadin_active()) {
                leadin_high_ms = 0;
            }
        }
        }
        break;

    case FSM_STATE_RETURNING_MOVE:
        if (is_pos_rest_active()) {
            set_tonearm_transport_dc(0, true);
            platter_control_enable(false);
            wireless_serial_printf("[FSM] Rest post reached in %lu ms -> lowering.\n",
                                   (unsigned long)state_time_ms);
            start_lift_lowering(FSM_STATE_REST_DOWN);
        } else if (state_time_ms > TIMEOUT_RETURN_MS) {
            trigger_fault("Return transport timeout");
        }
        break;

    case FSM_STATE_REPEAT_SEEK:
        // Move backward until we reach or pass lead-in (debounced)
        if (is_pos_leadin_active()) {
            leadin_high_ms += dt_ms;
            if (leadin_high_ms >= LEADIN_DEBOUNCE_MS) {
                set_tonearm_transport_dc(0, true);
                start_lift_lowering(FSM_STATE_PLAYING);
                break;
            }
        } else {
            leadin_high_ms = 0;
        }
        set_tonearm_transport_dc(80, false);
        if (state_time_ms > TIMEOUT_RETURN_MS) {
            trigger_fault("Repeat seek timeout");
        }
        break;

    default:
        break;
    }
}

turntable_state_t turntable_fsm_get_state(void)
{
    return current_state;
}

bool turntable_fsm_is_repeat_enabled(void)
{
    return repeat_enabled;
}

void turntable_fsm_set_repeat_enabled(bool enabled)
{
    if (repeat_enabled != enabled) {
        repeat_enabled = enabled;
        wireless_serial_printf("[FSM] Repeat: %s\n", repeat_enabled ? "ENABLED" : "DISABLED");
    }
}

void turntable_fsm_toggle_repeat(void)
{
    turntable_fsm_set_repeat_enabled(!repeat_enabled);
}

void turntable_fsm_virtual_start(void)
{
    if (current_state == FSM_STATE_CUED_UP) {
        virtual_jog_out_ms = 0;
        virtual_jog_in_ms = VIRTUAL_JOG_PULSE_MS;
        wireless_serial_printf("[FSM] Virtual START jog inward (%u ms)\n",
                               (unsigned)VIRTUAL_JOG_PULSE_MS);
    } else {
        turntable_fsm_handle_event(EVT_BTN_START_PRESS);
    }
}

void turntable_fsm_virtual_stop(void)
{
    if (current_state == FSM_STATE_CUED_UP) {
        virtual_jog_in_ms = 0;
        virtual_jog_out_ms = VIRTUAL_JOG_PULSE_MS;
        wireless_serial_printf("[FSM] Virtual STOP jog outward (%u ms)\n",
                               (unsigned)VIRTUAL_JOG_PULSE_MS);
    } else {
        turntable_fsm_handle_event(EVT_BTN_STOP_PRESS);
    }
}

void turntable_fsm_panic_stop(void)
{
    wireless_serial_printf("[FSM] Panic Stop requested (state=%s)\n",
                           turntable_fsm_get_state_name(current_state));
    virtual_jog_in_ms = 0;
    virtual_jog_out_ms = 0;

    switch (current_state) {
    case FSM_STATE_REST_DOWN:
        set_tonearm_transport_dc(0, true);
        set_tonearm_lift_dc(0, true);
        platter_control_enable(false);
        break;

    case FSM_STATE_REST_UP:
        set_tonearm_transport_dc(0, true);
        platter_control_enable(false);
        start_lift_lowering(FSM_STATE_REST_DOWN);
        break;

    case FSM_STATE_RETURNING_LIFT:
    case FSM_STATE_RETURNING_MOVE:
    case FSM_STATE_RETURNING_LOWER:
        break;

    case FSM_STATE_LIFT_RAISING:
        set_tonearm_transport_dc(0, true);
        next_state_after_raise = FSM_STATE_RETURNING_MOVE;
        break;

    case FSM_STATE_LIFT_LOWERING:
        if (next_state_after_lower == FSM_STATE_REST_DOWN && is_pos_rest_active()) {
            platter_control_enable(false);
            break;
        }
        set_tonearm_transport_dc(0, true);
        start_lift_raising(FSM_STATE_RETURNING_MOVE);
        break;

    case FSM_STATE_CUED_UP:
    case FSM_STATE_SEEK_LEADIN:
    case FSM_STATE_REPEAT_SEEK:
        set_tonearm_transport_dc(0, true);
        if (is_lift_up_active()) {
            set_tonearm_transport_dc(80, false);
            transition_to(FSM_STATE_RETURNING_MOVE);
        } else {
            start_lift_raising(FSM_STATE_RETURNING_MOVE);
        }
        break;

    case FSM_STATE_PLAYING:
    case FSM_STATE_STARTING:
    case FSM_STATE_FAULT:
    default:
        set_tonearm_transport_dc(0, true);
        start_lift_raising(FSM_STATE_RETURNING_MOVE);
        break;
    }
}

const char* turntable_fsm_get_last_fault_reason(void)
{
    return last_fault_reason;
}

void turntable_fsm_set_leadin_bias_ms(uint32_t bias_ms)
{
    if (bias_ms > 3000) bias_ms = 3000;
    leadin_bias_ms = bias_ms;
    wireless_serial_printf("[FSM] Lead-in inward bias set to: %lu ms\n", (unsigned long)leadin_bias_ms);
}

uint32_t turntable_fsm_get_leadin_bias_ms(void)
{
    return leadin_bias_ms;
}
