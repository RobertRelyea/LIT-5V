#ifndef LIT5V_HA_MQTT_H
#define LIT5V_HA_MQTT_H

#include "turntable_fsm.h"
#include "platter_control.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Commands delivered from Home Assistant (Core 0 MQTT) to the real-time
 * turntable engine (Core 1) via a lockless single-producer/single-consumer ring.
 */
typedef enum {
    HA_CMD_NONE = 0,
    HA_CMD_BTN_START,
    HA_CMD_BTN_STOP,
    HA_CMD_BTN_CUE,
    HA_CMD_BTN_SPEED,
    HA_CMD_BTN_REPEAT,
    HA_CMD_PANIC_STOP,
    HA_CMD_SET_SPEED,   // arg_int: TURNTABLE_SPEED_33 or TURNTABLE_SPEED_45
    HA_CMD_SET_REPEAT,  // arg_int: 0 or 1
    HA_CMD_SET_RATIO,   // arg_float: reduction ratio (30.0 .. 55.0)
    HA_CMD_SAVE_RATIO
} ha_cmd_type_t;

typedef struct {
    ha_cmd_type_t type;
    int32_t       arg_int;
    float         arg_float;
} ha_cmd_t;

/**
 * Plain-data telemetry snapshot produced by Core 1 and read locklessly by Core 0.
 */
typedef struct {
    turntable_state_t state;
    tt_speed_t        target_speed;
    bool              repeat_enabled;
    bool              platter_enabled;
    float             platter_rpm;
    float             reduction_ratio;
    char              fault_reason[48];
} ha_telemetry_snapshot_t;

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040

/**
 * Initialize inter-core IPC structures before launching Core 1.
 * Must be called on Core 0 prior to multicore_launch_core1().
 */
void ha_mqtt_init_ipc(void);

/**
 * Initialize MQTT client state on Core 0 (after wireless_serial_init()).
 */
void ha_mqtt_init(void);

/**
 * Service Home Assistant MQTT connection, auto-discovery, and telemetry publishing.
 * Call periodically on Core 0 alongside wireless_serial_poll().
 */
void ha_mqtt_poll(void);

/**
 * Gracefully publish "offline" availability and disconnect before OTA mode.
 */
void ha_mqtt_disconnect(void);

/**
 * Resume MQTT client polling after an aborted OTA session.
 */
void ha_mqtt_resume(void);

/**
 * Publish a fresh telemetry snapshot from Core 1 (lockless, non-blocking).
 */
void ha_mqtt_update_snapshot(const ha_telemetry_snapshot_t *snap);

/**
 * Pop the next pending Home Assistant command on Core 1 (lockless, non-blocking).
 * Returns true if a command was popped, false if the queue is empty.
 */
bool ha_mqtt_pop_command(ha_cmd_t *cmd);

/**
 * Diagnostic status queries (safe to read from either core).
 */
bool ha_mqtt_is_enabled(void);
bool ha_mqtt_is_connected(void);
const char *ha_mqtt_get_broker(void);
const char *ha_mqtt_get_status_str(void);
const char *ha_mqtt_get_last_error(void);

#else // Stubs for non-wireless builds (pico1 / pico2)

static inline void ha_mqtt_init_ipc(void) {}
static inline void ha_mqtt_init(void) {}
static inline void ha_mqtt_poll(void) {}
static inline void ha_mqtt_disconnect(void) {}
static inline void ha_mqtt_resume(void) {}
static inline void ha_mqtt_update_snapshot(const ha_telemetry_snapshot_t *snap) { (void)snap; }
static inline bool ha_mqtt_pop_command(ha_cmd_t *cmd) { (void)cmd; return false; }
static inline bool ha_mqtt_is_enabled(void) { return false; }
static inline bool ha_mqtt_is_connected(void) { return false; }
static inline const char *ha_mqtt_get_broker(void) { return "disabled"; }
static inline const char *ha_mqtt_get_status_str(void) { return "DISABLED"; }
static inline const char *ha_mqtt_get_last_error(void) { return "none"; }

#endif // LIT5V_ENABLE_OTA && !PICO_RP2040

#ifdef __cplusplus
}
#endif

#endif // LIT5V_HA_MQTT_H
