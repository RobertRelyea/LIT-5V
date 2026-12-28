#ifndef BUTTON_EVENTS_H
#define BUTTON_EVENTS_H

#include "pico/stdlib.h"
#include <stdbool.h>

typedef enum {
    EVT_NONE = 0,
    EVT_BTN_START_PRESS,
    EVT_BTN_START_RELEASE,
    EVT_BTN_STOP_PRESS,
    EVT_BTN_STOP_RELEASE,
    EVT_BTN_CUE_PRESS,
    EVT_BTN_REPEAT_PRESS,
    EVT_SPEED_TOGGLE,
    EVT_SENSOR_REST_ASSERTED,
    EVT_SENSOR_LEADIN_ASSERTED,
    EVT_SENSOR_STOP_ASSERTED,
    EVT_SENSOR_LIFT_UP_ASSERTED,
    EVT_SENSOR_LIFT_DOWN_ASSERTED
} tt_event_t;

/**
 * Initialize button GPIOs, debounce state, and thread-safe event queue.
 */
void button_events_init(void);

/**
 * Poll all control buttons with level-qualified debouncing.
 * Call periodically (e.g., at 500 Hz / 2 ms) from the control loop.
 */
void button_events_poll(uint32_t dt_ms);

/**
 * Non-blocking pop of the next queued event.
 * Returns true if an event was popped, false if queue is empty.
 */
bool button_events_pop(tt_event_t *event);

/**
 * Manually post an event into the queue (e.g. for software or CLI testing).
 */
bool button_events_push(tt_event_t event);

/**
 * State queries for held buttons (useful for manual jogging in cued mode)
 */
bool is_speed_button_down(void);
bool is_start_button_down(void);
bool is_stop_button_down(void);
bool is_cue_button_down(void);
bool is_repeat_button_down(void);

/**
 * Latest raw sampled button levels (sampled safely with RP2350-E9 IE-gating).
 */
bool get_raw_speed_button(void);
bool get_raw_start_button(void);
bool get_raw_stop_button(void);
bool get_raw_cue_button(void);
bool get_raw_repeat_button(void);

#endif // BUTTON_EVENTS_H
