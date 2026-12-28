#include "button_events.h"
#include "lit5v_gpio.h"
#include "pico/util/queue.h"

// Symmetric saturating integrator debouncer sampled at 500 Hz (2 ms):
// 15 counts * 2 ms = 30 ms to press (0 -> 15) and 30 ms to release (15 -> 0).
//
// RP2350-E9 Erratum Workaround:
// On RP2350 A2 silicon, keeping pad input enabled (IE=1) with only the weak
// internal pull-down causes ~120 uA pad leakage that latches a released
// button pin permanently HIGH (~2.1V) after its first press.
// Keeping IE=0 between polls eliminates the leakage so the internal pull-down
// discharges released buttons cleanly to 0V; we briefly enable IE=1 only for
// ~2 us while sampling each pin.
#define BTN_INTEGRATOR_MAX 15

typedef enum {
    BTN_IDX_SPEED = 0,
    BTN_IDX_REPEAT,
    BTN_IDX_START,
    BTN_IDX_CUE,
    BTN_IDX_STOP,
    BTN_COUNT
} btn_idx_t;

typedef struct {
    uint       pin;
    tt_event_t press_evt;
    tt_event_t release_evt;
    bool       stable_state;
    bool       last_raw;
    uint8_t    integrator;
} debounced_btn_t;

static queue_t event_queue;

static debounced_btn_t buttons[BTN_COUNT] = {
    [BTN_IDX_SPEED]  = { CTRL_SPEED_PIN,  EVT_SPEED_TOGGLE,     EVT_NONE,              false, false, 0 },
    [BTN_IDX_REPEAT] = { CTRL_REPEAT_PIN, EVT_BTN_REPEAT_PRESS, EVT_NONE,              false, false, 0 },
    [BTN_IDX_START]  = { CTRL_START_PIN,  EVT_BTN_START_PRESS,  EVT_BTN_START_RELEASE, false, false, 0 },
    [BTN_IDX_CUE]    = { CTRL_CUE_PIN,    EVT_BTN_CUE_PRESS,    EVT_NONE,              false, false, 0 },
    [BTN_IDX_STOP]   = { CTRL_STOP_PIN,   EVT_BTN_STOP_PRESS,   EVT_BTN_STOP_RELEASE,  false, false, 0 },
};

static inline bool sample_pin_e9_safe(uint pin)
{
    gpio_set_input_enabled(pin, true);
    busy_wait_us(2);
    bool val = gpio_get(pin);
    gpio_set_input_enabled(pin, false);
    return val;
}

void button_events_init(void)
{
    queue_init(&event_queue, sizeof(tt_event_t), 32);

    // Initialize button pins with internal pull-downs and IE=0 (RP2350-E9 safe)
    for (size_t i = 0; i < BTN_COUNT; i++) {
        uint pin = buttons[i].pin;
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_down(pin);
        gpio_set_input_enabled(pin, false);
    }

    // Allow internal pull-downs to discharge any residual charge with IE=0
    busy_wait_us(500);

    for (size_t i = 0; i < BTN_COUNT; i++) {
        bool raw = sample_pin_e9_safe(buttons[i].pin);
        buttons[i].last_raw = raw;
        buttons[i].stable_state = raw;
        buttons[i].integrator = raw ? BTN_INTEGRATOR_MAX : 0;
    }
}

void button_events_poll(uint32_t dt_ms)
{
    (void)dt_ms;
    for (size_t i = 0; i < BTN_COUNT; i++) {
        debounced_btn_t *btn = &buttons[i];
        bool raw = sample_pin_e9_safe(btn->pin);
        btn->last_raw = raw;

        if (raw) {
            if (btn->integrator < BTN_INTEGRATOR_MAX) {
                btn->integrator++;
            }
        } else {
            if (btn->integrator > 0) {
                btn->integrator--;
            }
        }

        if (!btn->stable_state && btn->integrator >= BTN_INTEGRATOR_MAX) {
            btn->stable_state = true;
            if (btn->press_evt != EVT_NONE) {
                queue_try_add(&event_queue, &btn->press_evt);
            }
        } else if (btn->stable_state && btn->integrator == 0) {
            btn->stable_state = false;
            if (btn->release_evt != EVT_NONE) {
                queue_try_add(&event_queue, &btn->release_evt);
            }
        }
    }
}

bool button_events_pop(tt_event_t *event)
{
    return queue_try_remove(&event_queue, event);
}

bool button_events_push(tt_event_t event)
{
    return queue_try_add(&event_queue, &event);
}

bool is_speed_button_down(void)  { return buttons[BTN_IDX_SPEED].stable_state; }
bool is_start_button_down(void)  { return buttons[BTN_IDX_START].stable_state; }
bool is_stop_button_down(void)   { return buttons[BTN_IDX_STOP].stable_state; }
bool is_cue_button_down(void)    { return buttons[BTN_IDX_CUE].stable_state; }
bool is_repeat_button_down(void) { return buttons[BTN_IDX_REPEAT].stable_state; }

bool get_raw_speed_button(void)  { return buttons[BTN_IDX_SPEED].last_raw; }
bool get_raw_start_button(void)  { return buttons[BTN_IDX_START].last_raw; }
bool get_raw_stop_button(void)   { return buttons[BTN_IDX_STOP].last_raw; }
bool get_raw_cue_button(void)    { return buttons[BTN_IDX_CUE].last_raw; }
bool get_raw_repeat_button(void) { return buttons[BTN_IDX_REPEAT].last_raw; }
