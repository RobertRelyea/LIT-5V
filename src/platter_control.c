#include "platter_control.h"
#include "lit5v_gpio.h"
#include "as5600.h"
#include "wireless_serial.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#if !PICO_RP2040 && defined(LIT5V_ENABLE_OTA)
#include "pico/multicore.h"
#endif
#include <stdio.h>
#include <string.h>
#include <math.h>

#define TARGET_PLATTER_RPM_33  33.3333f
#define TARGET_PLATTER_RPM_45  45.0000f

// Persistent flash configuration stored in the final 4 KB sector of flash
#define FLASH_CONFIG_OFFSET    (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)
#define FLASH_CONFIG_MAGIC     0x4C495435u // "LIT5"
#define FLASH_CONFIG_VERSION   1u

typedef struct {
    uint32_t magic;
    uint32_t version;
    float    reduction_ratio;
    uint32_t checksum;
} platter_flash_config_t;

static uint32_t compute_config_checksum(uint32_t magic, uint32_t version, float ratio)
{
    uint32_t ratio_bits = 0;
    memcpy(&ratio_bits, &ratio, sizeof(uint32_t));
    return magic ^ (version * 0x9E3779B9u) ^ ratio_bits ^ 0xA5A55A5Au;
}

static bool load_ratio_from_flash(float *ratio_out)
{
#if !PICO_RP2040 && defined(XIP_NOCACHE_NOALLOC_NOTRANSLATE_BASE)
    const platter_flash_config_t *cfg =
        (const platter_flash_config_t *)(XIP_NOCACHE_NOALLOC_NOTRANSLATE_BASE + FLASH_CONFIG_OFFSET);
#else
    const platter_flash_config_t *cfg =
        (const platter_flash_config_t *)(XIP_BASE + FLASH_CONFIG_OFFSET);
#endif

    if (cfg->magic != FLASH_CONFIG_MAGIC || cfg->version != FLASH_CONFIG_VERSION) {
        return false;
    }

    uint32_t expected_csum = compute_config_checksum(cfg->magic, cfg->version, cfg->reduction_ratio);
    if (cfg->checksum != expected_csum) {
        return false;
    }

    if (!isfinite(cfg->reduction_ratio) || cfg->reduction_ratio < 0.1f || cfg->reduction_ratio > 500.0f) {
        return false;
    }

    *ratio_out = cfg->reduction_ratio;
    return true;
}

static void __no_inline_not_in_flash_func(write_page_to_flash)(uint32_t offset, const uint8_t *page_buf)
{
#if !PICO_RP2040 && defined(LIT5V_ENABLE_OTA)
    multicore_lockout_start_blocking();
#endif
    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(offset, FLASH_SECTOR_SIZE);
    flash_range_program(offset, page_buf, FLASH_PAGE_SIZE);
    restore_interrupts(ints);
#if !PICO_RP2040 && defined(LIT5V_ENABLE_OTA)
    multicore_lockout_end_blocking();
#endif
}

// Feedforward duty cycle baselines
#define FF_DUTY_33             33.3f
#define FF_DUTY_45             48.0f

// PI + optional Quartz-PLL + Narrowband PR Harmonic Canceller Gains
#define DEFAULT_KP_MOTOR       0.055f // % duty per RPM velocity error
#define DEFAULT_KI_MOTOR       0.060f // % duty per (RPM * s) integral trim
#define DEFAULT_KPHASE_MOTOR   0.0f   // Disabled by default (belt compliance + PI integrator conflict)
#define DEFAULT_KR_MOTOR       0.25f  // Narrowband PR gain at belt/platter frequency (tune live via 'kr')
#define DEFAULT_RES_FREQ_33_HZ 0.49f  // Center freq at 33 1/3 RPM (0.66 Hz @ 45 RPM; covers belt & 1x platter)
#define DEFAULT_RES_PHASE_DEG  30.0f  // Phase lead (deg) compensating motor+belt+sensor lag at ~0.5 Hz
#define RES_BANDWIDTH_HZ       0.06f  // +-0.06 Hz -3dB half-bandwidth (rolls off well before ~1.2 Hz resonance)
#define MAX_I_TERM             25.0f
#define MAX_RES_TERM           3.0f   // Safety clamp on resonant feedforward duty (%)
#define MAX_PHASE_ERR_REVS     0.25   // Clamp phase error to +-90 deg motor shaft

// Acceleration ramp limits (% duty per second)
#define MAX_RAMP_RATE_SPINUP   30.0f  // Soft belt-friendly spin-up
#define MAX_RAMP_RATE_LOCKED   120.0f // Fast disturbance rejection once locked

static tt_speed_t target_speed = TURNTABLE_SPEED_33;
static float reduction_ratio = DEFAULT_REDUCTION_RATIO;
static float kp_motor = DEFAULT_KP_MOTOR;
static float ki_motor = DEFAULT_KI_MOTOR;
static float kphase_motor = DEFAULT_KPHASE_MOTOR;
static float kr_motor = DEFAULT_KR_MOTOR;
static float res_freq_33_hz = DEFAULT_RES_FREQ_33_HZ;
static float res_phase_deg = DEFAULT_RES_PHASE_DEG;
static double res_cos_phi = 0.8660254037844386; // cos(30 deg)
static double res_sin_phi = 0.5;                // sin(30 deg)
static double res_x1 = 0.0;
static double res_x2 = 0.0;
static bool motor_enabled = false;
static bool closed_loop_enabled = true;
static float manual_duty_pct = 0.0f;

static float current_duty = 0.0f;
static float integrator = 0.0f; // Stores accumulated I-term duty (%)
static bool ramp_clamped = false;
static uint64_t last_tick_us = 0;
static bool encoder_available = false;

// Quartz-locked phase tracking state
static bool phase_locked = false;
static double phase_spin_sign = 1.0;
static double phase_error_revs = 0.0;
static int64_t last_phase_counts = 0;

static volatile bool g_save_ratio_requested = false;

static void reset_phase_lock(void)
{
    phase_locked = false;
    phase_error_revs = 0.0;
    res_x1 = 0.0;
    res_x2 = 0.0;
    last_phase_counts = as5600_get_cumulative_counts();
}

static void update_encoder_window(void)
{
    float motor_rpm = platter_control_get_motor_target_rpm();
    if (motor_rpm > 100.0f) {
        // Match sliding window to 1 full motor revolution @ 2 ms sample period
        // to cancel 1x/rev magnet eccentricity at both 33 1/3 and 45 RPM
        uint32_t samples = (uint32_t)((60.0f / motor_rpm) / 0.002f + 0.5f);
        as5600_set_window_len(samples);
    }
}

void platter_control_init(void)
{
    init_turntable_gpio();
    encoder_available = as5600_init();
    target_speed = TURNTABLE_SPEED_33;

    float saved_ratio = DEFAULT_REDUCTION_RATIO;
    bool loaded_from_flash = load_ratio_from_flash(&saved_ratio);
    reduction_ratio = loaded_from_flash ? saved_ratio : DEFAULT_REDUCTION_RATIO;

    motor_enabled = false;
    closed_loop_enabled = true;
    manual_duty_pct = 0.0f;
    current_duty = 0.0f;
    integrator = 0.0f;
    ramp_clamped = false;
    set_turntable_duty(0.0f);
    set_strobe_led_enabled(false);
    update_encoder_window();
    reset_phase_lock();

    wireless_serial_printf("Platter control initialized:\n");
    wireless_serial_printf("  Default speed: 33 1/3 RPM\n");
    wireless_serial_printf("  Reduction ratio: %.4f:1 (%s)\n",
           reduction_ratio,
           loaded_from_flash ? "loaded from persistent flash" : "default");
    wireless_serial_printf("  Target motor RPM: %.1f RPM\n", TARGET_PLATTER_RPM_33 * reduction_ratio);
    wireless_serial_printf("  Encoder: %s\n", encoder_available ? "YES (AS5600 on motor)" : "FALLBACK OPEN-LOOP");
}

void platter_control_enable(bool enable)
{
    if (motor_enabled == enable) return;

    motor_enabled = enable;
    set_strobe_led_enabled(enable);
    if (!enable) {
        current_duty = 0.0f;
        integrator = 0.0f;
        ramp_clamped = false;
        reset_phase_lock();
        set_turntable_duty(0.0f);
        wireless_serial_printf("Platter motor stopped\n");
    } else {
        update_encoder_window();
        reset_phase_lock();
        wireless_serial_printf("Platter motor starting (Platter Target: %.1f RPM, Motor Target: %.1f RPM, Ratio: %.2f)\n",
               platter_control_get_platter_target_rpm(),
               platter_control_get_motor_target_rpm(),
               reduction_ratio);
    }
}

bool platter_control_is_enabled(void)
{
    return motor_enabled;
}

void platter_control_set_speed(tt_speed_t speed)
{
    if (target_speed != speed) {
        target_speed = speed;
        integrator = 0.0f; // Reset integrator on speed switch
        update_encoder_window();
        reset_phase_lock();
        wireless_serial_printf("Platter speed target set to: %s RPM (Motor: %.1f RPM)\n",
               speed == TURNTABLE_SPEED_33 ? "33 1/3" : "45",
               platter_control_get_motor_target_rpm());
    }
}

void platter_control_toggle_speed(void)
{
    if (target_speed == TURNTABLE_SPEED_33) {
        platter_control_set_speed(TURNTABLE_SPEED_45);
    } else {
        platter_control_set_speed(TURNTABLE_SPEED_33);
    }
}

tt_speed_t platter_control_get_speed(void)
{
    return target_speed;
}

float platter_control_get_platter_target_rpm(void)
{
    return (target_speed == TURNTABLE_SPEED_33) ? TARGET_PLATTER_RPM_33 : TARGET_PLATTER_RPM_45;
}

float platter_control_get_target_rpm(void)
{
    return platter_control_get_platter_target_rpm();
}

float platter_control_get_motor_target_rpm(void)
{
    return platter_control_get_platter_target_rpm() * reduction_ratio;
}

float platter_control_get_motor_measured_rpm(void)
{
    return as5600_get_rpm();
}

float platter_control_get_platter_measured_rpm(void)
{
    if (reduction_ratio <= 0.001f) return 0.0f;
    return as5600_get_rpm() / reduction_ratio;
}

float platter_control_get_measured_rpm(void)
{
    return platter_control_get_platter_measured_rpm();
}

float platter_control_get_reduction_ratio(void)
{
    return reduction_ratio;
}

void platter_control_set_reduction_ratio(float ratio)
{
    if (ratio < 0.1f) ratio = 0.1f;
    reduction_ratio = ratio;
    integrator = 0.0f; // Re-zero integrator for new setpoint
    update_encoder_window();
    reset_phase_lock();
    wireless_serial_printf("Reduction ratio updated to: %.4f:1 (New Motor Target: %.1f RPM)\n",
           reduction_ratio, platter_control_get_motor_target_rpm());
}

void platter_control_calibrate_ratio(float observed_platter_rpm)
{
    if (observed_platter_rpm <= 1.0f) {
        wireless_serial_printf("Calibration error: observed RPM must be > 1.0\n");
        return;
    }

    float target = platter_control_get_platter_target_rpm();
    float new_ratio = reduction_ratio * (target / observed_platter_rpm);
    wireless_serial_printf("[CAL] Current Ratio: %.4f | Target: %.2f RPM | Observed: %.2f RPM\n",
           reduction_ratio, target, observed_platter_rpm);
    platter_control_set_reduction_ratio(new_ratio);
}

bool platter_control_save_ratio(void)
{
    uint8_t page_buf[FLASH_PAGE_SIZE];
    memset(page_buf, 0xFF, sizeof(page_buf));

    platter_flash_config_t cfg;
    cfg.magic = FLASH_CONFIG_MAGIC;
    cfg.version = FLASH_CONFIG_VERSION;
    cfg.reduction_ratio = reduction_ratio;
    cfg.checksum = compute_config_checksum(cfg.magic, cfg.version, cfg.reduction_ratio);

    memcpy(page_buf, &cfg, sizeof(cfg));

    write_page_to_flash(FLASH_CONFIG_OFFSET, page_buf);

    float verified_ratio = 0.0f;
    if (load_ratio_from_flash(&verified_ratio) && fabsf(verified_ratio - reduction_ratio) < 0.0001f) {
        return true;
    }

    return false;
}

void platter_control_request_save_ratio(void)
{
    g_save_ratio_requested = true;
}

bool platter_control_consume_save_request(void)
{
    bool req = g_save_ratio_requested;
    g_save_ratio_requested = false;
    return req;
}

float platter_control_get_duty_cycle(void)
{
    return current_duty;
}

bool platter_control_is_at_speed(void)
{
    if (!motor_enabled) return false;
    float target = platter_control_get_platter_target_rpm();
    float measured = platter_control_get_platter_measured_rpm();
    float tolerance = target * 0.02f; // within 2% of target speed

    return fabsf(measured - target) <= tolerance;
}

void platter_control_set_closed_loop(bool closed_loop)
{
    closed_loop_enabled = closed_loop;
    integrator = 0.0f;
    reset_phase_lock();
    wireless_serial_printf("Platter control mode: %s\n", closed_loop_enabled ? "CLOSED-LOOP PI" : "OPEN-LOOP MANUAL");
}

bool platter_control_is_closed_loop(void)
{
    return closed_loop_enabled;
}

void platter_control_set_manual_duty(float duty_pct)
{
    if (duty_pct < 0.0f) duty_pct = 0.0f;
    if (duty_pct > 100.0f) duty_pct = 100.0f;
    manual_duty_pct = duty_pct;
    closed_loop_enabled = false;
    wireless_serial_printf("Manual duty set to: %.1f%%\n", manual_duty_pct);
}

void platter_control_set_pi_gains(float kp, float ki)
{
    if (kp >= 0.0f) kp_motor = kp;
    if (ki >= 0.0f) ki_motor = ki;
    wireless_serial_printf("[PI] Updated gains -> Kp: %.4f, Ki: %.4f, Kphase: %.2f\n",
                           kp_motor, ki_motor, kphase_motor);
}

void platter_control_set_phase_gain(float kphase)
{
    if (kphase >= 0.0f) kphase_motor = kphase;
    reset_phase_lock();
    wireless_serial_printf("[PLL] Updated phase gain -> Kphase: %.2f (Kp: %.4f, Ki: %.4f)\n",
                           kphase_motor, kp_motor, ki_motor);
}

void platter_control_set_resonant_gain(float kr)
{
    if (kr < 0.0f) kr = 0.0f;
    if (kr > 1.0f) kr = 1.0f;
    kr_motor = kr;
    if (kr_motor == 0.0f) {
        res_x1 = 0.0;
        res_x2 = 0.0;
    }
    wireless_serial_printf("[PR] Updated resonant gain -> Kr: %.3f @ %.2f Hz (33 1/3)\n",
                           kr_motor, res_freq_33_hz);
}

void platter_control_set_resonant_freq(float freq_33_hz)
{
    if (freq_33_hz < 0.20f) freq_33_hz = 0.20f;
    if (freq_33_hz > 1.00f) freq_33_hz = 1.00f;
    res_freq_33_hz = freq_33_hz;
    res_x1 = 0.0;
    res_x2 = 0.0;
    wireless_serial_printf("[PR] Updated resonant freq -> %.2f Hz (33 1/3) / %.2f Hz (45)\n",
                           res_freq_33_hz, res_freq_33_hz * (TARGET_PLATTER_RPM_45 / TARGET_PLATTER_RPM_33));
}

void platter_control_set_resonant_phase(float phase_deg)
{
    if (phase_deg < -90.0f) phase_deg = -90.0f;
    if (phase_deg > 120.0f) phase_deg = 120.0f;
    res_phase_deg = phase_deg;
    double rad = (double)phase_deg * (3.14159265358979323846 / 180.0);
    res_cos_phi = cos(rad);
    res_sin_phi = sin(rad);
    wireless_serial_printf("[PR] Updated phase lead -> %.1f deg (Kr: %.3f @ %.2f Hz)\n",
                           res_phase_deg, kr_motor, res_freq_33_hz);
}

float platter_control_get_resonant_gain(void)
{
    return kr_motor;
}

float platter_control_get_resonant_freq(void)
{
    return res_freq_33_hz;
}

float platter_control_get_resonant_phase(void)
{
    return res_phase_deg;
}

float platter_control_get_kp(void)
{
    return kp_motor;
}

float platter_control_get_ki(void)
{
    return ki_motor;
}

float platter_control_get_phase_gain(void)
{
    return kphase_motor;
}

float platter_control_get_phase_error_deg(void)
{
    return (float)(phase_error_revs * 360.0);
}

void __not_in_flash_func(platter_control_tick)(uint32_t dt_ms)
{
    uint64_t now_us = to_us_since_boot(get_absolute_time());
    float motor_measured_rpm = as5600_update_rpm(now_us);

    float dt_sec = (float)dt_ms / 1000.0f;
    if (last_tick_us != 0 && now_us > last_tick_us) {
        dt_sec = (float)(now_us - last_tick_us) / 1000000.0f;
        if (dt_sec > 0.1f) dt_sec = (float)dt_ms / 1000.0f;
    }
    last_tick_us = now_us;

    if (!motor_enabled) {
        if (current_duty > 0.0f) {
            current_duty = 0.0f;
            set_turntable_duty(0.0f);
        }
        return;
    }

    float commanded_duty = 0.0f;

    if (!closed_loop_enabled) {
        commanded_duty = manual_duty_pct;
    } else {
        float motor_target_rpm = platter_control_get_motor_target_rpm();
        float feedforward = (target_speed == TURNTABLE_SPEED_33) ? FF_DUTY_33 : FF_DUTY_45;

        if (encoder_available && motor_measured_rpm > 10.0f) {
            float motor_error = motor_target_rpm - motor_measured_rpm;
            int64_t cur_counts = as5600_get_cumulative_counts();

            // Engage Quartz-PLL phase lock once motor has spun up close to target speed
            if (!phase_locked && motor_measured_rpm > 200.0f && fabsf(motor_error) < 60.0f) {
                phase_locked = true;
                phase_spin_sign = (as5600_get_signed_rpm() >= 0.0f) ? 1.0 : -1.0;
                phase_error_revs = 0.0;
                last_phase_counts = cur_counts;
            }

            float phase_term = 0.0f;
            if (phase_locked && kphase_motor > 0.0f) {
                double expected_revs = ((double)motor_target_rpm / 60.0) * (double)dt_sec;
                double actual_revs = phase_spin_sign * ((double)(cur_counts - last_phase_counts) / (double)AS5600_CPR);
                last_phase_counts = cur_counts;

                phase_error_revs += (expected_revs - actual_revs);
                if (phase_error_revs > MAX_PHASE_ERR_REVS) phase_error_revs = MAX_PHASE_ERR_REVS;
                if (phase_error_revs < -MAX_PHASE_ERR_REVS) phase_error_revs = -MAX_PHASE_ERR_REVS;

                phase_term = kphase_motor * (float)phase_error_revs;
            } else {
                phase_error_revs = 0.0;
                last_phase_counts = cur_counts;
            }

            // Anti-windup: integrate whenever output is neither saturated nor ramp-clamped
            if (current_duty > 0.0f && current_duty < 100.0f && !ramp_clamped) {
                integrator += (ki_motor * motor_error * dt_sec);
                if (integrator > MAX_I_TERM) integrator = MAX_I_TERM;
                if (integrator < -MAX_I_TERM) integrator = -MAX_I_TERM;
            }

            // Narrowband Quasi-PR harmonic canceller (targets 1x belt / 1x platter ripple)
            float res_term = 0.0f;
            if (phase_locked && kr_motor > 0.0f && !ramp_clamped) {
                double f_res = (double)res_freq_33_hz;
                if (target_speed == TURNTABLE_SPEED_45) {
                    f_res *= (double)(TARGET_PLATTER_RPM_45 / TARGET_PLATTER_RPM_33);
                }
                double w0 = 2.0 * 3.14159265358979323846 * f_res;
                double wc = 2.0 * 3.14159265358979323846 * (double)RES_BANDWIDTH_HZ;
                double dx1 = (w0 * res_x2) + (2.0 * wc * ((double)motor_error - res_x1));
                res_x1 += dx1 * (double)dt_sec;
                res_x2 -= (w0 * res_x1) * (double)dt_sec;

                res_term = kr_motor * (float)(res_cos_phi * res_x1 + res_sin_phi * res_x2);
                if (res_term > MAX_RES_TERM) res_term = MAX_RES_TERM;
                if (res_term < -MAX_RES_TERM) res_term = -MAX_RES_TERM;
            }

            float p_term = kp_motor * motor_error;
            commanded_duty = feedforward + p_term + integrator + phase_term + res_term;
        } else {
            // Open-loop soft spin-up to feedforward baseline
            reset_phase_lock();
            commanded_duty = feedforward;
        }
    }

    // Rate limiter: gentle during spin-up, responsive once locked near target speed
    float ramp_rate = phase_locked ? MAX_RAMP_RATE_LOCKED : MAX_RAMP_RATE_SPINUP;
    float max_delta = ramp_rate * dt_sec;
    if (commanded_duty > current_duty + max_delta) {
        current_duty += max_delta;
        ramp_clamped = true;
    } else if (commanded_duty < current_duty - max_delta) {
        current_duty -= max_delta;
        ramp_clamped = true;
    } else {
        current_duty = commanded_duty;
        ramp_clamped = false;
    }

    // Output clamping
    if (current_duty < 0.0f) current_duty = 0.0f;
    if (current_duty > 100.0f) current_duty = 100.0f;

    set_turntable_duty(current_duty);
}
