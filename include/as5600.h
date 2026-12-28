#ifndef AS5600_H
#define AS5600_H

#include "pico/stdlib.h"
#include <stdbool.h>

#define AS5600_I2C_ADDR       0x36
#define AS5600_REG_CONF       0x07
#define AS5600_REG_STATUS     0x0B
#define AS5600_REG_RAW_ANGLE  0x0C
#define AS5600_REG_ANGLE      0x0E
#define AS5600_REG_AGC        0x1A
#define AS5600_REG_MAGNITUDE  0x1B

// Status register bitmasks
#define AS5600_STATUS_MD_BIT  (1 << 5) // Magnet detected
#define AS5600_STATUS_ML_BIT  (1 << 4) // Magnet too weak (too far)
#define AS5600_STATUS_MH_BIT  (1 << 3) // Magnet too strong (too close)

#define AS5600_CPR            4096.0f  // Counts per revolution (12-bit)

/**
 * Initialize I2C peripheral and GPIO pins for AS5600.
 * Returns true if sensor is detected on I2C bus.
 */
bool as5600_init(void);

/**
 * Read raw 12-bit magnetic angle (0 to 4095).
 */
bool as5600_read_raw_angle(uint16_t *angle_out);

/**
 * Query magnetic field health flags.
 */
bool as5600_check_magnet(bool *detected, bool *too_weak, bool *too_strong);

/**
 * Periodic update of platter RPM calculation.
 * Computes unwrapped angle delta and updates low-pass filtered RPM.
 * Must be called at high frequency (e.g. 500 Hz / every 2 ms) to avoid
 * Nyquist aliasing above 30 * f_sample RPM.
 * Returns latest filtered RPM magnitude (always >= 0).
 */
float as5600_update_rpm(uint64_t now_us);

/**
 * Set sliding-window sample count for RPM calculation (e.g., 1 full motor rev).
 * Clamped to [4, 48] samples.
 */
void as5600_set_window_len(uint32_t samples);

/**
 * Get the most recent filtered RPM magnitude (always >= 0).
 */
float as5600_get_rpm(void);

/**
 * Get the most recent signed filtered RPM (+ for increasing angle, - for decreasing).
 */
float as5600_get_signed_rpm(void);

/**
 * Get cumulative unwrapped encoder counts since init (4096 counts/rev).
 */
int64_t as5600_get_cumulative_counts(void);

/**
 * Get the most recent raw angle reading (0..4095).
 */
uint16_t as5600_get_last_angle(void);

#endif // AS5600_H
