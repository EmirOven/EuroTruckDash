#ifndef TELEMETRY_H
#define TELEMETRY_H

#include <stdbool.h>
#include <stdint.h>

#define TELEMETRY_UDP_PORT 25555
#define TELEMETRY_MAGIC    "ETDT"
#define TELEMETRY_JOB_MAGIC "ETDJ"
#define TELEMETRY_VERSION  1

/* Bit flags for packet.flags */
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

/* Turn-by-turn navigation maneuver codes */
typedef enum {
    NAV_NONE         = 0,
    NAV_STRAIGHT     = 1,
    NAV_SLIGHT_LEFT  = 2,
    NAV_SLIGHT_RIGHT = 3,
    NAV_LEFT         = 4,
    NAV_RIGHT        = 5,
    NAV_SHARP_LEFT   = 6,
    NAV_SHARP_RIGHT  = 7,
    NAV_ROUNDABOUT_1 = 8,
    NAV_ROUNDABOUT_2 = 9,
    NAV_ROUNDABOUT_3 = 10,
    NAV_ROUNDABOUT_4 = 11,
    NAV_ROUNDABOUT_5 = 12,
    NAV_ROUNDABOUT_6 = 13,
} nav_maneuver_t;

/* Optional contextual trigger codes (ETS2 station/parking/service zones) */
typedef enum {
    ETS2_CTX_NONE    = 0,
    ETS2_CTX_REFUEL  = 1,
    ETS2_CTX_SLEEP   = 2,
    ETS2_CTX_SERVICE = 3,
    ETS2_CTX_FERRY   = 4,
    ETS2_CTX_DELIVER = 5,
    ETS2_CTX_JOB     = 6,
} ets2_context_action_t;

/* Default generic HID button index (0-based) for confirming ETS2 popups (Button 16) */
#define ETS2_CTX_HID_BUTTON 15

/* Packed little-endian UDP packet (56 bytes) */
typedef struct __attribute__((packed)) {
    char     magic[4];         /* "ETDT" */
    uint8_t  version;          /* 1 */
    uint8_t  nav_maneuver;     /* nav_maneuver_t */
    int8_t   gear;             /* 0=N, <0=R1/R2, >0=forward */
    uint8_t  fuel_pct;         /* 0..100, 255=unknown */
    uint16_t speed_kmh;        /* 0..999 */
    uint16_t rpm;              /* 0..10000 */
    uint16_t rpm_max;          /* 0..10000 */
    uint16_t cruise_speed_kmh; /* 0 = unset */
    uint16_t game_time_min;    /* minutes since 00:00 (0..1439), 0xFFFF=unknown */
    uint16_t eta_min;          /* remaining minutes, 0xFFFF=unknown */
    uint16_t rest_min;         /* minutes until rest, 0xFFFF=unknown */
    uint16_t avg_fuel_x10;     /* L/100km * 10, 0xFFFF=unknown */
    uint32_t flags;            /* TEL_FLAG_* */
    int32_t  trip_km;          /* -1=unknown */
    int32_t  range_km;         /* -1=unknown */
    uint32_t nav_dist_m;       /* distance to next turn in meters */
    float    truck_x;          /* world X coordinate */
    float    truck_z;          /* world Z coordinate */
    float    heading_deg;      /* 0..360 heading */
    uint32_t context_action;   /* ets2_context_action_t */
} telemetry_packet_t;

/* Packed little-endian job info UDP packet (140 bytes) */
typedef struct __attribute__((packed)) {
    char     magic[4];          /* "ETDJ" */
    uint8_t  version;           /* 1 */
    uint8_t  active;            /* 0 = no job, 1 = active */
    uint8_t  cargo_damage_pct;  /* 0..100 */
    uint8_t  reserved;
    uint32_t income;            /* euros */
    uint32_t mass_kg;           /* cargo mass in kg */
    uint32_t planned_km;        /* total planned distance */
    uint32_t remaining_km;      /* remaining distance */
    uint32_t deadline_min;      /* minutes remaining, 0xFFFFFFFF=unknown */
    char     cargo[32];         /* null-terminated */
    char     source[32];        /* e.g. "BERLIN / STOKES" */
    char     dest[32];          /* e.g. "PRAGUE / TRADEAUX" */
    char     market[16];        /* e.g. "FREIGHT" */
} telemetry_job_packet_t;

typedef struct {
    int sock_fd;
    uint64_t last_rx_ms;
} telemetry_rx_t;

/* Open non-blocking UDP socket bound to port. Returns false on failure. */
bool telemetry_rx_open(telemetry_rx_t *rx, int port);

/* Close UDP socket. */
void telemetry_rx_close(telemetry_rx_t *rx);

/*
 * Drain all pending UDP packets, returning the latest valid telemetry and/or
 * job packets. Returns bitmask: bit 0 = ETDT received, bit 1 = ETDJ received.
 */
int telemetry_rx_poll(telemetry_rx_t *rx, telemetry_packet_t *out_tel,
                      telemetry_job_packet_t *out_job);

#endif /* TELEMETRY_H */
