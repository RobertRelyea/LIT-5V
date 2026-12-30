#ifndef PLATTER_CONTROL_H
#define PLATTER_CONTROL_H

#include "pico/stdlib.h"
#include <stdbool.h>

#define DEFAULT_REDUCTION_RATIO 41.56f // Calibrated Motor RPM / Platter RPM ratio

typedef enum {
    TURNTABLE_SPEED_33 = 0, // 33 1/3 RPM (33.333 RPM)
    TURNTABLE_SPEED_45      // 45.0 RPM
} tt_speed_t;

/**
 * Initialize platter speed control module and AS5600 encoder interface.
 */
void platter_control_init(void);

/**
 * Enable or disable platter drive motor.
 */
void platter_control_enable(bool enable);

/**
 * Returns true if platter motor is enabled.
 */
bool platter_control_is_enabled(void);

/**
 * Set target speed (TURNTABLE_SPEED_33 or TURNTABLE_SPEED_45).
 */
void platter_control_set_speed(tt_speed_t speed);

/**
 * Prototype speed toggle function between 33 1/3 and 45 RPM.
 */
void platter_control_toggle_speed(void);

/**
 * Get current target speed setting.
 */
tt_speed_t platter_control_get_speed(void);

/**
 * Get target platter RPM (33.333 or 45.0).
 */
float platter_control_get_platter_target_rpm(void);
float platter_control_get_target_rpm(void); // Alias for backwards compatibility

/**
 * Get estimated platter RPM (measured motor RPM / reduction ratio).
 */
float platter_control_get_platter_measured_rpm(void);
float platter_control_get_measured_rpm(void); // Alias for backwards compatibility

/**
 * Get target motor RPM (target platter RPM * reduction ratio).
 */
float platter_control_get_motor_target_rpm(void);

/**
 * Get raw measured motor shaft RPM from AS5600 encoder.
 */
float platter_control_get_motor_measured_rpm(void);

/**
 * Get current reduction ratio (Motor RPM : Platter RPM).
 */
float platter_control_get_reduction_ratio(void);

/**
 * Set reduction ratio directly.
 */
void platter_control_set_reduction_ratio(float ratio);

/**
 * Calibrate reduction ratio using an observed platter RPM (e.g. from a phone RPM app).
 * Adjusts ratio so that current motor speed corresponds to the desired target speed.
 */
void platter_control_calibrate_ratio(float observed_platter_rpm);

/**
 * Persist current reduction ratio to the final sector of onboard flash memory.
 * Must be called from Core 0 on dual-core Pico 2 W builds.
 * Returns true if saved and verified successfully.
 */
bool platter_control_save_ratio(void);

/**
 * Request Core 0 to persist the current reduction ratio to flash (safe from Core 1).
 */
void platter_control_request_save_ratio(void);
bool platter_control_consume_save_request(void);

/**
 * Get current commanded PWM duty cycle percentage (0.0 to 100.0).
 */
float platter_control_get_duty_cycle(void);

/**
 * Returns true if platter speed is within stable tolerance (+- 1.5% of target).
 */
bool platter_control_is_at_speed(void);

/**
 * Enable or disable closed-loop PI regulation (allows open-loop manual duty testing).
 */
void platter_control_set_closed_loop(bool closed_loop);
bool platter_control_is_closed_loop(void);

/**
 * Set manual open-loop duty cycle percentage (0.0 to 100.0).
 */
void platter_control_set_manual_duty(float duty_pct);

/**
 * Set or get closed-loop PI + Quartz-PLL + narrowband resonant canceller gains.
 */
void platter_control_set_pi_gains(float kp, float ki);
void platter_control_set_phase_gain(float kphase);
void platter_control_set_resonant_gain(float kr);
void platter_control_set_resonant_freq(float freq_33_hz);
void platter_control_set_resonant_phase(float phase_deg);
float platter_control_get_kp(void);
float platter_control_get_ki(void);
float platter_control_get_phase_gain(void);
float platter_control_get_phase_error_deg(void);
float platter_control_get_resonant_gain(void);
float platter_control_get_resonant_freq(void);
float platter_control_get_resonant_phase(void);

/**
 * Periodic control loop tick (called at 100 Hz / 10 ms).
 */
void platter_control_tick(uint32_t dt_ms);

#endif // PLATTER_CONTROL_H
