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
 * Initialize GPIO edge interrupts, debounce timers, and thread-safe event queue.
 */
void button_events_init(void);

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

#endif // BUTTON_EVENTS_H
