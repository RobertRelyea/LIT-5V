#ifndef LIT5V_GPIO_H
#define LIT5V_GPIO_H

/**
 * Header defines and GPIO convenience functions for LIT-5V (Protoboard Configuration).
 */

#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/pwm.h"
#include "hardware/adc.h"
#include "hardware/i2c.h"

//// Inputs
// Tonearm Positioning
#define POS_REST_PIN    16   // Microswitch: pulled up, active LOW
#define POS_LEADIN_PIN  4    // Photodiode: disable pulls, active HIGH
#define POS_STOP_PIN    6    // Photodiode: disable pulls, active HIGH

// Tonearm Tracking Photodiodes
#define TRACK_IN_PIN    27   // ADC Channel 1
#define TRACK_OUT_PIN   28   // ADC Channel 2
#define TRACK_IN_ADC    1
#define TRACK_OUT_ADC   2

// Tonearm Lift Position Switches
#define LIFT_UP_PIN     17   // Microswitch: pulled up, active LOW
#define LIFT_DOWN_PIN   18   // Microswitch: pulled up, active LOW

//// Outputs
// Tonearm Transport Motor (H-Bridge)
#define TRANS_FWD_PIN   19
#define TRANS_REV_PIN   20

// Tonearm Lift Motor (H-Bridge)
#define LIFT_FWD_PIN    21
#define LIFT_REV_PIN    22

// Turntable Platter Drive Motor
#define TT_FWD_PIN      14   // PWM output to platter motor (PWM Slice 7, Channel A)

//// Buttons
#define CTRL_SPEED_PIN  7    // Speed button (33 1/3 vs 45 RPM)
#define CTRL_REPEAT_PIN 8    // Repeat button
#define CTRL_START_PIN  9    // Start button
#define CTRL_CUE_PIN    10   // Cue/Lift button
#define CTRL_STOP_PIN   11   // Stop button

//// LEDs / Optical Illuminators
#define LED_LEADIN_PIN  2    // LP lead-in IR illuminator LED (Active HIGH)
#define LED_SINGLE_PIN  3    // 7" single IR illuminator LED (Active HIGH)
#define LED_END_PIN     5    // End-of-record IR illuminator LED (Active HIGH)
#define LED_TT_PIN      26   // Platter strobe illuminator LED (PWM 120Hz 10%, active while spinning)

//// AS5600 Magnetic Encoder (I2C)
// Configured on i2c0: GPIO 12 (SDA, pin 16) and GPIO 13 (SCL, pin 17)
// Adjacent to GND on pin 18 and Platter Motor PWM on GPIO 14 (pin 19)
#define AS5600_I2C_INST     i2c0
#define AS5600_SDA_PIN      12
#define AS5600_SCL_PIN      13
#define AS5600_I2C_BAUDRATE 400000

//// PWM Frequencies
#define MOTOR_PWM_FREQ_HZ   20000 // 20 kHz for transport & lift motors
#define PLATTER_PWM_FREQ_HZ 40000 // 40 kHz ultrasonic for platter motor
#define STROBE_PWM_FREQ_HZ  120   // 120 Hz (60 Hz AC full-wave equivalent) for platter strobe dots
#define STROBE_PWM_DUTY_PCT 10    // 10% strobe pulse duty cycle for crisp dots

// PWM Utility
uint32_t pwm_set_freq_duty(uint slice_num, uint chan, uint32_t f, int d);

// Strobe Illuminator Control
void set_strobe_led_enabled(bool enabled);

// Motor Actuation
void set_motor_pwm(uint32_t duty_cycle, bool direction, uint fwd_pin, uint rev_pin);
void set_tonearm_transport_dc(uint32_t duty_cycle, bool direction);
void set_tonearm_lift_dc(uint32_t duty_cycle, bool direction);
void set_turntable_dc(uint32_t duty_cycle);
void set_turntable_duty(float duty_pct);

// Sensor Queries (accounting for protoboard active polarities)
bool is_pos_rest_active(void);
bool is_pos_leadin_active(void);
bool is_pos_stop_active(void);
bool is_lift_up_active(void);
bool is_lift_down_active(void);
uint16_t get_tracking_in_adc(void);
uint16_t get_tracking_out_adc(void);
int32_t get_tracking_error(void);

// Subsystem Initializers
void init_all_gpio(void);
void init_turntable_gpio(void);
void init_tonearm_tracking_gpio(void);
void init_tonearm_lift_gpio(void);
void init_tonearm_transport_gpio(void);
void init_led_gpio(void);

#endif // LIT5V_GPIO_H
