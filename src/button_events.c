#include "button_events.h"
#include "lit5v_gpio.h"
#include "pico/util/queue.h"

#define DEBOUNCE_TIME_US 30000 // 30 ms debounce threshold

static queue_t event_queue;
static uint64_t last_edge_time_us[32] = {0};

static void gpio_irq_handler(uint gpio, uint32_t events)
{
    uint64_t now = to_us_since_boot(get_absolute_time());

    // Debounce check for each pin
    if ((now - last_edge_time_us[gpio]) < DEBOUNCE_TIME_US) {
        return;
    }
    last_edge_time_us[gpio] = now;

    tt_event_t evt = EVT_NONE;

    switch (gpio) {
    case CTRL_SPEED_PIN:
        if (events & GPIO_IRQ_EDGE_RISE) {
            evt = EVT_SPEED_TOGGLE;
        }
        break;

    case CTRL_CUE_PIN:
        if (events & GPIO_IRQ_EDGE_RISE) {
            evt = EVT_BTN_CUE_PRESS;
        }
        break;

    case CTRL_START_PIN:
        if (events & GPIO_IRQ_EDGE_RISE) {
            evt = EVT_BTN_START_PRESS;
        } else if (events & GPIO_IRQ_EDGE_FALL) {
            evt = EVT_BTN_START_RELEASE;
        }
        break;

    case CTRL_STOP_PIN:
        if (events & GPIO_IRQ_EDGE_RISE) {
            evt = EVT_BTN_STOP_PRESS;
        } else if (events & GPIO_IRQ_EDGE_FALL) {
            evt = EVT_BTN_STOP_RELEASE;
        }
        break;

    case CTRL_REPEAT_PIN:
        if (events & GPIO_IRQ_EDGE_RISE) {
            evt = EVT_BTN_REPEAT_PRESS;
        }
        break;

    case POS_REST_PIN:
        // Protoboard: Active LOW on GPIO 16 (falling edge = switch pressed)
        if (events & GPIO_IRQ_EDGE_FALL) {
            evt = EVT_SENSOR_REST_ASSERTED;
        }
        break;

    case POS_LEADIN_PIN:
        // Protoboard: Active HIGH on GPIO 4 (rising edge = light detected)
        if (events & GPIO_IRQ_EDGE_RISE) {
            evt = EVT_SENSOR_LEADIN_ASSERTED;
        }
        break;

    case POS_STOP_PIN:
        // Protoboard: Active HIGH on GPIO 6 (rising edge = light detected)
        if (events & GPIO_IRQ_EDGE_RISE) {
            evt = EVT_SENSOR_STOP_ASSERTED;
        }
        break;

    case LIFT_UP_PIN:
        // Protoboard: Active LOW on GPIO 17 (falling edge = switch pressed)
        if (events & GPIO_IRQ_EDGE_FALL) {
            evt = EVT_SENSOR_LIFT_UP_ASSERTED;
        }
        break;

    case LIFT_DOWN_PIN:
        // Protoboard: Active LOW on GPIO 18 (falling edge = switch pressed)
        if (events & GPIO_IRQ_EDGE_FALL) {
            evt = EVT_SENSOR_LIFT_DOWN_ASSERTED;
        }
        break;

    default:
        break;
    }

    if (evt != EVT_NONE) {
        queue_try_add(&event_queue, &evt);
    }
}

void button_events_init(void)
{
    queue_init(&event_queue, sizeof(tt_event_t), 32);

    // Initialize button pins with pull-downs (Protoboard: pins 7, 8, 9, 10, 11)
    const uint button_pins[] = {
        CTRL_SPEED_PIN,
        CTRL_REPEAT_PIN,
        CTRL_START_PIN,
        CTRL_CUE_PIN,
        CTRL_STOP_PIN
    };
    for (size_t i = 0; i < sizeof(button_pins) / sizeof(button_pins[0]); i++) {
        uint pin = button_pins[i];
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_down(pin);
    }

    // Set unified GPIO interrupt callback on RP2040
    gpio_set_irq_callback(&gpio_irq_handler);

    // Enable interrupts for button pins
    gpio_set_irq_enabled(CTRL_SPEED_PIN, GPIO_IRQ_EDGE_RISE, true);
    gpio_set_irq_enabled(CTRL_CUE_PIN, GPIO_IRQ_EDGE_RISE, true);
    gpio_set_irq_enabled(CTRL_START_PIN, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true);
    gpio_set_irq_enabled(CTRL_STOP_PIN, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true);
    gpio_set_irq_enabled(CTRL_REPEAT_PIN, GPIO_IRQ_EDGE_RISE, true);

    // Enable interrupts for sensor edges (Protoboard active edges)
    gpio_set_irq_enabled(POS_REST_PIN, GPIO_IRQ_EDGE_FALL, true);
    gpio_set_irq_enabled(POS_LEADIN_PIN, GPIO_IRQ_EDGE_RISE, true);
    gpio_set_irq_enabled(POS_STOP_PIN, GPIO_IRQ_EDGE_RISE, true);
    gpio_set_irq_enabled(LIFT_UP_PIN, GPIO_IRQ_EDGE_FALL, true);
    gpio_set_irq_enabled(LIFT_DOWN_PIN, GPIO_IRQ_EDGE_FALL, true);

    irq_set_enabled(IO_IRQ_BANK0, true);
}

bool button_events_pop(tt_event_t *event)
{
    return queue_try_remove(&event_queue, event);
}

bool button_events_push(tt_event_t event)
{
    return queue_try_add(&event_queue, &event);
}

bool is_speed_button_down(void)
{
    return gpio_get(CTRL_SPEED_PIN);
}

bool is_start_button_down(void)
{
    return gpio_get(CTRL_START_PIN);
}

bool is_stop_button_down(void)
{
    return gpio_get(CTRL_STOP_PIN);
}

bool is_cue_button_down(void)
{
    return gpio_get(CTRL_CUE_PIN);
}

bool is_repeat_button_down(void)
{
    return gpio_get(CTRL_REPEAT_PIN);
}
