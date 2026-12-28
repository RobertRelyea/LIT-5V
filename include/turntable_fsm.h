#ifndef TURNTABLE_FSM_H
#define TURNTABLE_FSM_H

#include "pico/stdlib.h"
#include "button_events.h"
#include <stdbool.h>

typedef enum {
    FSM_STATE_REST_DOWN = 0,   // Tonearm resting down on post, platter off
    FSM_STATE_REST_UP,         // Tonearm resting up directly above the post
    FSM_STATE_STARTING,        // Spinning up platter and raising tonearm
    FSM_STATE_LIFT_RAISING,    // Tonearm lift motor raising UP (timed)
    FSM_STATE_LIFT_LOWERING,   // Tonearm lift motor lowering DOWN (timed)
    FSM_STATE_SEEK_LEADIN,     // Transport driving forward to lead-in groove
    FSM_STATE_PLAYING,         // Needle down, tracking & speed control active
    FSM_STATE_CUED_UP,         // Needle raised over record (pause / manual cue)
    FSM_STATE_RETURNING_LIFT,  // Auto-return phase 1: raise arm
    FSM_STATE_RETURNING_MOVE,  // Auto-return phase 2: transport back to rest post
    FSM_STATE_RETURNING_LOWER, // Auto-return phase 3: lower arm onto rest post
    FSM_STATE_REPEAT_SEEK,     // Repeat return to lead-in position
    FSM_STATE_FAULT            // Safety stop: all motors killed due to timeout
} turntable_state_t;

/**
 * Initialize state machine and safely position tonearm.
 */
void turntable_fsm_init(void);

/**
 * Dispatch an asynchronous event to the state machine.
 */
void turntable_fsm_handle_event(tt_event_t event);

/**
 * Periodic tick for the state machine (called at 100 Hz / 10 ms).
 */
void turntable_fsm_tick(uint32_t dt_ms);

/**
 * Query current state of the machine.
 */
turntable_state_t turntable_fsm_get_state(void);

/**
 * Get human-readable name of current state.
 */
const char* turntable_fsm_get_state_name(turntable_state_t state);

#define DEFAULT_LEADIN_BIAS_MS 200 // Extra inward travel time (ms) after lead-in sensor triggers
#define VIRTUAL_JOG_PULSE_MS   300 // Duration (ms) of a single virtual Start/Stop jog pulse in CUED_UP

/**
 * Query or explicitly set repeat toggle status.
 */
bool turntable_fsm_is_repeat_enabled(void);
void turntable_fsm_set_repeat_enabled(bool enabled);
void turntable_fsm_toggle_repeat(void);

/**
 * Virtual hardware button helpers (match physical panel behavior including
 * timed inward/outward jog pulses when pressed in FSM_STATE_CUED_UP).
 */
void turntable_fsm_virtual_start(void);
void turntable_fsm_virtual_stop(void);

/**
 * Unconditional safe full stop from any state (including CUED_UP):
 * halts transport, raises arm if needed, returns to rest post, stops platter,
 * and lowers arm onto rest.
 */
void turntable_fsm_panic_stop(void);

/**
 * Get the last fault reason string ("None" when not in fault).
 */
const char* turntable_fsm_get_last_fault_reason(void);

/**
 * Set or get the post-lead-in inward travel bias time in milliseconds.
 */
void turntable_fsm_set_leadin_bias_ms(uint32_t bias_ms);
uint32_t turntable_fsm_get_leadin_bias_ms(void);

/**
 * Sample and store the current photodiode tracking reading as the zero reference.
 */
void turntable_fsm_zero_tracking(void);

/**
 * Get the auto-zeroed tracking offset and the current zero-compensated tracking error.
 */
int32_t turntable_fsm_get_tracking_offset(void);
int32_t turntable_fsm_get_centered_tracking_error(void);

#endif // TURNTABLE_FSM_H
