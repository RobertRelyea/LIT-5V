#include "ha_mqtt.h"

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040

#include "net_secrets.h"
#include "ota_updater.h"
#include "wireless_serial.h"
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/sync.h"
#include "lwip/apps/mqtt.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MQTT_HOST
#define MQTT_HOST ""
#endif

#ifndef MQTT_PORT
#define MQTT_PORT 1883
#endif

#ifndef MQTT_USER
#define MQTT_USER ""
#endif

#ifndef MQTT_PASSWORD
#define MQTT_PASSWORD ""
#endif

#define HA_CMD_RING_SIZE       16u  // Must be power of 2
#define HA_CMD_RING_MASK       (HA_CMD_RING_SIZE - 1u)

#define HA_DISCOVERY_COUNT     15
#define HA_DISCOVERY_PACE_MS   60u
#define HA_RPM_PUBLISH_MS      1000u
#define HA_IDLE_HEARTBEAT_MS   30000u
#define HA_RECONNECT_DELAY_MS  5000u
#define HA_DNS_TIMEOUT_MS      8000u
#define HA_CONNECT_TIMEOUT_MS  10000u

#define HA_RATIO_MIN           30.0f
#define HA_RATIO_MAX           55.0f

#define TOPIC_AVAILABILITY     "lit5v/availability"
#define TOPIC_STATE            "lit5v/state"
#define TOPIC_CMD_WILDCARD     "lit5v/cmd/#"
#define TOPIC_HA_STATUS        "homeassistant/status"

#define HA_DEVICE_JSON \
    "\"dev\":{\"ids\":[\"lit5v_turntable\"],\"name\":\"Mitsubishi LT-5V Turntable\"," \
    "\"mf\":\"Mitsubishi\",\"mdl\":\"LT-5V (Pico 2 W)\",\"sw\":\"" LIT5V_FIRMWARE_VERSION "\"}"

#define HA_AVAIL_JSON \
    "\"avty_t\":\"" TOPIC_AVAILABILITY "\",\"pl_avail\":\"online\",\"pl_not_avail\":\"offline\""

typedef enum {
    MQTT_ST_DISABLED = 0,
    MQTT_ST_WAIT_WIFI,
    MQTT_ST_DNS_WAIT,
    MQTT_ST_CONNECTING,
    MQTT_ST_SUBSCRIBING,
    MQTT_ST_DISCOVERY,
    MQTT_ST_ONLINE,
    MQTT_ST_BACKOFF,
    MQTT_ST_PAUSED
} ha_mqtt_state_t;

// -------------------------------------------------------------------------
// Lockless Inter-Core IPC
// -------------------------------------------------------------------------

// Core 0 (Producer) -> Core 1 (Consumer) typed command ring
static ha_cmd_t cmd_ring[HA_CMD_RING_SIZE];
static volatile uint32_t cmd_head = 0;
static volatile uint32_t cmd_tail = 0;

// Core 1 (Producer) -> Core 0 (Consumer) seqlock telemetry snapshot
static ha_telemetry_snapshot_t shared_snap;
static volatile uint32_t snap_seq = 0;

// -------------------------------------------------------------------------
// Core 0 MQTT State
// -------------------------------------------------------------------------
static mqtt_client_t *mqtt_client = NULL;
static volatile ha_mqtt_state_t mqtt_state = MQTT_ST_DISABLED;
static ip_addr_t broker_ip;
static volatile bool dns_done = false;
static volatile bool dns_ok = false;

static uint32_t state_entered_ms = 0;
static uint32_t last_disc_pub_ms = 0;
static uint32_t last_state_pub_ms = 0;
static int discovery_idx = 0;
static bool state_published_once = false;
static bool force_state_publish = false;
static bool ha_birth_republish = false;

static ha_telemetry_snapshot_t last_pub_snap;
static char last_pub_ip[20] = "";

// Incoming MQTT message reassembly buffer (single-threaded on Core 0 lwIP callbacks)
static char rx_topic[64];
static char rx_payload[64];
static size_t rx_payload_len = 0;
static bool rx_dispatched = false;

static char broker_desc[96] = "disabled";
static char last_err_str[48] = "none";

static const char *mqtt_conn_status_name(mqtt_connection_status_t status)
{
    switch (status) {
    case MQTT_CONNECT_ACCEPTED:                  return "accepted";
    case MQTT_CONNECT_REFUSED_PROTOCOL_VERSION:  return "refused_protocol (rc=1)";
    case MQTT_CONNECT_REFUSED_IDENTIFIER:        return "refused_id (rc=2)";
    case MQTT_CONNECT_REFUSED_SERVER:            return "refused_server (rc=3)";
    case MQTT_CONNECT_REFUSED_USERNAME_PASS:     return "bad_user_or_pass (rc=4)";
    case MQTT_CONNECT_REFUSED_NOT_AUTHORIZED_:   return "not_authorized (rc=5)";
    case MQTT_CONNECT_DISCONNECTED:              return "disconnected (rc=256)";
    case MQTT_CONNECT_TIMEOUT:                   return "timeout (rc=257)";
    default:                                     return "unknown_err";
    }
}

static inline uint32_t now_ms(void)
{
    return to_ms_since_boot(get_absolute_time());
}

static bool push_command(const ha_cmd_t *cmd)
{
    uint32_t h = cmd_head;
    uint32_t t = cmd_tail;
    __dmb();
    if ((h - t) >= HA_CMD_RING_SIZE) {
        return false;
    }
    cmd_ring[h & HA_CMD_RING_MASK] = *cmd;
    __dmb();
    cmd_head = h + 1u;
    return true;
}

static bool read_snapshot(ha_telemetry_snapshot_t *out)
{
    for (int tries = 0; tries < 4; tries++) {
        uint32_t s1 = snap_seq;
        if (s1 == 0u || (s1 & 1u) != 0u) {
            continue;
        }
        __dmb();
        *out = shared_snap;
        __dmb();
        uint32_t s2 = snap_seq;
        if (s1 == s2) {
            return true;
        }
    }
    return false;
}

static void set_mqtt_state(ha_mqtt_state_t next)
{
    mqtt_state = next;
    state_entered_ms = now_ms();
}

static void enter_backoff(const char *reason)
{
    if (reason) {
        snprintf(last_err_str, sizeof(last_err_str), "%s", reason);
        printf("[MQTT] %s -> retrying in %u ms\n", reason, (unsigned)HA_RECONNECT_DELAY_MS);
    }
    if (mqtt_client && mqtt_client_is_connected(mqtt_client)) {
        mqtt_disconnect(mqtt_client);
    }
    set_mqtt_state(MQTT_ST_BACKOFF);
}

// -------------------------------------------------------------------------
// Incoming MQTT Command Dispatch
// -------------------------------------------------------------------------

static void dispatch_mqtt_message(const char *topic, const char *payload)
{
    if (strcmp(topic, TOPIC_HA_STATUS) == 0) {
        if (strcmp(payload, "online") == 0) {
            printf("[MQTT] Home Assistant birth detected -> re-publishing discovery & state\n");
            ha_birth_republish = true;
        }
        return;
    }

    ha_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));

    if (strcmp(topic, "lit5v/cmd/btn/start") == 0) {
        cmd.type = HA_CMD_BTN_START;
    } else if (strcmp(topic, "lit5v/cmd/btn/stop") == 0) {
        cmd.type = HA_CMD_BTN_STOP;
    } else if (strcmp(topic, "lit5v/cmd/btn/cue") == 0) {
        cmd.type = HA_CMD_BTN_CUE;
    } else if (strcmp(topic, "lit5v/cmd/btn/speed") == 0) {
        cmd.type = HA_CMD_BTN_SPEED;
    } else if (strcmp(topic, "lit5v/cmd/btn/repeat") == 0) {
        cmd.type = HA_CMD_BTN_REPEAT;
    } else if (strcmp(topic, "lit5v/cmd/panic_stop") == 0) {
        cmd.type = HA_CMD_PANIC_STOP;
    } else if (strcmp(topic, "lit5v/cmd/save_ratio") == 0) {
        cmd.type = HA_CMD_SAVE_RATIO;
    } else if (strcmp(topic, "lit5v/cmd/speed") == 0) {
        if (strncmp(payload, "45", 2) == 0) {
            cmd.type = HA_CMD_SET_SPEED;
            cmd.arg_int = (int32_t)TURNTABLE_SPEED_45;
        } else if (strncmp(payload, "33", 2) == 0) {
            cmd.type = HA_CMD_SET_SPEED;
            cmd.arg_int = (int32_t)TURNTABLE_SPEED_33;
        } else {
            printf("[MQTT] Ignoring invalid speed payload: '%s'\n", payload);
            return;
        }
    } else if (strcmp(topic, "lit5v/cmd/repeat") == 0) {
        if (strcmp(payload, "ON") == 0 || strcmp(payload, "1") == 0) {
            cmd.type = HA_CMD_SET_REPEAT;
            cmd.arg_int = 1;
        } else if (strcmp(payload, "OFF") == 0 || strcmp(payload, "0") == 0) {
            cmd.type = HA_CMD_SET_REPEAT;
            cmd.arg_int = 0;
        } else {
            printf("[MQTT] Ignoring invalid repeat payload: '%s'\n", payload);
            return;
        }
    } else if (strcmp(topic, "lit5v/cmd/ratio") == 0) {
        char *endp = NULL;
        float val = strtof(payload, &endp);
        if (endp == payload || isnan(val) || val < HA_RATIO_MIN || val > HA_RATIO_MAX) {
            printf("[MQTT] Ignoring out-of-range ratio payload: '%s'\n", payload);
            return;
        }
        cmd.type = HA_CMD_SET_RATIO;
        cmd.arg_float = val;
    } else {
        return;
    }

    if (!push_command(&cmd)) {
        printf("[MQTT] WARNING: Command ring full, dropped topic '%s'\n", topic);
    }
}

static void mqtt_inpub_cb(void *arg, const char *topic, u32_t tot_len)
{
    (void)arg;
    snprintf(rx_topic, sizeof(rx_topic), "%s", topic ? topic : "");
    rx_payload_len = 0;
    rx_payload[0] = '\0';
    rx_dispatched = false;

    if (tot_len == 0) {
        rx_dispatched = true;
        dispatch_mqtt_message(rx_topic, "");
    }
}

static void mqtt_indata_cb(void *arg, const u8_t *data, u16_t len, u8_t flags)
{
    (void)arg;
    if (len > 0 && data != NULL) {
        size_t space = (sizeof(rx_payload) - 1u) - rx_payload_len;
        size_t copy_len = (len < space) ? len : space;
        if (copy_len > 0) {
            memcpy(&rx_payload[rx_payload_len], data, copy_len);
            rx_payload_len += copy_len;
            rx_payload[rx_payload_len] = '\0';
        }
    }

    if ((flags & MQTT_DATA_FLAG_LAST) && !rx_dispatched) {
        rx_dispatched = true;
        dispatch_mqtt_message(rx_topic, rx_payload);
    }
}

// -------------------------------------------------------------------------
// Home Assistant MQTT Auto-Discovery Payloads (15 Entities, No OTA)
// -------------------------------------------------------------------------

static bool format_discovery_entry(int idx, char *topic_buf, size_t topic_sz,
                                   char *payload_buf, size_t payload_sz)
{
    int tlen = 0;
    int plen = 0;

    switch (idx) {
    // --- Virtual Hardware Buttons (5) ---
    case 0:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/button/lit5v/btn_start/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Start\",\"uniq_id\":\"lit5v_btn_start\","
            "\"cmd_t\":\"lit5v/cmd/btn/start\",\"pl_prs\":\"PRESS\",\"ic\":\"mdi:play\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 1:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/button/lit5v/btn_stop/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Stop\",\"uniq_id\":\"lit5v_btn_stop\","
            "\"cmd_t\":\"lit5v/cmd/btn/stop\",\"pl_prs\":\"PRESS\",\"ic\":\"mdi:stop\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 2:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/button/lit5v/btn_cue/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Cue / Lift\",\"uniq_id\":\"lit5v_btn_cue\","
            "\"cmd_t\":\"lit5v/cmd/btn/cue\",\"pl_prs\":\"PRESS\",\"ic\":\"mdi:arrow-up-down\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 3:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/button/lit5v/btn_speed/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Speed\",\"uniq_id\":\"lit5v_btn_speed\","
            "\"cmd_t\":\"lit5v/cmd/btn/speed\",\"pl_prs\":\"PRESS\",\"ic\":\"mdi:speedometer\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 4:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/button/lit5v/btn_repeat/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Repeat\",\"uniq_id\":\"lit5v_btn_repeat\","
            "\"cmd_t\":\"lit5v/cmd/btn/repeat\",\"pl_prs\":\"PRESS\",\"ic\":\"mdi:repeat\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;

    // --- Additional Controls (5) ---
    case 5:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/button/lit5v/panic_stop/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Panic Stop (Return to Rest)\",\"uniq_id\":\"lit5v_panic_stop\","
            "\"cmd_t\":\"lit5v/cmd/panic_stop\",\"pl_prs\":\"PRESS\",\"ic\":\"mdi:stop-circle-outline\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 6:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/select/lit5v/target_speed/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Target Speed\",\"uniq_id\":\"lit5v_target_speed\","
            "\"cmd_t\":\"lit5v/cmd/speed\",\"stat_t\":\"" TOPIC_STATE "\","
            "\"val_tpl\":\"{{ value_json.speed }}\","
            "\"ops\":[\"33 1/3 RPM\",\"45 RPM\"],\"ic\":\"mdi:record-player\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 7:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/switch/lit5v/repeat_mode/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Repeat Mode\",\"uniq_id\":\"lit5v_repeat_mode\","
            "\"cmd_t\":\"lit5v/cmd/repeat\",\"stat_t\":\"" TOPIC_STATE "\","
            "\"val_tpl\":\"{{ value_json.repeat }}\",\"pl_on\":\"ON\",\"pl_off\":\"OFF\","
            "\"ic\":\"mdi:repeat\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 8:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/number/lit5v/reduction_ratio/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Motor Reduction Ratio\",\"uniq_id\":\"lit5v_reduction_ratio\","
            "\"cmd_t\":\"lit5v/cmd/ratio\",\"stat_t\":\"" TOPIC_STATE "\","
            "\"val_tpl\":\"{{ value_json.ratio }}\","
            "\"min\":30.0,\"max\":55.0,\"step\":0.01,\"mode\":\"box\","
            "\"ent_cat\":\"config\",\"ic\":\"mdi:tune\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 9:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/button/lit5v/save_ratio/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Save Ratio to Flash\",\"uniq_id\":\"lit5v_save_ratio\","
            "\"cmd_t\":\"lit5v/cmd/save_ratio\",\"pl_prs\":\"PRESS\","
            "\"ent_cat\":\"config\",\"ic\":\"mdi:content-save\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;

    // --- Status & Telemetry Sensors (5) ---
    case 10:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/sensor/lit5v/tonearm_state/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Tonearm State\",\"uniq_id\":\"lit5v_tonearm_state\","
            "\"stat_t\":\"" TOPIC_STATE "\",\"val_tpl\":\"{{ value_json.state }}\","
            "\"dev_cla\":\"enum\","
            "\"ops\":[\"REST_DOWN\",\"REST_UP\",\"STARTING\",\"LIFT_RAISING\","
            "\"LIFT_LOWERING\",\"SEEK_LEADIN\",\"PLAYING\",\"CUED_UP\","
            "\"RETURNING_LIFT\",\"RETURNING_MOVE\",\"RETURNING_LOWER\","
            "\"REPEAT_SEEK\",\"FAULT\"],"
            "\"ic\":\"mdi:disc-player\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 11:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/sensor/lit5v/platter_rpm/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Platter RPM\",\"uniq_id\":\"lit5v_platter_rpm\","
            "\"stat_t\":\"" TOPIC_STATE "\",\"val_tpl\":\"{{ value_json.platter_rpm }}\","
            "\"unit_of_meas\":\"RPM\",\"stat_cla\":\"measurement\",\"sug_dsp_prc\":2,"
            "\"ic\":\"mdi:speedometer\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 12:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/binary_sensor/lit5v/fault/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Fault\",\"uniq_id\":\"lit5v_fault\","
            "\"stat_t\":\"" TOPIC_STATE "\",\"val_tpl\":\"{{ value_json.fault }}\","
            "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"dev_cla\":\"problem\","
            "\"json_attr_t\":\"" TOPIC_STATE "\","
            "\"json_attr_tpl\":\"{{ {'reason': value_json.fault_reason} | tojson }}\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 13:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/sensor/lit5v/firmware_version/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"Firmware Version\",\"uniq_id\":\"lit5v_firmware_version\","
            "\"stat_t\":\"" TOPIC_STATE "\",\"val_tpl\":\"{{ value_json.firmware }}\","
            "\"ent_cat\":\"diagnostic\",\"ic\":\"mdi:chip\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    case 14:
        tlen = snprintf(topic_buf, topic_sz, "homeassistant/sensor/lit5v/ip_address/config");
        plen = snprintf(payload_buf, payload_sz,
            "{\"name\":\"IP Address\",\"uniq_id\":\"lit5v_ip_address\","
            "\"stat_t\":\"" TOPIC_STATE "\",\"val_tpl\":\"{{ value_json.ip }}\","
            "\"ent_cat\":\"diagnostic\",\"ic\":\"mdi:ip-network\","
            HA_AVAIL_JSON "," HA_DEVICE_JSON "}");
        break;
    default:
        return false;
    }

    return (tlen > 0 && (size_t)tlen < topic_sz && plen > 0 && (size_t)plen < payload_sz);
}

static void publish_state_json(const ha_telemetry_snapshot_t *snap, const char *ip_str)
{
    char payload[320];
    const char *speed_str = (snap->target_speed == TURNTABLE_SPEED_45) ? "45 RPM" : "33 1/3 RPM";
    const char *repeat_str = snap->repeat_enabled ? "ON" : "OFF";
    const char *fault_str = (snap->state == FSM_STATE_FAULT) ? "ON" : "OFF";
    float rpm = snap->platter_enabled ? snap->platter_rpm : 0.0f;
    if (rpm < 0.0f || isnan(rpm)) rpm = 0.0f;

    int len = snprintf(payload, sizeof(payload),
        "{\"state\":\"%s\",\"speed\":\"%s\",\"platter_rpm\":%.2f,"
        "\"repeat\":\"%s\",\"fault\":\"%s\",\"fault_reason\":\"%s\","
        "\"ratio\":%.2f,\"firmware\":\"" LIT5V_FIRMWARE_VERSION "\",\"ip\":\"%s\"}",
        turntable_fsm_get_state_name(snap->state),
        speed_str,
        rpm,
        repeat_str,
        fault_str,
        snap->fault_reason[0] ? snap->fault_reason : "None",
        snap->reduction_ratio,
        ip_str ? ip_str : "0.0.0.0");

    if (len <= 0 || (size_t)len >= sizeof(payload)) {
        return;
    }

    err_t err = mqtt_publish(mqtt_client, TOPIC_STATE, payload, (u16_t)len, 0, 1, NULL, NULL);
    if (err == ERR_OK) {
        last_pub_snap = *snap;
        snprintf(last_pub_ip, sizeof(last_pub_ip), "%s", ip_str ? ip_str : "0.0.0.0");
        last_state_pub_ms = now_ms();
        state_published_once = true;
        force_state_publish = false;
    }
}

// -------------------------------------------------------------------------
// lwIP DNS & MQTT Callbacks
// -------------------------------------------------------------------------

static void dns_found_cb(const char *name, const ip_addr_t *ipaddr, void *arg)
{
    (void)name;
    (void)arg;
    if (ipaddr != NULL) {
        broker_ip = *ipaddr;
        dns_ok = true;
    } else {
        dns_ok = false;
    }
    dns_done = true;
}

static void mqtt_sub_cb(void *arg, err_t err)
{
    const char *topic = (const char *)arg;
    if (err != ERR_OK) {
        printf("[MQTT] Subscribe failed for '%s' (err=%d)\n", topic ? topic : "?", (int)err);
    }
}

static void mqtt_connection_cb(mqtt_client_t *client, void *arg, mqtt_connection_status_t status)
{
    (void)arg;
    if (status == MQTT_CONNECT_ACCEPTED) {
        snprintf(last_err_str, sizeof(last_err_str), "none");
        printf("[MQTT] Connected to broker %s\n", broker_desc);
        mqtt_set_inpub_callback(client, mqtt_inpub_cb, mqtt_indata_cb, NULL);

        // Publish retained "online" availability
        mqtt_publish(client, TOPIC_AVAILABILITY, "online", 6, 1, 1, NULL, NULL);

        // Subscribe to command wildcard and HA birth status
        mqtt_subscribe(client, TOPIC_CMD_WILDCARD, 0, mqtt_sub_cb, (void *)TOPIC_CMD_WILDCARD);
        mqtt_subscribe(client, TOPIC_HA_STATUS, 0, mqtt_sub_cb, (void *)TOPIC_HA_STATUS);

        discovery_idx = 0;
        last_disc_pub_ms = 0;
        state_published_once = false;
        force_state_publish = true;
        ha_birth_republish = false;
        set_mqtt_state(MQTT_ST_DISCOVERY);
    } else {
        if (mqtt_state != MQTT_ST_PAUSED) {
            snprintf(last_err_str, sizeof(last_err_str), "%s", mqtt_conn_status_name(status));
            printf("[MQTT] Connection closed/refused: %s\n", last_err_str);
            set_mqtt_state(MQTT_ST_BACKOFF);
        }
    }
}

static void start_mqtt_connect(void)
{
    if (!mqtt_client) {
        mqtt_client = mqtt_client_new();
        if (!mqtt_client) {
            enter_backoff("mqtt_client_new() failed");
            return;
        }
    }

    struct mqtt_connect_client_info_t ci;
    memset(&ci, 0, sizeof(ci));
    ci.client_id   = "lit5v_turntable";
    ci.client_user = (strlen(MQTT_USER) > 0) ? MQTT_USER : NULL;
    ci.client_pass = (strlen(MQTT_PASSWORD) > 0) ? MQTT_PASSWORD : NULL;
    ci.keep_alive  = 30;
    ci.will_topic  = TOPIC_AVAILABILITY;
    ci.will_msg    = "offline";
    ci.will_qos    = 1;
    ci.will_retain = 1;

    err_t err = mqtt_client_connect(mqtt_client, &broker_ip, (u16_t)MQTT_PORT,
                                    mqtt_connection_cb, NULL, &ci);
    if (err != ERR_OK) {
        printf("[MQTT] mqtt_client_connect() failed (err=%d)\n", (int)err);
        set_mqtt_state(MQTT_ST_BACKOFF);
        return;
    }

    set_mqtt_state(MQTT_ST_CONNECTING);
}

static void start_broker_resolve(void)
{
    if (ipaddr_aton(MQTT_HOST, &broker_ip)) {
        start_mqtt_connect();
        return;
    }

    dns_done = false;
    dns_ok = false;
    err_t err = dns_gethostbyname(MQTT_HOST, &broker_ip, dns_found_cb, NULL);
    if (err == ERR_OK) {
        start_mqtt_connect();
    } else if (err == ERR_INPROGRESS) {
        set_mqtt_state(MQTT_ST_DNS_WAIT);
    } else {
        enter_backoff("DNS lookup failed to start");
    }
}

// -------------------------------------------------------------------------
// Public API
// -------------------------------------------------------------------------

void ha_mqtt_init_ipc(void)
{
    cmd_head = 0;
    cmd_tail = 0;
    snap_seq = 0;
    memset(&shared_snap, 0, sizeof(shared_snap));
    snprintf(shared_snap.fault_reason, sizeof(shared_snap.fault_reason), "None");
}

void ha_mqtt_init(void)
{
    if (strlen(MQTT_HOST) == 0) {
        snprintf(broker_desc, sizeof(broker_desc), "disabled");
        set_mqtt_state(MQTT_ST_DISABLED);
        printf("[MQTT] Disabled (MQTT_HOST not configured in .env.ota)\n");
        return;
    }

    snprintf(broker_desc, sizeof(broker_desc), "%s:%u", MQTT_HOST, (unsigned)MQTT_PORT);
    printf("[MQTT] Enabled for Home Assistant broker %s\n", broker_desc);
    set_mqtt_state(MQTT_ST_WAIT_WIFI);
}

void ha_mqtt_poll(void)
{
    if (mqtt_state == MQTT_ST_DISABLED || mqtt_state == MQTT_ST_PAUSED) {
        return;
    }

    uint32_t t = now_ms();

    // If Wi-Fi dropped, cleanly tear down MQTT and wait for reconnect
    if (!wireless_serial_is_wifi_connected()) {
        if (mqtt_state != MQTT_ST_WAIT_WIFI) {
            if (mqtt_client && mqtt_client_is_connected(mqtt_client)) {
                mqtt_disconnect(mqtt_client);
            }
            set_mqtt_state(MQTT_ST_WAIT_WIFI);
        }
        return;
    }

    switch (mqtt_state) {
    case MQTT_ST_WAIT_WIFI:
        start_broker_resolve();
        break;

    case MQTT_ST_DNS_WAIT:
        if (dns_done) {
            if (dns_ok) {
                start_mqtt_connect();
            } else {
                enter_backoff("DNS lookup failed");
            }
        } else if ((t - state_entered_ms) >= HA_DNS_TIMEOUT_MS) {
            enter_backoff("DNS lookup timed out");
        }
        break;

    case MQTT_ST_CONNECTING:
        if ((t - state_entered_ms) >= HA_CONNECT_TIMEOUT_MS) {
            enter_backoff("Broker connect timed out");
        }
        break;

    case MQTT_ST_DISCOVERY:
        if (!mqtt_client || !mqtt_client_is_connected(mqtt_client)) {
            enter_backoff("Disconnected during discovery");
            break;
        }
        if (last_disc_pub_ms == 0 || (t - last_disc_pub_ms) >= HA_DISCOVERY_PACE_MS) {
            char topic_buf[96];
            char payload_buf[768];
            if (format_discovery_entry(discovery_idx, topic_buf, sizeof(topic_buf),
                                       payload_buf, sizeof(payload_buf))) {
                err_t err = mqtt_publish(mqtt_client, topic_buf, payload_buf,
                                         (u16_t)strlen(payload_buf), 0, 1, NULL, NULL);
                if (err == ERR_OK) {
                    discovery_idx++;
                    last_disc_pub_ms = t;
                    if (discovery_idx >= HA_DISCOVERY_COUNT) {
                        printf("[MQTT] Published %d/%d Home Assistant discovery configs\n",
                               HA_DISCOVERY_COUNT, HA_DISCOVERY_COUNT);
                        force_state_publish = true;
                        set_mqtt_state(MQTT_ST_ONLINE);
                    }
                } else {
                    // Wait one more pace interval if ringbuf is temporarily full
                    last_disc_pub_ms = t;
                }
            } else {
                discovery_idx++;
                last_disc_pub_ms = t;
            }
        }
        break;

    case MQTT_ST_ONLINE:
        if (!mqtt_client || !mqtt_client_is_connected(mqtt_client)) {
            enter_backoff("Lost broker connection");
            break;
        }

        if (ha_birth_republish) {
            ha_birth_republish = false;
            mqtt_publish(mqtt_client, TOPIC_AVAILABILITY, "online", 6, 1, 1, NULL, NULL);
            discovery_idx = 0;
            last_disc_pub_ms = 0;
            force_state_publish = true;
            set_mqtt_state(MQTT_ST_DISCOVERY);
            break;
        }

        {
            ha_telemetry_snapshot_t snap;
            if (!read_snapshot(&snap)) {
                break;
            }
            const char *ip_str = wireless_serial_get_ip();

            bool discrete_changed =
                !state_published_once ||
                force_state_publish ||
                (snap.state != last_pub_snap.state) ||
                (snap.target_speed != last_pub_snap.target_speed) ||
                (snap.repeat_enabled != last_pub_snap.repeat_enabled) ||
                (snap.platter_enabled != last_pub_snap.platter_enabled) ||
                (fabsf(snap.reduction_ratio - last_pub_snap.reduction_ratio) >= 0.005f) ||
                (strcmp(snap.fault_reason, last_pub_snap.fault_reason) != 0) ||
                (strcmp(ip_str, last_pub_ip) != 0);

            bool rpm_due = snap.platter_enabled &&
                           ((t - last_state_pub_ms) >= HA_RPM_PUBLISH_MS);

            bool heartbeat_due = (t - last_state_pub_ms) >= HA_IDLE_HEARTBEAT_MS;

            if (discrete_changed || rpm_due || heartbeat_due) {
                publish_state_json(&snap, ip_str);
            }
        }
        break;

    case MQTT_ST_BACKOFF:
        if ((t - state_entered_ms) >= HA_RECONNECT_DELAY_MS) {
            start_broker_resolve();
        }
        break;

    default:
        break;
    }
}

void ha_mqtt_disconnect(void)
{
    if (mqtt_state == MQTT_ST_DISABLED) {
        return;
    }

    set_mqtt_state(MQTT_ST_PAUSED);

    if (mqtt_client && mqtt_client_is_connected(mqtt_client)) {
        printf("[MQTT] Publishing offline availability and disconnecting for OTA...\n");
        mqtt_publish(mqtt_client, TOPIC_AVAILABILITY, "offline", 7, 1, 1, NULL, NULL);
        for (int i = 0; i < 10; i++) {
            cyw43_arch_poll();
            sleep_ms(5);
        }
        mqtt_disconnect(mqtt_client);
        cyw43_arch_poll();
    }
}

void ha_mqtt_resume(void)
{
    if (mqtt_state == MQTT_ST_PAUSED) {
        set_mqtt_state(MQTT_ST_WAIT_WIFI);
    }
}

void ha_mqtt_update_snapshot(const ha_telemetry_snapshot_t *snap)
{
    if (!snap) return;
    snap_seq++;
    __dmb();
    shared_snap = *snap;
    __dmb();
    snap_seq++;
}

bool ha_mqtt_pop_command(ha_cmd_t *cmd)
{
    if (!cmd) return false;
    uint32_t h = cmd_head;
    uint32_t t = cmd_tail;
    __dmb();
    if (h == t) {
        return false;
    }
    *cmd = cmd_ring[t & HA_CMD_RING_MASK];
    __dmb();
    cmd_tail = t + 1u;
    return true;
}

bool ha_mqtt_is_enabled(void)
{
    return mqtt_state != MQTT_ST_DISABLED;
}

bool ha_mqtt_is_connected(void)
{
    return (mqtt_state == MQTT_ST_ONLINE || mqtt_state == MQTT_ST_DISCOVERY) &&
           mqtt_client != NULL && mqtt_client_is_connected(mqtt_client);
}

const char *ha_mqtt_get_broker(void)
{
    return broker_desc;
}

const char *ha_mqtt_get_status_str(void)
{
    switch (mqtt_state) {
    case MQTT_ST_DISABLED:    return "DISABLED";
    case MQTT_ST_WAIT_WIFI:   return "WAIT_WIFI";
    case MQTT_ST_DNS_WAIT:    return "DNS_LOOKUP";
    case MQTT_ST_CONNECTING:  return "CONNECTING";
    case MQTT_ST_SUBSCRIBING: return "SUBSCRIBING";
    case MQTT_ST_DISCOVERY:   return "DISCOVERY";
    case MQTT_ST_ONLINE:      return "CONNECTED";
    case MQTT_ST_BACKOFF:     return "RECONNECTING";
    case MQTT_ST_PAUSED:      return "PAUSED";
    default:                  return "UNKNOWN";
    }
}

const char *ha_mqtt_get_last_error(void)
{
    return last_err_str;
}

#endif // LIT5V_ENABLE_OTA && !PICO_RP2040
