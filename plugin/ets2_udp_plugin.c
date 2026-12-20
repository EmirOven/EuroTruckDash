/*
 * EuroTruckDash SCS Telemetry SDK -> UDP plugin (Windows x64 / Proton).
 *
 * Sends exact ETDT v1 (56 bytes, ~20 Hz) and ETDJ v1 (140 bytes, ~1 Hz / on change)
 * packets directly to EuroTruckDash over UDP (default 172.16.42.1:25555).
 *
 * Optional config file next to the DLL: eurotruckdash.ini
 *   host=172.16.42.1
 *   port=25555
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scssdk_telemetry.h"
#include "eurotrucks2/scssdk_eut2.h"
#include "eurotrucks2/scssdk_telemetry_eut2.h"
#include "common/scssdk_telemetry_common_channels.h"
#include "common/scssdk_telemetry_common_configs.h"
#include "common/scssdk_telemetry_truck_common_channels.h"
#include "common/scssdk_telemetry_job_common_channels.h"

/* Exact packet definitions matching src/telemetry.h */
#define TELEMETRY_MAGIC     "ETDT"
#define TELEMETRY_JOB_MAGIC "ETDJ"
#define TELEMETRY_VERSION   1

#define TEL_FLAG_BLINKER_LEFT   (1u << 0)
#define TEL_FLAG_BLINKER_RIGHT  (1u << 1)
#define TEL_FLAG_PARK_BRAKE     (1u << 2)
#define TEL_FLAG_CRUISE_ON      (1u << 3)
#define TEL_FLAG_ACC_ON         (1u << 4)
#define TEL_FLAG_LANE_ASSIST    (1u << 5)
#define TEL_FLAG_LIGHTS_LOW     (1u << 6)
#define TEL_FLAG_LIGHTS_HIGH    (1u << 7)
#define TEL_FLAG_BEACON         (1u << 8)
#define TEL_FLAG_HAZARD         (1u << 9)
#define TEL_FLAG_RETARDER       (1u << 10)
#define TEL_FLAG_DIFF_LOCK      (1u << 11)
#define TEL_FLAG_LIFT_AXLE      (1u << 12)
#define TEL_FLAG_WARNING        (1u << 13)

typedef struct __attribute__((packed)) {
    char     magic[4];
    uint8_t  version;
    uint8_t  nav_maneuver;
    int8_t   gear;
    uint8_t  fuel_pct;
    uint16_t speed_kmh;
    uint16_t rpm;
    uint16_t rpm_max;
    uint16_t cruise_speed_kmh;
    uint16_t game_time_min;
    uint16_t eta_min;
    uint16_t rest_min;
    uint16_t avg_fuel_x10;
    uint32_t flags;
    int32_t  trip_km;
    int32_t  range_km;
    uint32_t nav_dist_m;
    float    truck_x;
    float    truck_z;
    float    heading_deg;
    uint32_t context_action;
} telemetry_packet_t;

typedef struct __attribute__((packed)) {
    char     magic[4];
    uint8_t  version;
    uint8_t  active;
    uint8_t  cargo_damage_pct;
    uint8_t  reserved;
    uint32_t income;
    uint32_t mass_kg;
    uint32_t planned_km;
    uint32_t remaining_km;
    uint32_t deadline_min;
    char     cargo[32];
    char     source[32];
    char     dest[32];
    char     market[16];
} telemetry_job_packet_t;

static_assert(sizeof(telemetry_packet_t) == 56, "telemetry_packet_t must be 56 bytes");
static_assert(sizeof(telemetry_job_packet_t) == 140, "telemetry_job_packet_t must be 140 bytes");

typedef struct {
    SOCKET sock;
    struct sockaddr_in dst;
    bool wsa_ready;
    DWORD last_tel_ms;
    DWORD last_job_ms;

    /* Truck config */
    float fuel_capacity;
    float rpm_limit;

    /* Live channels */
    float speed_ms;
    float rpm;
    int32_t gear;
    float fuel_l;
    float fuel_avg_l_per_km;
    float fuel_range_km;
    float cruise_ms;
    float odometer_km;
    float odometer_start_km;
    bool odometer_started;
    float nav_dist_m;
    float nav_time_s;
    uint32_t game_time_total_min;
    int32_t rest_stop_min;

    bool blinker_left;
    bool blinker_right;
    bool park_brake;
    bool lights_low;
    bool lights_high;
    bool beacon;
    bool hazard;
    uint32_t retarder_level;
    bool diff_lock;
    bool warn_fuel;
    bool warn_air;
    bool warn_air_emg;
    bool warn_oil;
    bool warn_water;
    bool warn_battery;
    bool warn_adblue;

    float truck_x;
    float truck_z;
    float heading_norm;

    /* Job info */
    bool job_active;
    bool job_dirty;
    float cargo_damage;
    uint32_t job_income;
    float job_mass_kg;
    uint32_t job_planned_km;
    uint32_t job_delivery_time_min;
    char job_cargo[32];
    char job_source[32];
    char job_dest[32];
    char job_market[16];
} plugin_state_t;

static plugin_state_t g_state;
static scs_log_t g_log = NULL;

static void copy_upper(char *dst, size_t dst_len, const char *src) {
    size_t i = 0;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    for (; src[i] != '\0' && i + 1 < dst_len; i++) {
        char c = src[i];
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 32);
        }
        dst[i] = c;
    }
    dst[i] = '\0';
}

static void load_config(char *host_out, size_t host_len, int *port_out) {
    snprintf(host_out, host_len, "172.16.42.1");
    *port_out = 25555;

    char path[MAX_PATH];
    HMODULE mod = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(uintptr_t)&load_config, &mod)) {
        return;
    }
    DWORD n = GetModuleFileNameA(mod, path, sizeof(path));
    if (n == 0 || n >= sizeof(path)) {
        return;
    }
    char *slash = strrchr(path, '\\');
    if (!slash) {
        return;
    }
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "eurotruckdash.ini");

    FILE *fp = fopen(path, "r");
    if (!fp) {
        return;
    }
    char line[160];
    while (fgets(line, sizeof(line), fp)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (strncmp(line, "host=", 5) == 0 && line[5] != '\0') {
            snprintf(host_out, host_len, "%s", line + 5);
        } else if (strncmp(line, "port=", 5) == 0) {
            int p = atoi(line + 5);
            if (p > 0 && p < 65536) {
                *port_out = p;
            }
        }
    }
    fclose(fp);
}

static void send_telemetry_packet(void) {
    if (g_state.sock == INVALID_SOCKET) {
        return;
    }

    telemetry_packet_t pkt;
    memset(&pkt, 0, sizeof(pkt));
    memcpy(pkt.magic, TELEMETRY_MAGIC, 4);
    pkt.version = TELEMETRY_VERSION;

    int g = g_state.gear;
    if (g < -128) g = -128;
    if (g > 127) g = 127;
    pkt.gear = (int8_t)g;

    if (g_state.fuel_capacity > 1.0f) {
        int pct = (int)((g_state.fuel_l / g_state.fuel_capacity) * 100.0f + 0.5f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        pkt.fuel_pct = (uint8_t)pct;
    } else {
        pkt.fuel_pct = 255;
    }

    float spd = fabsf(g_state.speed_ms) * 3.6f;
    pkt.speed_kmh = (uint16_t)(spd > 999.0f ? 999 : (spd + 0.5f));

    float rpm = g_state.rpm < 0.0f ? 0.0f : g_state.rpm;
    pkt.rpm = (uint16_t)(rpm > 10000.0f ? 10000 : (rpm + 0.5f));
    pkt.rpm_max = (uint16_t)(g_state.rpm_limit > 100.0f ? g_state.rpm_limit : 2500.0f);

    float cc = fabsf(g_state.cruise_ms) * 3.6f;
    pkt.cruise_speed_kmh = (uint16_t)(cc > 0.5f ? (cc + 0.5f) : 0.0f);

    pkt.game_time_min = (uint16_t)(g_state.game_time_total_min % 1440u);

    if (g_state.nav_time_s > 0.0f) {
        uint32_t m = (uint32_t)(g_state.nav_time_s / 60.0f + 0.5f);
        pkt.eta_min = (uint16_t)(m > 65534u ? 65534u : m);
    } else {
        pkt.eta_min = 0xFFFFu;
    }

    if (g_state.rest_stop_min >= 0) {
        uint32_t rm = (uint32_t)g_state.rest_stop_min;
        pkt.rest_min = (uint16_t)(rm > 65534u ? 65534u : rm);
    } else {
        pkt.rest_min = 0xFFFFu;
    }

    if (g_state.fuel_avg_l_per_km > 0.001f) {
        float l100 = g_state.fuel_avg_l_per_km * 100.0f;
        uint32_t x10 = (uint32_t)(l100 * 10.0f + 0.5f);
        pkt.avg_fuel_x10 = (uint16_t)(x10 > 65534u ? 65534u : x10);
    } else {
        pkt.avg_fuel_x10 = 0xFFFFu;
    }

    uint32_t flags = 0;
    if (g_state.blinker_left)       flags |= TEL_FLAG_BLINKER_LEFT;
    if (g_state.blinker_right)      flags |= TEL_FLAG_BLINKER_RIGHT;
    if (g_state.park_brake)         flags |= TEL_FLAG_PARK_BRAKE;
    if (g_state.cruise_ms > 0.5f)   flags |= TEL_FLAG_CRUISE_ON;
    if (g_state.lights_low)         flags |= TEL_FLAG_LIGHTS_LOW;
    if (g_state.lights_high)        flags |= TEL_FLAG_LIGHTS_HIGH;
    if (g_state.beacon)             flags |= TEL_FLAG_BEACON;
    if (g_state.hazard)             flags |= TEL_FLAG_HAZARD;
    if (g_state.retarder_level > 0) flags |= TEL_FLAG_RETARDER;
    if (g_state.diff_lock)          flags |= TEL_FLAG_DIFF_LOCK;
    if (g_state.warn_fuel || g_state.warn_air || g_state.warn_air_emg ||
        g_state.warn_oil || g_state.warn_water || g_state.warn_battery ||
        g_state.warn_adblue) {
        flags |= TEL_FLAG_WARNING;
    }
    pkt.flags = flags;

    if (g_state.odometer_started && g_state.odometer_km >= g_state.odometer_start_km) {
        pkt.trip_km = (int32_t)(g_state.odometer_km - g_state.odometer_start_km);
    } else {
        pkt.trip_km = -1;
    }

    pkt.range_km = (g_state.fuel_range_km >= 0.0f) ? (int32_t)(g_state.fuel_range_km + 0.5f) : -1;
    pkt.nav_dist_m = (g_state.nav_dist_m > 0.0f) ? (uint32_t)g_state.nav_dist_m : 0u;
    pkt.truck_x = g_state.truck_x;
    pkt.truck_z = g_state.truck_z;
    pkt.heading_deg = g_state.heading_norm * 360.0f;

    (void)sendto(g_state.sock, (const char *)&pkt, (int)sizeof(pkt), 0,
                 (const struct sockaddr *)&g_state.dst, (int)sizeof(g_state.dst));
}

static void send_job_packet(void) {
    if (g_state.sock == INVALID_SOCKET) {
        return;
    }

    telemetry_job_packet_t pkt;
    memset(&pkt, 0, sizeof(pkt));
    memcpy(pkt.magic, TELEMETRY_JOB_MAGIC, 4);
    pkt.version = TELEMETRY_VERSION;
    pkt.active = g_state.job_active ? 1u : 0u;

    int dmg = (int)(g_state.cargo_damage * 100.0f + 0.5f);
    if (dmg < 0) dmg = 0;
    if (dmg > 100) dmg = 100;
    pkt.cargo_damage_pct = (uint8_t)dmg;

    pkt.income = g_state.job_income;
    pkt.mass_kg = (g_state.job_mass_kg > 0.0f) ? (uint32_t)(g_state.job_mass_kg + 0.5f) : 0u;
    pkt.planned_km = g_state.job_planned_km;
    pkt.remaining_km = (g_state.nav_dist_m > 0.0f) ? (uint32_t)(g_state.nav_dist_m / 1000.0f + 0.5f) : 0u;

    if (g_state.job_active && g_state.job_delivery_time_min > g_state.game_time_total_min) {
        pkt.deadline_min = g_state.job_delivery_time_min - g_state.game_time_total_min;
    } else if (g_state.job_active && g_state.job_delivery_time_min > 0) {
        pkt.deadline_min = 0;
    } else {
        pkt.deadline_min = 0xFFFFFFFFu;
    }

    memcpy(pkt.cargo, g_state.job_cargo, sizeof(pkt.cargo));
    memcpy(pkt.source, g_state.job_source, sizeof(pkt.source));
    memcpy(pkt.dest, g_state.job_dest, sizeof(pkt.dest));
    memcpy(pkt.market, g_state.job_market, sizeof(pkt.market));

    (void)sendto(g_state.sock, (const char *)&pkt, (int)sizeof(pkt), 0,
                 (const struct sockaddr *)&g_state.dst, (int)sizeof(g_state.dst));
}

/* ---- Channel callbacks ---- */

static void ch_float(const scs_string_t name, const scs_u32_t idx,
                     const scs_value_t *value, const scs_context_t ctx) {
    (void)name; (void)idx;
    if (value && value->type == SCS_VALUE_TYPE_float && ctx) {
        *(float *)ctx = value->value_float.value;
    }
}

static void ch_odometer(const scs_string_t name, const scs_u32_t idx,
                        const scs_value_t *value, const scs_context_t ctx) {
    (void)name; (void)idx; (void)ctx;
    if (value && value->type == SCS_VALUE_TYPE_float) {
        g_state.odometer_km = value->value_float.value;
        if (!g_state.odometer_started && g_state.odometer_km > 0.0f) {
            g_state.odometer_start_km = g_state.odometer_km;
            g_state.odometer_started = true;
        }
    }
}

static void ch_s32(const scs_string_t name, const scs_u32_t idx,
                   const scs_value_t *value, const scs_context_t ctx) {
    (void)name; (void)idx;
    if (value && value->type == SCS_VALUE_TYPE_s32 && ctx) {
        *(int32_t *)ctx = value->value_s32.value;
    }
}

static void ch_u32(const scs_string_t name, const scs_u32_t idx,
                   const scs_value_t *value, const scs_context_t ctx) {
    (void)name; (void)idx;
    if (value && value->type == SCS_VALUE_TYPE_u32 && ctx) {
        *(uint32_t *)ctx = value->value_u32.value;
    }
}

static void ch_bool(const scs_string_t name, const scs_u32_t idx,
                    const scs_value_t *value, const scs_context_t ctx) {
    (void)name; (void)idx;
    if (value && value->type == SCS_VALUE_TYPE_bool && ctx) {
        *(bool *)ctx = (value->value_bool.value != 0);
    }
}

static void ch_placement(const scs_string_t name, const scs_u32_t idx,
                         const scs_value_t *value, const scs_context_t ctx) {
    (void)name; (void)idx; (void)ctx;
    if (value && value->type == SCS_VALUE_TYPE_dplacement) {
        g_state.truck_x = (float)value->value_dplacement.position.x;
        g_state.truck_z = (float)value->value_dplacement.position.z;
        g_state.heading_norm = value->value_dplacement.orientation.heading;
    }
}

/* ---- Configuration callback ---- */

static void on_configuration(const scs_event_t event, const void *event_info,
                             const scs_context_t ctx) {
    (void)event; (void)ctx;
    const scs_telemetry_configuration_t *cfg = (const scs_telemetry_configuration_t *)event_info;
    if (!cfg || !cfg->id) {
        return;
    }

    if (strcmp(cfg->id, SCS_TELEMETRY_CONFIG_truck) == 0) {
        for (const scs_named_value_t *a = cfg->attributes; a && a->name; a++) {
            if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_fuel_capacity) == 0 &&
                a->value.type == SCS_VALUE_TYPE_float) {
                g_state.fuel_capacity = a->value.value_float.value;
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_rpm_limit) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_float) {
                g_state.rpm_limit = a->value.value_float.value;
            }
        }
    } else if (strcmp(cfg->id, SCS_TELEMETRY_CONFIG_job) == 0) {
        char src_city[32] = "", src_comp[32] = "";
        char dst_city[32] = "", dst_comp[32] = "";
        bool has_any = false;

        g_state.job_income = 0;
        g_state.job_mass_kg = 0.0f;
        g_state.job_planned_km = 0;
        g_state.job_delivery_time_min = 0;
        g_state.job_cargo[0] = '\0';
        g_state.job_source[0] = '\0';
        g_state.job_dest[0] = '\0';
        g_state.job_market[0] = '\0';

        for (const scs_named_value_t *a = cfg->attributes; a && a->name; a++) {
            if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_cargo) == 0 &&
                a->value.type == SCS_VALUE_TYPE_string) {
                copy_upper(g_state.job_cargo, sizeof(g_state.job_cargo), a->value.value_string.value);
                if (g_state.job_cargo[0]) has_any = true;
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_source_city) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_string) {
                copy_upper(src_city, sizeof(src_city), a->value.value_string.value);
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_source_company) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_string) {
                copy_upper(src_comp, sizeof(src_comp), a->value.value_string.value);
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_destination_city) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_string) {
                copy_upper(dst_city, sizeof(dst_city), a->value.value_string.value);
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_destination_company) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_string) {
                copy_upper(dst_comp, sizeof(dst_comp), a->value.value_string.value);
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_job_market) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_string) {
                copy_upper(g_state.job_market, sizeof(g_state.job_market), a->value.value_string.value);
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_income) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_u64) {
                g_state.job_income = (uint32_t)a->value.value_u64.value;
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_cargo_mass) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_float) {
                g_state.job_mass_kg = a->value.value_float.value;
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_planned_distance_km) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_u32) {
                g_state.job_planned_km = a->value.value_u32.value;
            } else if (strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_delivery_time) == 0 &&
                       a->value.type == SCS_VALUE_TYPE_u32) {
                g_state.job_delivery_time_min = a->value.value_u32.value;
            }
        }

        if (src_city[0] && src_comp[0]) {
            snprintf(g_state.job_source, sizeof(g_state.job_source), "%s / %s", src_city, src_comp);
        } else {
            snprintf(g_state.job_source, sizeof(g_state.job_source), "%s", src_city[0] ? src_city : src_comp);
        }
        if (dst_city[0] && dst_comp[0]) {
            snprintf(g_state.job_dest, sizeof(g_state.job_dest), "%s / %s", dst_city, dst_comp);
        } else {
            snprintf(g_state.job_dest, sizeof(g_state.job_dest), "%s", dst_city[0] ? dst_city : dst_comp);
        }

        g_state.job_active = has_any;
        g_state.job_dirty = true;
    }
}

/* ---- Frame end callback (~20 Hz telemetry, ~1 Hz job) ---- */

static void on_frame_end(const scs_event_t event, const void *event_info,
                         const scs_context_t ctx) {
    (void)event; (void)event_info; (void)ctx;
    DWORD now = GetTickCount();
    if (now - g_state.last_tel_ms >= 50) {
        g_state.last_tel_ms = now;
        send_telemetry_packet();
    }
    if (g_state.job_dirty || (now - g_state.last_job_ms >= 1000)) {
        g_state.job_dirty = false;
        g_state.last_job_ms = now;
        send_job_packet();
    }
}

/* ---- SCS SDK entry points ---- */

extern "C" __declspec(dllexport) SCSAPI_RESULT scs_telemetry_init(const scs_u32_t version,
                                                                 const scs_telemetry_init_params_t *const params) {
    if (version != SCS_TELEMETRY_VERSION_1_01 && version != SCS_TELEMETRY_VERSION_1_00) {
        return SCS_RESULT_unsupported;
    }

    const scs_telemetry_init_params_v100_t *p = (const scs_telemetry_init_params_v100_t *)params;
    g_log = p->common.log;

    memset(&g_state, 0, sizeof(g_state));
    g_state.sock = INVALID_SOCKET;
    g_state.rest_stop_min = -1;
    g_state.fuel_range_km = -1.0f;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        g_state.wsa_ready = true;
    }

    char host[64];
    int port = 25555;
    load_config(host, sizeof(host), &port);

    g_state.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_state.sock != INVALID_SOCKET) {
        memset(&g_state.dst, 0, sizeof(g_state.dst));
        g_state.dst.sin_family = AF_INET;
        g_state.dst.sin_port = htons((u_short)port);
        g_state.dst.sin_addr.s_addr = inet_addr(host);
    }

    if (g_log) {
        char msg[160];
        snprintf(msg, sizeof(msg), "[EuroTruckDash] streaming UDP telemetry to %s:%d", host, port);
        g_log(SCS_LOG_TYPE_message, msg);
    }

    p->register_for_event(SCS_TELEMETRY_EVENT_configuration, on_configuration, NULL);
    p->register_for_event(SCS_TELEMETRY_EVENT_frame_end, on_frame_end, NULL);

    /* Core truck channels */
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_speed, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.speed_ms);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_engine_rpm, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.rpm);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_displayed_gear, SCS_U32_NIL, SCS_VALUE_TYPE_s32, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_s32, &g_state.gear);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_fuel, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.fuel_l);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_fuel_average_consumption, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.fuel_avg_l_per_km);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_fuel_range, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.fuel_range_km);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_cruise_control, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.cruise_ms);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_odometer, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_odometer, NULL);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_navigation_distance, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.nav_dist_m);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_navigation_time, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.nav_time_s);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_world_placement, SCS_U32_NIL, SCS_VALUE_TYPE_dplacement, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_placement, NULL);

    /* Time & rest */
    p->register_for_channel(SCS_TELEMETRY_CHANNEL_game_time, SCS_U32_NIL, SCS_VALUE_TYPE_u32, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_u32, &g_state.game_time_total_min);
    p->register_for_channel(SCS_TELEMETRY_CHANNEL_next_rest_stop, SCS_U32_NIL, SCS_VALUE_TYPE_s32, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_s32, &g_state.rest_stop_min);

    /* Telltales & warnings */
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_light_lblinker, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.blinker_left);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_light_rblinker, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.blinker_right);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_parking_brake, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.park_brake);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_light_low_beam, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.lights_low);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_light_high_beam, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.lights_high);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_light_beacon, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.beacon);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_hazard_warning, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.hazard);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_retarder_level, SCS_U32_NIL, SCS_VALUE_TYPE_u32, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_u32, &g_state.retarder_level);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_differential_lock, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.diff_lock);

    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_fuel_warning, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.warn_fuel);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_brake_air_pressure_warning, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.warn_air);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_brake_air_pressure_emergency, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.warn_air_emg);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_oil_pressure_warning, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.warn_oil);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_water_temperature_warning, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.warn_water);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_battery_voltage_warning, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.warn_battery);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_adblue_warning, SCS_U32_NIL, SCS_VALUE_TYPE_bool, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_bool, &g_state.warn_adblue);

    /* Job damage */
    p->register_for_channel(SCS_TELEMETRY_JOB_CHANNEL_cargo_damage, SCS_U32_NIL, SCS_VALUE_TYPE_float, SCS_TELEMETRY_CHANNEL_FLAG_none, ch_float, &g_state.cargo_damage);

    return SCS_RESULT_ok;
}

extern "C" __declspec(dllexport) SCSAPI_VOID scs_telemetry_shutdown(void) {
    if (g_state.sock != INVALID_SOCKET) {
        closesocket(g_state.sock);
        g_state.sock = INVALID_SOCKET;
    }
    if (g_state.wsa_ready) {
        WSACleanup();
        g_state.wsa_ready = false;
    }
}
