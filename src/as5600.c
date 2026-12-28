#include "as5600.h"
#include "lit5v_gpio.h"
#include "wireless_serial.h"
#include "hardware/i2c.h"
#include <stdio.h>
#include <math.h>

#define I2C_TIMEOUT_US  5000  // 5 ms timeout prevents blocking if sensor is disconnected
#define RPM_FILTER_TAU  0.025f // 25 ms low-pass filter time constant (low phase lag for tight PI/PLL)
#define RPM_WINDOW_MAX  48     // Max sliding window capacity (up to 96 ms @ 2 ms)
#define RPM_WINDOW_DEF  22     // Default ~44 ms (~1 full motor rev at 1385 RPM)

static uint16_t last_raw_angle = 0;
static uint64_t last_sample_time_us = 0;
static int64_t  cumulative_counts = 0;
static int64_t  hist_counts[RPM_WINDOW_MAX] = {0};
static uint64_t hist_time_us[RPM_WINDOW_MAX] = {0};
static uint32_t hist_head = 0;
static uint32_t hist_count = 0;
static uint32_t rpm_window_len = RPM_WINDOW_DEF;
static float filtered_signed_rpm = 0.0f;
static bool initialized = false;

void as5600_set_window_len(uint32_t samples)
{
    if (samples < 4) samples = 4;
    if (samples > RPM_WINDOW_MAX) samples = RPM_WINDOW_MAX;
    rpm_window_len = samples;
}

bool as5600_init(void)
{
    i2c_init(AS5600_I2C_INST, AS5600_I2C_BAUDRATE);
    gpio_set_function(AS5600_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(AS5600_SCL_PIN, GPIO_FUNC_I2C);
    gpio_pull_up(AS5600_SDA_PIN);
    gpio_pull_up(AS5600_SCL_PIN);

    // Test communication by reading status register
    uint8_t reg = AS5600_REG_STATUS;
    uint8_t status = 0;
    int ret_w = i2c_write_timeout_us(AS5600_I2C_INST, AS5600_I2C_ADDR, &reg, 1, true, I2C_TIMEOUT_US);
    int ret_r = i2c_read_timeout_us(AS5600_I2C_INST, AS5600_I2C_ADDR, &status, 1, false, I2C_TIMEOUT_US);

    if (ret_w == 1 && ret_r == 1) {
        // Configure CONF register (0x07/0x08): SF = 0b11 (2x slow filter, 0.286ms step response)
        // for high-RPM motor shaft tracking without internal filter lag.
        uint8_t conf_buf[3] = { AS5600_REG_CONF, 0x03, 0x00 };
        i2c_write_timeout_us(AS5600_I2C_INST, AS5600_I2C_ADDR, conf_buf, 3, false, I2C_TIMEOUT_US);

        initialized = true;
        as5600_read_raw_angle(&last_raw_angle);
        last_sample_time_us = to_us_since_boot(get_absolute_time());
        cumulative_counts = 0;
        hist_head = 0;
        hist_count = 0;
        filtered_signed_rpm = 0.0f;
        wireless_serial_printf("AS5600 detected! Status: 0x%02X\n", status);
        return true;
    }

    wireless_serial_printf("AS5600 not responding (check wiring/power). Operating in open-loop fallback.\n");
    initialized = false;
    return false;
}

bool as5600_read_raw_angle(uint16_t *angle_out)
{
    uint8_t reg = AS5600_REG_RAW_ANGLE;
    uint8_t buf[2] = {0};

    int ret_w = i2c_write_timeout_us(AS5600_I2C_INST, AS5600_I2C_ADDR, &reg, 1, true, I2C_TIMEOUT_US);
    if (ret_w != 1) return false;

    int ret_r = i2c_read_timeout_us(AS5600_I2C_INST, AS5600_I2C_ADDR, buf, 2, false, I2C_TIMEOUT_US);
    if (ret_r != 2) return false;

    *angle_out = (((uint16_t)(buf[0] & 0x0F)) << 8) | buf[1];
    return true;
}

bool as5600_check_magnet(bool *detected, bool *too_weak, bool *too_strong)
{
    uint8_t reg = AS5600_REG_STATUS;
    uint8_t status = 0;

    int ret_w = i2c_write_timeout_us(AS5600_I2C_INST, AS5600_I2C_ADDR, &reg, 1, true, I2C_TIMEOUT_US);
    if (ret_w != 1) return false;

    int ret_r = i2c_read_timeout_us(AS5600_I2C_INST, AS5600_I2C_ADDR, &status, 1, false, I2C_TIMEOUT_US);
    if (ret_r != 1) return false;

    if (detected) *detected = (status & AS5600_STATUS_MD_BIT) != 0;
    if (too_weak) *too_weak = (status & AS5600_STATUS_ML_BIT) != 0;
    if (too_strong) *too_strong = (status & AS5600_STATUS_MH_BIT) != 0;

    return true;
}

float as5600_update_rpm(uint64_t now_us)
{
    uint16_t current_angle = 0;
    if (!as5600_read_raw_angle(&current_angle)) {
        return fabsf(filtered_signed_rpm);
    }

    if (last_sample_time_us == 0) {
        last_sample_time_us = now_us;
        last_raw_angle = current_angle;
        return fabsf(filtered_signed_rpm);
    }

    uint64_t dt_us = now_us - last_sample_time_us;
    if (dt_us < 1000) { // Require at least 1ms between speed updates
        return fabsf(filtered_signed_rpm);
    }

    // Unwrap 12-bit angle difference across 0..4095 boundary
    int16_t delta_counts = (int16_t)current_angle - (int16_t)last_raw_angle;
    if (delta_counts < -2048) {
        delta_counts += 4096;
    } else if (delta_counts > 2048) {
        delta_counts -= 4096;
    }

    cumulative_counts += delta_counts;

    // Push sample into sliding ring buffer and read back exactly rpm_window_len samples ago
    hist_counts[hist_head] = cumulative_counts;
    hist_time_us[hist_head] = now_us;
    uint32_t cur_idx = hist_head;
    hist_head = (hist_head + 1) % RPM_WINDOW_MAX;
    if (hist_count < RPM_WINDOW_MAX) {
        hist_count++;
    }

    uint32_t span = (hist_count - 1 < rpm_window_len) ? (hist_count - 1) : rpm_window_len;
    uint32_t oldest_idx = (cur_idx + RPM_WINDOW_MAX - span) % RPM_WINDOW_MAX;
    int64_t  oldest_counts = hist_counts[oldest_idx];
    uint64_t oldest_time_us = hist_time_us[oldest_idx];

    float dt_sec = (float)dt_us / 1000000.0f;
    float window_rpm = 0.0f;

    if (span >= 1 && now_us > oldest_time_us) {
        float win_dt_sec = (float)(now_us - oldest_time_us) / 1000000.0f;
        float win_revs = (float)(cumulative_counts - oldest_counts) / AS5600_CPR;
        window_rpm = (win_revs / win_dt_sec) * 60.0f;
    } else {
        float revs = (float)delta_counts / AS5600_CPR;
        window_rpm = (revs / dt_sec) * 60.0f;
    }

    // Time-constant aware exponential moving average filter on windowed signed velocity
    float alpha = dt_sec / (RPM_FILTER_TAU + dt_sec);
    filtered_signed_rpm = (alpha * window_rpm) + ((1.0f - alpha) * filtered_signed_rpm);
    if (fabsf(window_rpm) < 0.1f && fabsf(filtered_signed_rpm) < 0.5f) {
        filtered_signed_rpm = 0.0f;
    }

    last_raw_angle = current_angle;
    last_sample_time_us = now_us;

    return fabsf(filtered_signed_rpm);
}

float as5600_get_rpm(void)
{
    return fabsf(filtered_signed_rpm);
}

float as5600_get_signed_rpm(void)
{
    return filtered_signed_rpm;
}

int64_t as5600_get_cumulative_counts(void)
{
    return cumulative_counts;
}

uint16_t as5600_get_last_angle(void)
{
    return last_raw_angle;
}
