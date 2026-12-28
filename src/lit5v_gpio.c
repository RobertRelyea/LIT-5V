#include "lit5v_gpio.h"
#include "hardware/clocks.h"

// Cached PWM wraps for efficient duty updates without reconfiguring timers
static uint32_t platter_pwm_wrap = 0;
static uint platter_slice_num = 0;
static uint platter_channel = 0;

static uint32_t strobe_pwm_wrap = 0;
static uint strobe_slice_num = 0;
static uint strobe_channel = 0;

static uint32_t transport_pwm_wrap = 0;
static uint transport_fwd_slice = 0;
static uint transport_fwd_chan = 0;
static uint transport_rev_slice = 0;
static uint transport_rev_chan = 0;

static uint32_t lift_pwm_wrap = 0;
static uint lift_fwd_slice = 0;
static uint lift_fwd_chan = 0;
static uint lift_rev_slice = 0;
static uint lift_rev_chan = 0;

uint32_t pwm_set_freq_duty(uint slice_num, uint chan, uint32_t f, int d)
{
    uint32_t clock = clock_get_hz(clk_sys);
    uint64_t div16 = ((uint64_t)clock + (uint64_t)f * 4096ULL - 1ULL) / ((uint64_t)f * 4096ULL);
    if (div16 < 16)
        div16 = 16;
    if (div16 > 4095)
        div16 = 4095;
    uint32_t wrap = (uint32_t)(((uint64_t)clock * 16ULL) / (div16 * (uint64_t)f)) - 1u;
    pwm_set_clkdiv_int_frac(slice_num, (uint8_t)(div16 / 16), (uint8_t)(div16 & 0xF));
    pwm_set_wrap(slice_num, wrap);
    if (d < 0) d = 0;
    if (d > 100) d = 100;
    pwm_set_chan_level(slice_num, chan, wrap * (uint32_t)d / 100u);
    return wrap;
}

void set_strobe_led_enabled(bool enabled)
{
    if (strobe_pwm_wrap == 0) {
        return;
    }
    uint32_t level = enabled ? (strobe_pwm_wrap * STROBE_PWM_DUTY_PCT / 100u) : 0u;
    pwm_set_chan_level(strobe_slice_num, strobe_channel, level);
}

void set_motor_pwm(uint32_t duty_cycle, bool direction, uint fwd_pin, uint rev_pin)
{
    if (duty_cycle > 100) duty_cycle = 100;

    uint forward_slice_num = pwm_gpio_to_slice_num(fwd_pin);
    uint forward_channel = pwm_gpio_to_channel(fwd_pin);

    uint reverse_slice_num = pwm_gpio_to_slice_num(rev_pin);
    uint reverse_channel = pwm_gpio_to_channel(rev_pin);

    uint32_t fwd_dc = direction ? duty_cycle : 0;
    uint32_t rev_dc = direction ? 0 : duty_cycle;

    pwm_set_freq_duty(forward_slice_num, forward_channel, MOTOR_PWM_FREQ_HZ, fwd_dc);
    pwm_set_freq_duty(reverse_slice_num, reverse_channel, MOTOR_PWM_FREQ_HZ, rev_dc);
}

void set_tonearm_transport_dc(uint32_t duty_cycle, bool direction)
{
    set_motor_pwm(duty_cycle, direction, TRANS_FWD_PIN, TRANS_REV_PIN);
}

void set_tonearm_lift_dc(uint32_t duty_cycle, bool direction)
{
    set_motor_pwm(duty_cycle, direction, LIFT_FWD_PIN, LIFT_REV_PIN);
}

void set_turntable_dc(uint32_t duty_cycle)
{
    set_turntable_duty((float)duty_cycle);
}

void set_turntable_duty(float duty_pct)
{
    if (duty_pct < 0.0f) duty_pct = 0.0f;
    if (duty_pct > 100.0f) duty_pct = 100.0f;

    if (platter_pwm_wrap == 0) {
        platter_pwm_wrap = pwm_set_freq_duty(platter_slice_num, platter_channel, PLATTER_PWM_FREQ_HZ, 0);
    }

    uint32_t level = (uint32_t)((float)platter_pwm_wrap * (duty_pct / 100.0f) + 0.5f);
    if (level > platter_pwm_wrap) level = platter_pwm_wrap;
    pwm_set_chan_level(platter_slice_num, platter_channel, level);
}

void init_turntable_gpio(void)
{
    gpio_set_function(TT_FWD_PIN, GPIO_FUNC_PWM);
    platter_slice_num = pwm_gpio_to_slice_num(TT_FWD_PIN);
    platter_channel = pwm_gpio_to_channel(TT_FWD_PIN);

    // 40 kHz ultrasonic PWM
    platter_pwm_wrap = pwm_set_freq_duty(platter_slice_num, platter_channel, PLATTER_PWM_FREQ_HZ, 0);
    pwm_set_enabled(platter_slice_num, true);
}

void init_tonearm_tracking_gpio(void)
{
    adc_init();

    adc_gpio_init(TRACK_IN_PIN);
    gpio_pull_down(TRACK_IN_PIN);

    adc_gpio_init(TRACK_OUT_PIN);
    gpio_pull_down(TRACK_OUT_PIN);
}

uint16_t get_tracking_in_adc(void)
{
    adc_select_input(TRACK_IN_ADC);
    return adc_read();
}

uint16_t get_tracking_out_adc(void)
{
    adc_select_input(TRACK_OUT_ADC);
    return adc_read();
}

int32_t get_tracking_error(void)
{
    int32_t track_in_val = (int32_t)get_tracking_in_adc();
    int32_t track_out_val = (int32_t)get_tracking_out_adc();

    return track_in_val - track_out_val;
}

void init_tonearm_lift_gpio(void)
{
    // Lift motor PWM pins (H-Bridge on GPIO 21 & 22)
    gpio_set_function(LIFT_FWD_PIN, GPIO_FUNC_PWM);
    gpio_set_function(LIFT_REV_PIN, GPIO_FUNC_PWM);

    lift_fwd_slice = pwm_gpio_to_slice_num(LIFT_FWD_PIN);
    lift_fwd_chan = pwm_gpio_to_channel(LIFT_FWD_PIN);
    lift_rev_slice = pwm_gpio_to_slice_num(LIFT_REV_PIN);
    lift_rev_chan = pwm_gpio_to_channel(LIFT_REV_PIN);

    lift_pwm_wrap = pwm_set_freq_duty(lift_fwd_slice, lift_fwd_chan, MOTOR_PWM_FREQ_HZ, 0);
    pwm_set_freq_duty(lift_rev_slice, lift_rev_chan, MOTOR_PWM_FREQ_HZ, 0);

    pwm_set_enabled(lift_fwd_slice, true);
    pwm_set_enabled(lift_rev_slice, true);

    // Limit switches (Protoboard: Pulled UP, Active LOW)
    gpio_init(LIFT_UP_PIN);
    gpio_set_dir(LIFT_UP_PIN, GPIO_IN);
    gpio_pull_up(LIFT_UP_PIN);
    gpio_set_slew_rate(LIFT_UP_PIN, GPIO_SLEW_RATE_SLOW);

    gpio_init(LIFT_DOWN_PIN);
    gpio_set_dir(LIFT_DOWN_PIN, GPIO_IN);
    gpio_pull_up(LIFT_DOWN_PIN);
    gpio_set_slew_rate(LIFT_DOWN_PIN, GPIO_SLEW_RATE_SLOW);
}

void init_tonearm_transport_gpio(void)
{
    // Transport motor PWM pins (H-Bridge on GPIO 19 & 20)
    gpio_set_function(TRANS_FWD_PIN, GPIO_FUNC_PWM);
    gpio_set_function(TRANS_REV_PIN, GPIO_FUNC_PWM);

    transport_fwd_slice = pwm_gpio_to_slice_num(TRANS_FWD_PIN);
    transport_fwd_chan = pwm_gpio_to_channel(TRANS_FWD_PIN);
    transport_rev_slice = pwm_gpio_to_slice_num(TRANS_REV_PIN);
    transport_rev_chan = pwm_gpio_to_channel(TRANS_REV_PIN);

    transport_pwm_wrap = pwm_set_freq_duty(transport_fwd_slice, transport_fwd_chan, MOTOR_PWM_FREQ_HZ, 0);
    pwm_set_freq_duty(transport_rev_slice, transport_rev_chan, MOTOR_PWM_FREQ_HZ, 0);

    pwm_set_enabled(transport_fwd_slice, true);
    pwm_set_enabled(transport_rev_slice, true);

    // Rest position switch (Protoboard: Pulled UP, Active LOW on GPIO 16)
    gpio_init(POS_REST_PIN);
    gpio_set_dir(POS_REST_PIN, GPIO_IN);
    gpio_pull_up(POS_REST_PIN);

    // Stop photodiode (Protoboard: Active HIGH on GPIO 6; keep IE=0 between reads for RP2350-E9)
    gpio_init(POS_STOP_PIN);
    gpio_set_dir(POS_STOP_PIN, GPIO_IN);
    gpio_disable_pulls(POS_STOP_PIN);
    gpio_set_input_enabled(POS_STOP_PIN, false);

    // Lead-in photodiode (Protoboard: Active HIGH on GPIO 4; keep IE=0 between reads for RP2350-E9)
    gpio_init(POS_LEADIN_PIN);
    gpio_set_dir(POS_LEADIN_PIN, GPIO_IN);
    gpio_disable_pulls(POS_LEADIN_PIN);
    gpio_set_input_enabled(POS_LEADIN_PIN, false);
}

void init_led_gpio(void)
{
    // Power optical sensor illuminator LEDs
    gpio_init(LED_LEADIN_PIN);
    gpio_set_dir(LED_LEADIN_PIN, GPIO_OUT);
    gpio_put(LED_LEADIN_PIN, 1);

    gpio_init(LED_SINGLE_PIN);
    gpio_set_dir(LED_SINGLE_PIN, GPIO_OUT);
    gpio_put(LED_SINGLE_PIN, 0);

    gpio_init(LED_END_PIN);
    gpio_set_dir(LED_END_PIN, GPIO_OUT);
    gpio_put(LED_END_PIN, 1);

    // Platter speed strobe illuminator LED (120 Hz PWM @ 10% duty; starts OFF until platter spins)
    gpio_init(LED_TT_PIN);
    gpio_set_function(LED_TT_PIN, GPIO_FUNC_PWM);
    strobe_slice_num = pwm_gpio_to_slice_num(LED_TT_PIN);
    strobe_channel = pwm_gpio_to_channel(LED_TT_PIN);
    strobe_pwm_wrap = pwm_set_freq_duty(strobe_slice_num, strobe_channel, STROBE_PWM_FREQ_HZ, 0);
    pwm_set_enabled(strobe_slice_num, true);
}

bool is_pos_rest_active(void)
{
    return !gpio_get(POS_REST_PIN); // Active LOW on protoboard
}

bool is_pos_leadin_active(void)
{
    gpio_set_input_enabled(POS_LEADIN_PIN, true);
    busy_wait_us(2);
    bool val = gpio_get(POS_LEADIN_PIN);
    gpio_set_input_enabled(POS_LEADIN_PIN, false);
    return val; // Active HIGH
}

bool is_pos_stop_active(void)
{
    gpio_set_input_enabled(POS_STOP_PIN, true);
    busy_wait_us(2);
    bool val = gpio_get(POS_STOP_PIN);
    gpio_set_input_enabled(POS_STOP_PIN, false);
    return val; // Active HIGH
}

bool is_lift_up_active(void)
{
    return !gpio_get(LIFT_UP_PIN); // Active LOW on protoboard
}

bool is_lift_down_active(void)
{
    return !gpio_get(LIFT_DOWN_PIN); // Active LOW on protoboard
}

void init_all_gpio(void)
{
    init_led_gpio();
    init_turntable_gpio();
    init_tonearm_lift_gpio();
    init_tonearm_transport_gpio();
    init_tonearm_tracking_gpio();
}
