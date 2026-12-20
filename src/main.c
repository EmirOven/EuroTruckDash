#include "bt_hid.h"
#include "button_config.h"
#include "fbdev_backend.h"
#include "hid_gamepad.h"
#include "map_view.h"
#include "telemetry.h"
#include "ui_widgets.h"

#include <SDL3/SDL.h>
#include <dirent.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEFAULT_WIN_WIDTH  800
#define DEFAULT_WIN_HEIGHT 480
#define MAX_POINTERS       10

#define SIDEBAR_W          56.0f
#define TOP_BAR_H          68.0f
#define VOL_BAR_H          26.0f
#define SWIPE_THRESHOLD_PX 28.0f
#define SLIDE_ANIM_MS      160.0f

#define SETTINGS_BTN_COUNT   6 /* USB HID, BLUETOOTH, DEVICE NAME, THEME, EXIT, POWER OFF */
#define SET_TOTAL_ROWS       6
#define MODAL_BTN_COUNT      3 /* Aligned with top, middle, bottom face buttons */
#define MAX_BUTTONS          GRID_BTN_COUNT

#define SET_HEADER_H         56.0f
#define SET_ROW_H            106.0f
#define SET_DRAG_THRESH_PX   18.0f

#define ACTION_EXIT          (-1)
#define ACTION_ROTATE        (-2)
#define ACTION_THEME         (-3)
#define ACTION_POWEROFF      (-4)
#define ACTION_USB_TOGGLE    (-5)
#define ACTION_DEVICE_NAME   (-6)
#define ACTION_BLUETOOTH     (-7)

typedef enum {
    PAGE_DASHBOARD = 0,
    PAGE_BUTTONS   = 1,
    PAGE_SETTINGS  = 2,
} dash_page_t;

typedef struct {
    SDL_Color bg;
    SDL_Color surface;
    SDL_Color border;
    SDL_Color text_muted;
    SDL_Color text_pri;
    SDL_Color text_inv;
    SDL_Color btn_pressed;
    SDL_Color accent_amb;
    SDL_Color accent_grn;
    SDL_Color accent_red;
} theme_t;

static const theme_t THEME_DARK = {
    .bg          = {  10,  10,  10, 255 },
    .surface     = {  20,  20,  20, 255 },
    .border      = {  58,  58,  58, 255 },
    .text_muted  = { 136, 136, 136, 255 },
    .text_pri    = { 235, 235, 235, 255 },
    .text_inv    = {  10,  10,  10, 255 },
    .btn_pressed = { 232, 232, 232, 255 },
    .accent_amb  = { 245, 158,  11, 255 },
    .accent_grn  = {  34, 197,  94, 255 },
    .accent_red  = { 220,  38,  38, 255 },
};

static const theme_t THEME_LIGHT = {
    .bg          = { 242, 242, 242, 255 },
    .surface     = { 228, 228, 228, 255 },
    .border      = { 160, 160, 160, 255 },
    .text_muted  = {  96,  96,  96, 255 },
    .text_pri    = {  17,  17,  17, 255 },
    .text_inv    = { 242, 242, 242, 255 },
    .btn_pressed = {  24,  24,  24, 255 },
    .accent_amb  = { 217, 119,   6, 255 },
    .accent_grn  = {  22, 163,  74, 255 },
    .accent_red  = { 200,  30,  30, 255 },
};

static const theme_t *g_theme = &THEME_DARK;

typedef struct {
    SDL_FRect rect;
    char label[24];
    int hid_button; /* >= 0 gamepad button index, -1 EXIT, -2 ROTATE */
    bool pressed;
} ui_button_t;

typedef struct {
    bool active;
    SDL_FingerID finger_id;
    bool is_mouse;
    int button_idx;
} pointer_state_t;

typedef struct {
    bool connected;
    int speed_kmh;
    int rpm;
    int rpm_max;
    int gear;          /* 0 = N, <0 = R1/R2..., >0 = forward gear */
    char game_time[16];
    int fuel_pct;      /* 0..100, -1 = unknown */
    /* All ETS2 dashboard telltale lights */
    bool blinker_left;
    bool blinker_right;
    bool park_brake;
    bool cruise_on;
    int cruise_speed_kmh; /* 0 = unset/off */
    bool acc_on;          /* adaptive cruise control */
    bool lane_assist_on;  /* lane keeping / lane control */
    bool lights_on;       /* low beam */
    bool high_beam;
    bool beacon_on;
    bool hazard_on;
    bool retarder_on;
    bool diff_lock;
    bool lift_axle;
    bool warning_on;   /* air / battery / oil / engine / low fuel */
    /* Drive info (page 2 of right telemetry panel) */
    int trip_km;       /* -1 = unknown */
    int range_km;      /* -1 = unknown */
    float avg_fuel;    /* L/100km, -1 = unknown */
    char eta[16];
    char rest_time[16];
    /* Live position & turn-by-turn navigation (<= 3 km) */
    float truck_x;
    float truck_z;
    float heading_deg;
    int nav_maneuver;
    uint32_t nav_dist_m;
    /* Job info (page 3 of right telemetry panel) */
    bool job_active;
    uint8_t job_damage_pct;
    uint32_t job_income;
    uint32_t job_mass_kg;
    uint32_t job_planned_km;
    uint32_t job_remaining_km;
    uint32_t job_deadline_min; /* 0xFFFFFFFF = unknown */
    char job_cargo[32];
    char job_source[32];
    char job_dest[32];
    char job_market[16];
    /* Contextual optional actions (refuel, sleep, service, etc.) */
    uint32_t context_action;
    uint32_t dismissed_ctx;
} telemetry_t;

static void apply_job_packet(telemetry_t *tel, const telemetry_job_packet_t *pkt) {
    tel->job_active       = (pkt->active != 0);
    tel->job_damage_pct   = pkt->cargo_damage_pct <= 100 ? pkt->cargo_damage_pct : 0;
    tel->job_income       = pkt->income;
    tel->job_mass_kg      = pkt->mass_kg;
    tel->job_planned_km   = pkt->planned_km;
    tel->job_remaining_km = pkt->remaining_km;
    tel->job_deadline_min = pkt->deadline_min;
    memcpy(tel->job_cargo, pkt->cargo, sizeof(tel->job_cargo));
    tel->job_cargo[sizeof(tel->job_cargo) - 1] = '\0';
    memcpy(tel->job_source, pkt->source, sizeof(tel->job_source));
    tel->job_source[sizeof(tel->job_source) - 1] = '\0';
    memcpy(tel->job_dest, pkt->dest, sizeof(tel->job_dest));
    tel->job_dest[sizeof(tel->job_dest) - 1] = '\0';
    memcpy(tel->job_market, pkt->market, sizeof(tel->job_market));
    tel->job_market[sizeof(tel->job_market) - 1] = '\0';
}

static void apply_telemetry_packet(telemetry_t *tel, const telemetry_packet_t *pkt) {
    tel->connected        = true;
    tel->speed_kmh        = (int)pkt->speed_kmh;
    tel->rpm              = (int)pkt->rpm;
    tel->rpm_max          = pkt->rpm_max > 0 ? (int)pkt->rpm_max : 2500;
    tel->gear             = (int)pkt->gear;
    tel->fuel_pct         = (pkt->fuel_pct <= 100) ? (int)pkt->fuel_pct : -1;
    tel->cruise_speed_kmh = (int)pkt->cruise_speed_kmh;

    if (pkt->game_time_min < 1440) {
        snprintf(tel->game_time, sizeof(tel->game_time), "%02u:%02u",
                 pkt->game_time_min / 60u, pkt->game_time_min % 60u);
    } else {
        snprintf(tel->game_time, sizeof(tel->game_time), "--:--");
    }

    if (pkt->eta_min != 0xFFFFu) {
        snprintf(tel->eta, sizeof(tel->eta), "%u:%02u",
                 pkt->eta_min / 60u, pkt->eta_min % 60u);
    } else {
        snprintf(tel->eta, sizeof(tel->eta), "--:--");
    }

    if (pkt->rest_min != 0xFFFFu) {
        snprintf(tel->rest_time, sizeof(tel->rest_time), "%u:%02u",
                 pkt->rest_min / 60u, pkt->rest_min % 60u);
    } else {
        snprintf(tel->rest_time, sizeof(tel->rest_time), "--:--");
    }

    tel->avg_fuel = (pkt->avg_fuel_x10 != 0xFFFFu)
        ? ((float)pkt->avg_fuel_x10 / 10.0f)
        : -1.0f;

    tel->trip_km  = pkt->trip_km;
    tel->range_km = pkt->range_km;

    uint32_t f = pkt->flags;
    tel->blinker_left   = (f & TEL_FLAG_BLINKER_LEFT) != 0;
    tel->blinker_right  = (f & TEL_FLAG_BLINKER_RIGHT) != 0;
    tel->park_brake     = (f & TEL_FLAG_PARK_BRAKE) != 0;
    tel->cruise_on      = (f & TEL_FLAG_CRUISE_ON) != 0;
    tel->acc_on         = (f & TEL_FLAG_ACC_ON) != 0;
    tel->lane_assist_on = (f & TEL_FLAG_LANE_ASSIST) != 0;
    tel->lights_on      = (f & TEL_FLAG_LIGHTS_LOW) != 0;
    tel->high_beam      = (f & TEL_FLAG_LIGHTS_HIGH) != 0;
    tel->beacon_on      = (f & TEL_FLAG_BEACON) != 0;
    tel->hazard_on      = (f & TEL_FLAG_HAZARD) != 0;
    tel->retarder_on    = (f & TEL_FLAG_RETARDER) != 0;
    tel->diff_lock      = (f & TEL_FLAG_DIFF_LOCK) != 0;
    tel->lift_axle      = (f & TEL_FLAG_LIFT_AXLE) != 0;
    tel->warning_on     = (f & TEL_FLAG_WARNING) != 0;

    tel->truck_x      = pkt->truck_x;
    tel->truck_z      = pkt->truck_z;
    tel->heading_deg  = pkt->heading_deg;
    tel->nav_maneuver = (int)pkt->nav_maneuver;
    tel->nav_dist_m   = pkt->nav_dist_m;
    tel->context_action = pkt->context_action;
}

typedef struct {
    int current_page;
    int anim_from_page;
    bool animating;
    Uint64 anim_start_ms;
    float anim_start_offset; /* px offset for current_page at animation start */
    float anim_from_offset;  /* px offset for anim_from_page at animation start */
    float drag_dx;           /* live swipe offset while dragging */
    bool swipe_tracking;
    bool swipe_dragging;
    float swipe_start_x;
    float swipe_start_y;
    int swipe_finger_id;
} pager_state_t;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_reload = 0;

static void handle_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static void handle_reload(int sig) {
    (void)sig;
    g_reload = 1;
}

static void set_color(SDL_Renderer *r, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
}

static void draw_filled_tri(SDL_Renderer *r,
                            float x0, float y0,
                            float x1, float y1,
                            float x2, float y2,
                            SDL_Color col) {
    SDL_FColor fc = {
        (float)col.r / 255.0f,
        (float)col.g / 255.0f,
        (float)col.b / 255.0f,
        (float)col.a / 255.0f
    };
    SDL_Vertex verts[3] = {
        { { x0, y0 }, fc, { 0.0f, 0.0f } },
        { { x1, y1 }, fc, { 0.0f, 0.0f } },
        { { x2, y2 }, fc, { 0.0f, 0.0f } },
    };
    SDL_RenderGeometry(r, NULL, verts, 3, NULL, 0);
}

static void draw_thick_line(SDL_Renderer *r,
                            float x0, float y0,
                            float x1, float y1,
                            float thickness,
                            SDL_Color col) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.001f) {
        return;
    }
    float nx = -dy / len * (thickness * 0.5f);
    float ny =  dx / len * (thickness * 0.5f);

    draw_filled_tri(r, x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, col);
    draw_filled_tri(r, x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, col);
}

static void draw_filled_circle(SDL_Renderer *r, float cx, float cy, float radius, SDL_Color col) {
    const int segs = 16;
    for (int i = 0; i < segs; i++) {
        float a0 = (float)i * (6.2831853f / (float)segs);
        float a1 = (float)(i + 1) * (6.2831853f / (float)segs);
        draw_filled_tri(r, cx, cy,
                        cx + cosf(a0) * radius, cy + sinf(a0) * radius,
                        cx + cosf(a1) * radius, cy + sinf(a1) * radius,
                        col);
    }
}

static void draw_circle_outline(SDL_Renderer *r, float cx, float cy, float radius,
                                float thickness, SDL_Color col) {
    const int segs = 24;
    for (int i = 0; i < segs; i++) {
        float a0 = (float)i * (6.2831853f / (float)segs);
        float a1 = (float)(i + 1) * (6.2831853f / (float)segs);
        draw_thick_line(r,
                        cx + cosf(a0) * radius, cy + sinf(a0) * radius,
                        cx + cosf(a1) * radius, cy + sinf(a1) * radius,
                        thickness, col);
    }
}

static void draw_arc(SDL_Renderer *r, float cx, float cy, float radius,
                     float a_start, float a_end, float thickness, SDL_Color col) {
    const int segs = 16;
    for (int i = 0; i < segs; i++) {
        float t0 = (float)i / (float)segs;
        float t1 = (float)(i + 1) / (float)segs;
        float a0 = a_start + (a_end - a_start) * t0;
        float a1 = a_start + (a_end - a_start) * t1;
        draw_thick_line(r,
                        cx + cosf(a0) * radius, cy + sinf(a0) * radius,
                        cx + cosf(a1) * radius, cy + sinf(a1) * radius,
                        thickness, col);
    }
}

static void draw_text_centered(SDL_Renderer *r, const char *text,
                               float cx, float cy, float scale, SDL_Color col);

/* Telltale 1: Parking brake — circle with P flanked by brake shoe arcs */
static void draw_telltale_park(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    draw_circle_outline(r, cx, cy, s * 0.34f, t, col);
    draw_arc(r, cx, cy, s * 0.50f, -0.82f, 0.82f, t, col);
    draw_arc(r, cx, cy, s * 0.50f, 3.1415926f - 0.82f, 3.1415926f + 0.82f, t, col);
    draw_text_centered(r, "P", cx + 0.5f, cy + 0.5f, 1.35f, col);
}

/* Telltale 2: Cruise control — gauge arc with needle and small tick */
static void draw_telltale_cruise(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    float r_dial = s * 0.42f;
    draw_arc(r, cx, cy + s * 0.08f, r_dial, 2.40f, 6.2831853f + 0.74f, t, col);
    float py = cy + s * 0.08f;
    draw_filled_circle(r, cx, py, 2.2f, col);
    draw_thick_line(r, cx, py, cx + r_dial * 0.62f, py - r_dial * 0.55f, 2.0f, col);
    float ax = cx + r_dial * 0.72f;
    float ay = py - r_dial * 0.88f;
    draw_filled_tri(r, ax, ay, ax - 5.0f, ay - 1.5f, ax + 1.5f, ay - 6.0f, col);
}

/* Telltale 3: Low beam headlights — D-shaped lamp + 3 angled rays */
static void draw_telltale_lights(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    float dome_x = cx - s * 0.02f;
    float rad = s * 0.34f;
    draw_thick_line(r, dome_x, cy - rad, dome_x, cy + rad, t, col);
    draw_arc(r, dome_x, cy, rad, 1.5707963f, 4.7123889f, t, col);
    float rx0 = dome_x + s * 0.14f;
    float rx1 = dome_x + s * 0.48f;
    draw_thick_line(r, rx0, cy - rad * 0.68f, rx1, cy - rad * 0.42f, t, col);
    draw_thick_line(r, rx0, cy - rad * 0.06f, rx1, cy + rad * 0.20f, t, col);
    draw_thick_line(r, rx0, cy + rad * 0.56f, rx1, cy + rad * 0.82f, t, col);
}

/* Telltale 4: High beam headlights — D-shaped lamp + 3 horizontal rays */
static void draw_telltale_highbeam(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    float dome_x = cx - s * 0.02f;
    float rad = s * 0.34f;
    draw_thick_line(r, dome_x, cy - rad, dome_x, cy + rad, t, col);
    draw_arc(r, dome_x, cy, rad, 1.5707963f, 4.7123889f, t, col);
    float rx0 = dome_x + s * 0.14f;
    float rx1 = dome_x + s * 0.48f;
    draw_thick_line(r, rx0, cy - rad * 0.65f, rx1, cy - rad * 0.65f, t, col);
    draw_thick_line(r, rx0, cy, rx1, cy, t, col);
    draw_thick_line(r, rx0, cy + rad * 0.65f, rx1, cy + rad * 0.65f, t, col);
}

/* Telltale 5: Blinker arrow */
static void draw_telltale_blinker(SDL_Renderer *r, float cx, float cy, float s,
                                  bool point_right, SDL_Color col) {
    float dir = point_right ? 1.0f : -1.0f;
    float tip_x = cx + dir * s * 0.46f;
    float mid_x = cx + dir * s * 0.04f;
    float back_x = cx - dir * s * 0.42f;
    draw_filled_tri(r, tip_x, cy, mid_x, cy - s * 0.36f, mid_x, cy + s * 0.36f, col);
    SDL_FRect stem = {
        point_right ? back_x : mid_x,
        cy - s * 0.16f,
        s * 0.46f,
        s * 0.32f
    };
    set_color(r, col);
    SDL_RenderFillRect(r, &stem);
}

/* Telltale 6: Beacon / rotating warning light */
static void draw_telltale_beacon(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    float base_y = cy + s * 0.32f;
    draw_thick_line(r, cx - s * 0.34f, base_y, cx + s * 0.34f, base_y, t, col);
    draw_arc(r, cx, base_y, s * 0.24f, 3.1415926f, 6.2831853f, t, col);
    draw_thick_line(r, cx, base_y - s * 0.34f, cx, base_y - s * 0.56f, t, col);
    draw_thick_line(r, cx - s * 0.26f, base_y - s * 0.26f, cx - s * 0.42f, base_y - s * 0.42f, t, col);
    draw_thick_line(r, cx + s * 0.26f, base_y - s * 0.26f, cx + s * 0.42f, base_y - s * 0.42f, t, col);
}

/* Telltale 7: Hazard (double triangle) */
static void draw_telltale_hazard(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    float top_y = cy - s * 0.40f;
    float bot_y = cy + s * 0.36f;
    float hw = s * 0.46f;
    draw_thick_line(r, cx, top_y, cx - hw, bot_y, t, col);
    draw_thick_line(r, cx - hw, bot_y, cx + hw, bot_y, t, col);
    draw_thick_line(r, cx + hw, bot_y, cx, top_y, t, col);
    float it = cy - s * 0.14f;
    float ib = cy + s * 0.22f;
    float ihw = s * 0.22f;
    draw_thick_line(r, cx, it, cx - ihw, ib, t, col);
    draw_thick_line(r, cx - ihw, ib, cx + ihw, ib, t, col);
    draw_thick_line(r, cx + ihw, ib, cx, it, t, col);
}

/* Telltale 8: Retarder / engine brake */
static void draw_telltale_retarder(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    draw_circle_outline(r, cx, cy, s * 0.36f, t, col);
    draw_arc(r, cx, cy, s * 0.50f, -0.78f, 0.78f, t, col);
    draw_arc(r, cx, cy, s * 0.50f, 3.1415926f - 0.78f, 3.1415926f + 0.78f, t, col);
    draw_text_centered(r, "R", cx + 0.5f, cy + 0.5f, 1.25f, col);
}

/* Telltale 9: Differential lock (wheels + axle + X) */
static void draw_telltale_difflock(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.0f;
    float w = s * 0.16f;
    float h = s * 0.34f;
    SDL_FRect wl = { cx - s * 0.44f, cy - h * 0.5f, w, h };
    SDL_FRect wr = { cx + s * 0.44f - w, cy - h * 0.5f, w, h };
    set_color(r, col);
    SDL_RenderFillRect(r, &wl);
    SDL_RenderFillRect(r, &wr);
    draw_thick_line(r, cx - s * 0.28f, cy, cx + s * 0.28f, cy, t, col);
    draw_thick_line(r, cx - s * 0.14f, cy - s * 0.18f, cx + s * 0.14f, cy + s * 0.18f, t, col);
    draw_thick_line(r, cx - s * 0.14f, cy + s * 0.18f, cx + s * 0.14f, cy - s * 0.18f, t, col);
}

/* Turn-by-turn arrow icon renderer */
static void draw_nav_arrow(SDL_Renderer *r, float cx, float cy, float s,
                           int maneuver, SDL_Color col) {
    float t = 4.0f;
    float head = s * 0.28f;

    if (maneuver >= NAV_ROUNDABOUT_1 && maneuver <= NAV_ROUNDABOUT_6) {
        int exit_num = maneuver - NAV_ROUNDABOUT_1 + 1;
        float rad = s * 0.26f;
        draw_circle_outline(r, cx, cy, rad, 3.0f, col);
        /* Entry stem from bottom */
        draw_thick_line(r, cx, cy + s * 0.48f, cx, cy + rad, 3.0f, col);
        /* Exit angle roughly distributed counter-clockwise from bottom-right */
        float angle = 0.7f - (float)(exit_num - 1) * 0.95f;
        float ex = cx + cosf(angle) * rad;
        float ey = cy + sinf(angle) * rad;
        float tx = cx + cosf(angle) * (s * 0.46f);
        float ty = cy + sinf(angle) * (s * 0.46f);
        draw_thick_line(r, ex, ey, tx, ty, 3.0f, col);
        float nx = -sinf(angle) * (head * 0.45f);
        float ny =  cosf(angle) * (head * 0.45f);
        float bx = cx + cosf(angle) * (s * 0.34f);
        float by = cy + sinf(angle) * (s * 0.34f);
        draw_filled_tri(r, tx, ty, bx + nx, by + ny, bx - nx, by - ny, col);
        char nbuf[8];
        snprintf(nbuf, sizeof(nbuf), "%d", exit_num);
        draw_text_centered(r, nbuf, cx, cy + 1.0f, 1.5f, col);
        return;
    }

    float bx = cx;
    float by = cy + s * 0.42f;
    float jx = cx;
    float jy = cy + s * 0.04f;
    float tx = cx;
    float ty = cy - s * 0.42f;

    switch (maneuver) {
    case NAV_STRAIGHT:
        draw_thick_line(r, bx, by, tx, ty + head * 0.3f, t, col);
        draw_filled_tri(r, tx, ty, tx - head * 0.6f, ty + head, tx + head * 0.6f, ty + head, col);
        break;
    case NAV_SLIGHT_LEFT:
        tx = cx - s * 0.28f;
        ty = cy - s * 0.38f;
        draw_thick_line(r, bx, by, jx, jy, t, col);
        draw_thick_line(r, jx, jy, tx, ty, t, col);
        draw_filled_tri(r, tx - 3.0f, ty - 3.0f, tx + head * 0.6f, ty + 2.0f, tx + 2.0f, ty + head * 0.7f, col);
        break;
    case NAV_SLIGHT_RIGHT:
        tx = cx + s * 0.28f;
        ty = cy - s * 0.38f;
        draw_thick_line(r, bx, by, jx, jy, t, col);
        draw_thick_line(r, jx, jy, tx, ty, t, col);
        draw_filled_tri(r, tx + 3.0f, ty - 3.0f, tx - head * 0.6f, ty + 2.0f, tx - 2.0f, ty + head * 0.7f, col);
        break;
    case NAV_LEFT:
        tx = cx - s * 0.40f;
        ty = jy;
        draw_thick_line(r, bx, by, jx, jy, t, col);
        draw_thick_line(r, jx, jy, tx + head * 0.3f, ty, t, col);
        draw_filled_tri(r, tx, ty, tx + head, ty - head * 0.6f, tx + head, ty + head * 0.6f, col);
        break;
    case NAV_RIGHT:
        tx = cx + s * 0.40f;
        ty = jy;
        draw_thick_line(r, bx, by, jx, jy, t, col);
        draw_thick_line(r, jx, jy, tx - head * 0.3f, ty, t, col);
        draw_filled_tri(r, tx, ty, tx - head, ty - head * 0.6f, tx - head, ty + head * 0.6f, col);
        break;
    case NAV_SHARP_LEFT:
        tx = cx - s * 0.36f;
        ty = cy + s * 0.30f;
        draw_thick_line(r, cx + s * 0.12f, by, cx + s * 0.12f, cy - s * 0.12f, t, col);
        draw_thick_line(r, cx + s * 0.12f, cy - s * 0.12f, tx, ty, t, col);
        draw_filled_tri(r, tx - 2.0f, ty + 2.0f, tx - 2.0f, ty - head * 0.7f, tx + head * 0.7f, ty - 2.0f, col);
        break;
    case NAV_SHARP_RIGHT:
        tx = cx + s * 0.36f;
        ty = cy + s * 0.30f;
        draw_thick_line(r, cx - s * 0.12f, by, cx - s * 0.12f, cy - s * 0.12f, t, col);
        draw_thick_line(r, cx - s * 0.12f, cy - s * 0.12f, tx, ty, t, col);
        draw_filled_tri(r, tx + 2.0f, ty + 2.0f, tx + 2.0f, ty - head * 0.7f, tx - head * 0.7f, ty - 2.0f, col);
        break;
    default:
        break;
    }
}

/* Telltale 11: General warning — triangle outline with exclamation mark */
static void draw_telltale_warn(SDL_Renderer *r, float cx, float cy, float s, SDL_Color col) {
    float t = 2.2f;
    float top_y = cy - s * 0.42f;
    float bot_y = cy + s * 0.38f;
    float half_w = s * 0.46f;
    draw_thick_line(r, cx, top_y, cx - half_w, bot_y, t, col);
    draw_thick_line(r, cx - half_w, bot_y, cx + half_w, bot_y, t, col);
    draw_thick_line(r, cx + half_w, bot_y, cx, top_y, t, col);
    draw_thick_line(r, cx, cy - s * 0.14f, cx, cy + s * 0.12f, 2.4f, col);
    draw_filled_circle(r, cx, cy + s * 0.25f, 1.8f, col);
}

static void draw_chevron(SDL_Renderer *r, float cx, float cy, float size,
                         bool point_right, SDL_Color col) {
    float dir = point_right ? 1.0f : -1.0f;
    float x_back = cx - dir * size * 0.35f;
    float x_tip  = cx + dir * size * 0.35f;
    draw_thick_line(r, x_back, cy - size * 0.55f, x_tip, cy, 2.0f, col);
    draw_thick_line(r, x_tip, cy, x_back, cy + size * 0.55f, 2.0f, col);
}

/* Top icon: GPS navigation arrow pointing up-right */
static void draw_icon_gps(SDL_Renderer *r, float cx, float cy, float size, SDL_Color col) {
    float tip_x  = cx + size * 0.44f;
    float tip_y  = cy - size * 0.44f;
    float left_x = cx - size * 0.46f;
    float left_y = cy - size * 0.04f;
    float mid_x  = cx - size * 0.04f;
    float mid_y  = cy + size * 0.04f;
    float bot_x  = cx + size * 0.04f;
    float bot_y  = cy + size * 0.46f;

    draw_filled_tri(r, tip_x, tip_y, left_x, left_y, mid_x, mid_y, col);
    draw_filled_tri(r, tip_x, tip_y, mid_x, mid_y, bot_x, bot_y, col);
}

/* Middle icon: 2x2 grid of blocks (applications icon) */
static void draw_icon_grid(SDL_Renderer *r, float cx, float cy, float size, SDL_Color col) {
    float gap = 4.0f;
    float cell = (size - gap) * 0.5f;
    float x0 = cx - size * 0.5f;
    float y0 = cy - size * 0.5f;

    set_color(r, col);
    for (int row = 0; row < 2; row++) {
        for (int col_i = 0; col_i < 2; col_i++) {
            SDL_FRect rc = {
                x0 + (float)col_i * (cell + gap),
                y0 + (float)row * (cell + gap),
                cell,
                cell
            };
            SDL_RenderFillRect(r, &rc);
        }
    }
}

/* Bottom icon: diagonal wrench with notched head */
static void draw_icon_wrench(SDL_Renderer *r, float cx, float cy, float size,
                             SDL_Color fg, SDL_Color bg) {
    float hx0 = cx - size * 0.34f;
    float hy0 = cy + size * 0.34f;
    float hx1 = cx + size * 0.16f;
    float hy1 = cy - size * 0.16f;

    draw_thick_line(r, hx0, hy0, hx1, hy1, 5.5f, fg);
    draw_filled_circle(r, hx0, hy0, 2.75f, fg);

    float head_x = cx + size * 0.20f;
    float head_y = cy - size * 0.20f;
    draw_filled_circle(r, head_x, head_y, size * 0.26f, fg);

    float nx0 = head_x + size * 0.04f;
    float ny0 = head_y - size * 0.04f;
    float nx1 = head_x + size * 0.30f;
    float ny1 = head_y - size * 0.30f;
    draw_thick_line(r, nx0, ny0, nx1, ny1, size * 0.21f, bg);
}

static void draw_text_centered(SDL_Renderer *r, const char *text,
                               float cx, float cy, float scale, SDL_Color col) {
    if (!text || text[0] == '\0') {
        return;
    }
    float text_w = (float)strlen(text) * 8.0f * scale;
    float text_h = 8.0f * scale;
    float x = (cx - text_w * 0.5f) / scale;
    float y = (cy - text_h * 0.5f) / scale;

    SDL_SetRenderScale(r, scale, scale);
    set_color(r, col);
    SDL_RenderDebugText(r, x, y, text);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

static void draw_text_left(SDL_Renderer *r, const char *text,
                           float x_px, float cy, float scale, SDL_Color col) {
    float text_h = 8.0f * scale;
    float x = x_px / scale;
    float y = (cy - text_h * 0.5f) / scale;

    SDL_SetRenderScale(r, scale, scale);
    set_color(r, col);
    SDL_RenderDebugText(r, x, y, text);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

static void draw_text_right(SDL_Renderer *r, const char *text,
                            float x_right_px, float cy, float scale, SDL_Color col) {
    float text_w = (float)strlen(text) * 8.0f * scale;
    float text_h = 8.0f * scale;
    float x = (x_right_px - text_w) / scale;
    float y = (cy - text_h * 0.5f) / scale;

    SDL_SetRenderScale(r, scale, scale);
    set_color(r, col);
    SDL_RenderDebugText(r, x, y, text);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

static void compute_logical_size(int win_w, int win_h, int rotation,
                                 int *logical_w, int *logical_h) {
    if (rotation == 90 || rotation == 270) {
        *logical_w = win_h;
        *logical_h = win_w;
    } else {
        *logical_w = win_w;
        *logical_h = win_h;
    }
}

static void map_to_logical(float sx, float sy, int win_w, int win_h,
                           int rotation, float *lx, float *ly) {
    switch (rotation) {
    case 90:
        *lx = sy;
        *ly = (float)win_w - sx;
        break;
    case 180:
        *lx = (float)win_w - sx;
        *ly = (float)win_h - sy;
        break;
    case 270:
        *lx = (float)win_h - sy;
        *ly = sx;
        break;
    default:
        *lx = sx;
        *ly = sy;
        break;
    }
}

static bool sidebar_on_left(int rotation) {
    return (rotation == 270);
}

static bool vol_bar_on_top(int rotation) {
    return (rotation == 270);
}

static float content_x(int rotation) {
    return sidebar_on_left(rotation) ? SIDEBAR_W : 0.0f;
}

static float content_width(int logical_w) {
    float cw = (float)logical_w - SIDEBAR_W;
    return cw > 100.0f ? cw : (float)logical_w;
}

static float grid_viewport_y(int rotation) {
    return vol_bar_on_top(rotation) ? VOL_BAR_H : 0.0f;
}

static float grid_viewport_h(int logical_h) {
    float h = (float)logical_h - VOL_BAR_H;
    return h > 60.0f ? h : (float)logical_h;
}

static int sidebar_slot_to_page(int slot, bool on_left) {
    return on_left ? (2 - slot) : slot;
}

static void init_settings_buttons(ui_button_t *settings) {
    snprintf(settings[0].label, sizeof(settings[0].label), "USB HID");
    settings[0].hid_button = ACTION_USB_TOGGLE;
    settings[0].pressed = false;

    snprintf(settings[1].label, sizeof(settings[1].label), "BLUETOOTH");
    settings[1].hid_button = ACTION_BLUETOOTH;
    settings[1].pressed = false;

    snprintf(settings[2].label, sizeof(settings[2].label), "DEVICE NAME");
    settings[2].hid_button = ACTION_DEVICE_NAME;
    settings[2].pressed = false;

    snprintf(settings[3].label, sizeof(settings[3].label), "THEME");
    settings[3].hid_button = ACTION_THEME;
    settings[3].pressed = false;

    snprintf(settings[4].label, sizeof(settings[4].label), "EXIT");
    settings[4].hid_button = ACTION_EXIT;
    settings[4].pressed = false;

    snprintf(settings[5].label, sizeof(settings[5].label), "POWER OFF");
    settings[5].hid_button = ACTION_POWEROFF;
    settings[5].pressed = false;
}

static void sync_grid_from_config(ui_button_t *grid, const dash_config_t *cfg, int page_idx) {
    if (page_idx < 0 || page_idx >= cfg->page_count) {
        return;
    }
    const btn_page_cfg_t *pg = &cfg->pages[page_idx];
    for (int i = 0; i < GRID_BTN_COUNT; i++) {
        snprintf(grid[i].label, sizeof(grid[i].label), "%s", pg->btns[i].label);
        grid[i].hid_button = pg->btns[i].hid_button;
        grid[i].pressed = false;
    }
}

static void layout_grid_buttons(ui_button_t *grid, int w, int h, int rotation) {
    float ox = content_x(rotation);
    float cw = content_width(w);
    float vy = grid_viewport_y(rotation);
    float vh = grid_viewport_h(h);
    float bw = cw / (float)GRID_COLS;
    float bh = vh / (float)GRID_ROWS;

    for (int r = 0; r < GRID_ROWS; r++) {
        for (int c = 0; c < GRID_COLS; c++) {
            int idx = r * GRID_COLS + c;
            grid[idx].rect = (SDL_FRect){
                ox + (float)c * bw,
                vy + (float)r * bh,
                bw,
                bh
            };
        }
    }
}

static float settings_max_scroll(int h) {
    float view_h = (float)h - SET_HEADER_H;
    float total_h = (float)SET_TOTAL_ROWS * SET_ROW_H;
    return (total_h > view_h) ? (total_h - view_h) : 0.0f;
}

static float clamp_settings_scroll(float scroll_y, int h) {
    float max_s = settings_max_scroll(h);
    if (scroll_y < 0.0f) {
        return 0.0f;
    }
    if (scroll_y > max_s) {
        return max_s;
    }
    return scroll_y;
}

static void layout_settings_buttons(ui_button_t *settings, int w, int h,
                                    int rotation, float scroll_y) {
    (void)h;
    float ox = content_x(rotation);
    float cw = content_width(w);

    for (int i = 0; i < SETTINGS_BTN_COUNT; i++) {
        settings[i].rect = (SDL_FRect){
            ox,
            SET_HEADER_H + (float)i * SET_ROW_H - scroll_y,
            cw,
            SET_ROW_H
        };
    }
}

static int sidebar_hit_test(int w, int h, int rotation, float lx, float ly) {
    bool on_left = sidebar_on_left(rotation);
    float sx = on_left ? 0.0f : content_width(w);
    float sw = on_left ? SIDEBAR_W : ((float)w - sx);
    if (lx < sx || lx >= sx + sw || ly < 0.0f || ly >= (float)h) {
        return -1;
    }
    int slot = (int)(ly / ((float)h / 3.0f));
    if (slot < 0) {
        slot = 0;
    }
    if (slot > 2) {
        slot = 2;
    }
    return sidebar_slot_to_page(slot, on_left);
}

static void vol_rocker_bounds(float ox, float cw, int rotation,
                              float *out_x0, float *out_x1) {
    /*
     * Align < and > chevrons with the Wave II physical volume rocker position:
     *   - At 270 deg: volume rocker is on the top edge toward the earpiece (right).
     *   - At  90 deg: volume rocker is on the bottom edge toward the earpiece (left).
     */
    if (rotation == 270) {
        *out_x0 = ox + cw * 0.56f;
        *out_x1 = ox + cw * 0.82f;
    } else {
        *out_x0 = ox + cw * 0.18f;
        *out_x1 = ox + cw * 0.44f;
    }
}

/* Returns -1 (prev), +1 (next), or 0 (outside vol bar). */
static int vol_bar_hit_test(int w, int h, int rotation, float lx, float ly) {
    float ox = content_x(rotation);
    float cw = content_width(w);
    float by = vol_bar_on_top(rotation) ? 0.0f : ((float)h - VOL_BAR_H);
    if (lx < ox || lx >= ox + cw || ly < by || ly >= by + VOL_BAR_H) {
        return 0;
    }
    float rx0 = 0.0f, rx1 = 0.0f;
    vol_rocker_bounds(ox, cw, rotation, &rx0, &rx1);
    float mid = (rx0 + rx1) * 0.5f;
    if (lx >= rx0 && lx < mid) {
        return -1;
    }
    if (lx >= mid && lx <= rx1) {
        return 1;
    }
    return 0;
}

static int hit_test(const ui_button_t *buttons, int count, float x, float y) {
    for (int i = 0; i < count; i++) {
        const SDL_FRect *rc = &buttons[i].rect;
        if (x >= rc->x && x < rc->x + rc->w &&
            y >= rc->y && y < rc->y + rc->h) {
            return i;
        }
    }
    return -1;
}

static void clear_pointers(pointer_state_t *pointers) {
    for (int i = 0; i < MAX_POINTERS; i++) {
        pointers[i].active = false;
        pointers[i].button_idx = -1;
    }
}

static void release_all_buttons(ui_button_t *grid, ui_button_t *settings,
                                ui_button_t *modal, hid_gamepad_t *gp) {
    bool any_hid = false;
    for (int i = 0; i < GRID_BTN_COUNT; i++) {
        if (grid[i].pressed) {
            grid[i].pressed = false;
            any_hid = true;
        }
    }
    for (int i = 0; i < SETTINGS_BTN_COUNT; i++) {
        settings[i].pressed = false;
    }
    if (modal) {
        for (int i = 0; i < MODAL_BTN_COUNT; i++) {
            modal[i].pressed = false;
        }
    }
    if (any_hid) {
        hid_gamepad_reset(gp);
    }
}

typedef struct {
    bool quit;
    bool do_rotate;
    bool toggle_theme;
    bool tap_usb;
    bool tap_bluetooth;
    bool tap_device_name;
    bool open_poweroff_modal;
} ui_actions_t;

static void update_page_buttons(ui_button_t *buttons, int btn_count,
                                const pointer_state_t *pointers,
                                hid_gamepad_t *gp,
                                ui_actions_t *act) {
    bool held[MAX_BUTTONS];
    memset(held, 0, sizeof(held));

    for (int p = 0; p < MAX_POINTERS; p++) {
        if (pointers[p].active && pointers[p].button_idx >= 0 &&
            pointers[p].button_idx < btn_count) {
            held[pointers[p].button_idx] = true;
        }
    }

    for (int i = 0; i < btn_count; i++) {
        if (held[i] != buttons[i].pressed) {
            buttons[i].pressed = held[i];
            if (buttons[i].hid_button >= 0) {
                hid_gamepad_set_button(gp, buttons[i].hid_button, held[i]);
            } else if (!held[i]) {
                switch (buttons[i].hid_button) {
                case ACTION_EXIT:        act->quit = true; break;
                case ACTION_ROTATE:      act->do_rotate = true; break;
                case ACTION_THEME:       act->toggle_theme = true; break;
                case ACTION_USB_TOGGLE:  act->tap_usb = true; break;
                case ACTION_BLUETOOTH:   act->tap_bluetooth = true; break;
                case ACTION_DEVICE_NAME: act->tap_device_name = true; break;
                case ACTION_POWEROFF:    act->open_poweroff_modal = true; break;
                default: break;
                }
            }
        }
    }
}

static int find_or_alloc_pointer(pointer_state_t *pointers, bool is_mouse,
                                 SDL_FingerID fid) {
    for (int i = 0; i < MAX_POINTERS; i++) {
        if (pointers[i].active && pointers[i].is_mouse == is_mouse &&
            (is_mouse || pointers[i].finger_id == fid)) {
            return i;
        }
    }
    for (int i = 0; i < MAX_POINTERS; i++) {
        if (!pointers[i].active) {
            pointers[i].active = true;
            pointers[i].is_mouse = is_mouse;
            pointers[i].finger_id = fid;
            pointers[i].button_idx = -1;
            return i;
        }
    }
    return -1;
}

static void pager_step(pager_state_t *pager, const dash_config_t *cfg,
                       ui_button_t *grid, ui_button_t *settings,
                       ui_button_t *modal,
                       pointer_state_t *pointers, hid_gamepad_t *gp,
                       int dir, float cw) {
    int target = pager->current_page + dir;
    if (target < 0 || target >= cfg->page_count) {
        return;
    }

    clear_pointers(pointers);
    release_all_buttons(grid, settings, modal, gp);

    pager->anim_from_page = pager->current_page;
    pager->current_page = target;
    pager->anim_start_offset = (dir > 0) ? cw : -cw;
    pager->anim_from_offset = (dir > 0) ? -cw : cw;
    pager->anim_start_ms = SDL_GetTicks();
    pager->animating = true;
    pager->drag_dx = 0.0f;

    sync_grid_from_config(grid, cfg, pager->current_page);
}

static SDL_Texture *recreate_canvas(SDL_Renderer *renderer, SDL_Texture *old,
                                    int logical_w, int logical_h, int rotation) {
    if (old) {
        SDL_DestroyTexture(old);
        old = NULL;
    }
    if (rotation == 0) {
        return NULL;
    }
    SDL_Texture *tex = SDL_CreateTexture(renderer,
                                         SDL_PIXELFORMAT_RGBA8888,
                                         SDL_TEXTUREACCESS_TARGET,
                                         logical_w, logical_h);
    if (!tex) {
        fprintf(stderr, "[SDL3] SDL_CreateTexture(target) failed: %s\n", SDL_GetError());
        return NULL;
    }
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
    return tex;
}

static void render_sidebar(SDL_Renderer *r, int w, int h, int rotation, dash_page_t page) {
    bool on_left = sidebar_on_left(rotation);
    float sx = on_left ? 0.0f : content_width(w);
    float sw = on_left ? SIDEBAR_W : ((float)w - sx);
    float slot_h = (float)h / 3.0f;

    for (int slot = 0; slot < 3; slot++) {
        int pg = sidebar_slot_to_page(slot, on_left);
        bool active = ((int)page == pg);
        SDL_Color bg = active ? g_theme->btn_pressed : g_theme->surface;
        SDL_Color fg = active ? g_theme->text_inv : g_theme->text_muted;

        SDL_FRect rc = { sx, (float)slot * slot_h, sw, slot_h };
        set_color(r, bg);
        SDL_RenderFillRect(r, &rc);

        float cx = sx + sw * 0.5f;
        float cy = rc.y + rc.h * 0.5f;
        if (pg == PAGE_DASHBOARD) {
            draw_icon_gps(r, cx, cy, 24.0f, fg);
        } else if (pg == PAGE_BUTTONS) {
            draw_icon_grid(r, cx, cy, 22.0f, fg);
        } else {
            draw_icon_wrench(r, cx, cy, 24.0f, fg, bg);
        }
    }

    float div_x = on_left ? (sx + sw) : sx;
    set_color(r, g_theme->border);
    SDL_RenderLine(r, div_x, 0.0f, div_x, (float)h);
    SDL_RenderLine(r, sx, slot_h, sx + sw, slot_h);
    SDL_RenderLine(r, sx, slot_h * 2.0f, sx + sw, slot_h * 2.0f);
}

static void render_dashboard_page(SDL_Renderer *r, float ox, float cw, int h,
                                  const telemetry_t *tel, const map_data_t *map,
                                  int tel_page) {
    /* Top telemetry bar: 5 equal cells (SPEED | RPM | GEAR | TIME | FUEL) */
    SDL_FRect top = { ox, 0.0f, cw, TOP_BAR_H };
    set_color(r, g_theme->surface);
    SDL_RenderFillRect(r, &top);

    float cell_w = cw / 5.0f;
    char buf[32];

    /* 0: Speedometer */
    snprintf(buf, sizeof(buf), "%d", tel->speed_kmh);
    draw_text_centered(r, buf, ox + cell_w * 0.5f, 25.0f, 3.0f, g_theme->text_pri);
    draw_text_centered(r, "KM/H", ox + cell_w * 0.5f, 52.0f, 1.25f, g_theme->text_muted);

    /* 1: RPM counter + thin bar */
    float rpm_x = ox + cell_w;
    snprintf(buf, sizeof(buf), "%d", tel->rpm);
    draw_text_centered(r, buf, rpm_x + cell_w * 0.5f, 22.0f, 2.25f, g_theme->text_pri);
    SDL_FRect bar_bg = { rpm_x + 12.0f, 40.0f, cell_w - 24.0f, 8.0f };
    set_color(r, g_theme->bg);
    SDL_RenderFillRect(r, &bar_bg);
    set_color(r, g_theme->border);
    SDL_RenderRect(r, &bar_bg);
    if (tel->rpm > 0 && tel->rpm_max > 0) {
        float frac = (float)tel->rpm / (float)tel->rpm_max;
        if (frac > 1.0f) {
            frac = 1.0f;
        }
        SDL_FRect bar_fill = {
            bar_bg.x + 1.0f,
            bar_bg.y + 1.0f,
            (bar_bg.w - 2.0f) * frac,
            bar_bg.h - 2.0f
        };
        set_color(r, frac > 0.85f ? g_theme->accent_red : g_theme->text_pri);
        SDL_RenderFillRect(r, &bar_fill);
    }
    draw_text_centered(r, "RPM", rpm_x + cell_w * 0.5f, 58.0f, 1.0f, g_theme->text_muted);

    /* 2: Gear */
    float gear_x = ox + cell_w * 2.0f;
    if (tel->gear == 0) {
        snprintf(buf, sizeof(buf), "N");
    } else if (tel->gear < 0) {
        snprintf(buf, sizeof(buf), "R%d", -tel->gear);
    } else {
        snprintf(buf, sizeof(buf), "%d", tel->gear);
    }
    draw_text_centered(r, buf, gear_x + cell_w * 0.5f, 25.0f, 3.0f, g_theme->text_pri);
    draw_text_centered(r, "GEAR", gear_x + cell_w * 0.5f, 52.0f, 1.25f, g_theme->text_muted);

    /* 3: In-game time */
    float time_x = ox + cell_w * 3.0f;
    draw_text_centered(r, tel->game_time, time_x + cell_w * 0.5f, 25.0f, 2.25f, g_theme->text_pri);
    draw_text_centered(r, "TIME", time_x + cell_w * 0.5f, 52.0f, 1.25f, g_theme->text_muted);

    /* 4: Fuel + thin bar */
    float fuel_x = ox + cell_w * 4.0f;
    if (tel->fuel_pct >= 0) {
        snprintf(buf, sizeof(buf), "%d%%", tel->fuel_pct);
    } else {
        snprintf(buf, sizeof(buf), "--%%");
    }
    draw_text_centered(r, buf, fuel_x + cell_w * 0.5f, 22.0f, 2.25f, g_theme->text_pri);
    SDL_FRect fbar_bg = { fuel_x + 12.0f, 40.0f, cell_w - 24.0f, 8.0f };
    set_color(r, g_theme->bg);
    SDL_RenderFillRect(r, &fbar_bg);
    set_color(r, g_theme->border);
    SDL_RenderRect(r, &fbar_bg);
    if (tel->fuel_pct > 0) {
        float frac = (float)tel->fuel_pct / 100.0f;
        if (frac > 1.0f) {
            frac = 1.0f;
        }
        SDL_FRect fbar_fill = {
            fbar_bg.x + 1.0f,
            fbar_bg.y + 1.0f,
            (fbar_bg.w - 2.0f) * frac,
            fbar_bg.h - 2.0f
        };
        set_color(r, tel->fuel_pct <= 15 ? g_theme->accent_amb : g_theme->text_pri);
        SDL_RenderFillRect(r, &fbar_fill);
    }
    draw_text_centered(r, "FUEL", fuel_x + cell_w * 0.5f, 58.0f, 1.0f, g_theme->text_muted);

    /* Body below top bar */
    float body_y = TOP_BAR_H;
    float body_h = (float)h - body_y;
    float map_w = cw * 0.58f;
    float info_x = ox + map_w;
    float info_w = cw - map_w;

    /* Left: Map panel (light gray roads + blue active route + turn-by-turn badge) */
    SDL_FRect map_rc = { ox, body_y, map_w, body_h };
    if (map && (map->road_count > 0 || map->route_count > 0)) {
        SDL_Color road_col = (g_theme == &THEME_LIGHT)
            ? (SDL_Color){ 165, 165, 165, 255 }
            : (SDL_Color){ 115, 115, 115, 255 };
        SDL_Color route_col = { 59, 130, 246, 255 }; /* blue route */
        map_render(r, map, map_rc,
                   tel->truck_x, tel->truck_z, tel->heading_deg,
                   g_theme->bg, road_col, route_col, g_theme->text_pri);
    } else {
        set_color(r, g_theme->bg);
        SDL_RenderFillRect(r, &map_rc);
        draw_text_centered(r, "MAP", ox + map_w * 0.5f, body_y + body_h * 0.5f, 2.5f, g_theme->text_muted);
    }

    if (tel->nav_maneuver != NAV_NONE && tel->nav_dist_m <= 3000u) {
        SDL_FRect nav_box = { ox + 12.0f, body_y + 12.0f, 118.0f, 118.0f };
        set_color(r, g_theme->surface);
        SDL_RenderFillRect(r, &nav_box);
        set_color(r, g_theme->border);
        SDL_RenderRect(r, &nav_box);

        draw_nav_arrow(r, nav_box.x + nav_box.w * 0.5f, nav_box.y + 44.0f,
                       60.0f, tel->nav_maneuver, g_theme->text_pri);

        char dbuf[24];
        if (tel->nav_dist_m >= 1000u) {
            snprintf(dbuf, sizeof(dbuf), "%.1f KM", (float)tel->nav_dist_m / 1000.0f);
        } else {
            snprintf(dbuf, sizeof(dbuf), "%u M", (unsigned)tel->nav_dist_m);
        }
        draw_text_centered(r, dbuf,
                           nav_box.x + nav_box.w * 0.5f, nav_box.y + 98.0f,
                           1.5f, g_theme->text_pri);
    }

    /* Right panel: borderless scrollable 3-page telemetry (0=lights, 1=drive, 2=job) */
    SDL_FRect info_rc = { info_x, body_y, info_w, body_h };
    set_color(r, g_theme->surface);
    SDL_RenderFillRect(r, &info_rc);

    float dots_h = 28.0f;
    float inner_h = body_h - dots_h;

    if (tel_page == 0) {
        SDL_Color unlit_col = (g_theme == &THEME_LIGHT)
            ? (SDL_Color){ 185, 185, 185, 255 }
            : (SDL_Color){  56,  56,  56, 255 };
        SDL_Color blue_col = { 59, 130, 246, 255 };

        /* Top row inside telemetry panel: Cruise + set speed + ACC */
        float assist_h = 56.0f;
        float assist_cy = body_y + assist_h * 0.5f + 4.0f;
        SDL_Color cc_col = tel->cruise_on ? g_theme->accent_grn : unlit_col;
        SDL_Color acc_col = (tel->cruise_on && tel->acc_on) ? g_theme->accent_grn : unlit_col;

        draw_telltale_cruise(r, info_x + 32.0f, assist_cy, 32.0f, cc_col);
        if (tel->cruise_speed_kmh > 0) {
            snprintf(buf, sizeof(buf), "%d", tel->cruise_speed_kmh);
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        draw_text_left(r, buf, info_x + 56.0f, assist_cy - 6.0f, 2.0f,
                       tel->cruise_on ? g_theme->text_pri : unlit_col);
        draw_text_left(r, "ACC", info_x + 56.0f, assist_cy + 13.0f, 1.0f, acc_col);

        /* Compact borderless 5x2 grid of remaining 10 ETS2 telltale lights */
        float grid_y = body_y + assist_h + 12.0f;
        float grid_h = inner_h - assist_h - 20.0f;

        bool active[10] = {
            tel->blinker_left,
            tel->park_brake,
            tel->blinker_right,
            tel->lights_on,
            tel->high_beam,
            tel->beacon_on,
            tel->hazard_on,
            tel->retarder_on,
            tel->diff_lock,
            tel->warning_on
        };
        SDL_Color lit_col[10] = {
            g_theme->accent_grn, /* left blinker */
            g_theme->accent_red, /* park brake */
            g_theme->accent_grn, /* right blinker */
            g_theme->accent_grn, /* low beam */
            blue_col,            /* high beam */
            g_theme->accent_amb, /* beacon */
            g_theme->accent_red, /* hazard */
            g_theme->accent_amb, /* retarder */
            g_theme->accent_amb, /* diff lock */
            g_theme->accent_amb  /* warning */
        };

        const int tcols = 5;
        const int trows = 2;
        float pad_x = 8.0f;
        float tw = (info_w - pad_x * 2.0f) / (float)tcols;
        float th = grid_h / (float)trows;
        float icon_s = (tw < th ? tw : th) * 0.56f;
        if (icon_s > 36.0f) {
            icon_s = 36.0f;
        }

        for (int i = 0; i < 10; i++) {
            int c = i % tcols;
            int rw = i / tcols;
            float icx = info_x + pad_x + ((float)c + 0.5f) * tw;
            float icy = grid_y + ((float)rw + 0.5f) * th;
            SDL_Color ic = active[i] ? lit_col[i] : unlit_col;
            switch (i) {
            case 0: draw_telltale_blinker(r, icx, icy, icon_s * 0.85f, false, ic); break;
            case 1: draw_telltale_park(r, icx, icy, icon_s, ic); break;
            case 2: draw_telltale_blinker(r, icx, icy, icon_s * 0.85f, true, ic); break;
            case 3: draw_telltale_lights(r, icx, icy, icon_s, ic); break;
            case 4: draw_telltale_highbeam(r, icx, icy, icon_s, ic); break;
            case 5: draw_telltale_beacon(r, icx, icy, icon_s, ic); break;
            case 6: draw_telltale_hazard(r, icx, icy, icon_s, ic); break;
            case 7: draw_telltale_retarder(r, icx, icy, icon_s, ic); break;
            case 8: draw_telltale_difflock(r, icx, icy, icon_s, ic); break;
            case 9: draw_telltale_warn(r, icx, icy, icon_s, ic); break;
            default: break;
            }
        }
    } else if (tel_page == 1) {
        /* Page 2: Borderless drive info list */
        float pad_y = 20.0f;
        float rrow_h = (inner_h - pad_y * 2.0f) / 5.0f;
        const char *labels[5] = { "TRIP", "RANGE", "AVG FUEL", "ETA", "REST" };
        char vals[5][32];
        if (tel->trip_km >= 0) {
            snprintf(vals[0], sizeof(vals[0]), "%d KM", tel->trip_km);
        } else {
            snprintf(vals[0], sizeof(vals[0]), "-- KM");
        }
        if (tel->range_km >= 0) {
            snprintf(vals[1], sizeof(vals[1]), "%d KM", tel->range_km);
        } else {
            snprintf(vals[1], sizeof(vals[1]), "-- KM");
        }
        if (tel->avg_fuel >= 0.0f) {
            snprintf(vals[2], sizeof(vals[2]), "%.1f L", tel->avg_fuel);
        } else {
            snprintf(vals[2], sizeof(vals[2]), "-- L");
        }
        snprintf(vals[3], sizeof(vals[3]), "%s", tel->eta[0] ? tel->eta : "--:--");
        snprintf(vals[4], sizeof(vals[4]), "%s", tel->rest_time[0] ? tel->rest_time : "--:--");

        for (int i = 0; i < 5; i++) {
            float cy = body_y + pad_y + ((float)i + 0.5f) * rrow_h;
            draw_text_left(r, labels[i], info_x + 20.0f, cy, 1.5f, g_theme->text_muted);
            draw_text_right(r, vals[i], info_x + info_w - 20.0f, cy, 1.75f, g_theme->text_pri);
        }
    } else {
        /* Page 3: Borderless job info */
        if (!tel->job_active) {
            draw_text_centered(r, "NO ACTIVE JOB",
                               info_x + info_w * 0.5f, body_y + inner_h * 0.45f,
                               1.75f, g_theme->text_muted);
            draw_text_centered(r, "AWAITING DISPATCH",
                               info_x + info_w * 0.5f, body_y + inner_h * 0.57f,
                               1.25f, g_theme->border);
        } else {
            float pad_y = 14.0f;
            float rrow_h = (inner_h - pad_y * 2.0f) / 6.0f;
            const char *labels[6] = { "CARGO", "FROM", "TO", "MASS", "LEFT", "PAY" };
            char vals[6][40];
            snprintf(vals[0], sizeof(vals[0]), "%s",
                     tel->job_cargo[0] ? tel->job_cargo : "--");
            snprintf(vals[1], sizeof(vals[1]), "%s",
                     tel->job_source[0] ? tel->job_source : "--");
            snprintf(vals[2], sizeof(vals[2]), "%s",
                     tel->job_dest[0] ? tel->job_dest : "--");
            if (tel->job_damage_pct > 0) {
                snprintf(vals[3], sizeof(vals[3]), "%.1fT  %u%%",
                         (float)tel->job_mass_kg / 1000.0f,
                         (unsigned)tel->job_damage_pct);
            } else {
                snprintf(vals[3], sizeof(vals[3]), "%.1f T",
                         (float)tel->job_mass_kg / 1000.0f);
            }
            if (tel->job_deadline_min != 0xFFFFFFFFu) {
                unsigned h_rem = tel->job_deadline_min / 60u;
                unsigned m_rem = tel->job_deadline_min % 60u;
                snprintf(vals[4], sizeof(vals[4]), "%u KM %02u:%02u",
                         (unsigned)tel->job_remaining_km, h_rem, m_rem);
            } else {
                snprintf(vals[4], sizeof(vals[4]), "%u KM",
                         (unsigned)tel->job_remaining_km);
            }
            snprintf(vals[5], sizeof(vals[5]), "%u EUR", (unsigned)tel->job_income);

            for (int i = 0; i < 6; i++) {
                float cy = body_y + pad_y + ((float)i + 0.5f) * rrow_h;
                SDL_Color vc = g_theme->text_pri;
                if (i == 3 && tel->job_damage_pct > 0) {
                    vc = g_theme->accent_amb;
                } else if (i == 5) {
                    vc = g_theme->accent_grn;
                }
                draw_text_left(r, labels[i], info_x + 14.0f, cy, 1.25f, g_theme->text_muted);
                draw_text_right(r, vals[i], info_x + info_w - 14.0f, cy, 1.25f, vc);
            }
        }
    }

    /* Tiny minimal page dots at bottom of right panel */
    float dot_y = body_y + body_h - dots_h * 0.5f;
    float mid_x = info_x + info_w * 0.5f;
    for (int d = 0; d < 3; d++) {
        draw_filled_circle(r, mid_x + (float)(d - 1) * 16.0f, dot_y, 3.5f,
                           tel_page == d ? g_theme->text_pri : g_theme->border);
    }

    /* Only outer structural 1px dividers (no cell borders inside telemetry panel) */
    set_color(r, g_theme->border);
    for (int i = 1; i < 5; i++) {
        float x = ox + cell_w * (float)i;
        SDL_RenderLine(r, x, 0.0f, x, TOP_BAR_H);
    }
    SDL_RenderLine(r, ox, TOP_BAR_H, ox + cw, TOP_BAR_H);
    SDL_RenderLine(r, info_x, TOP_BAR_H, info_x, (float)h);
}

static void render_single_grid_page(SDL_Renderer *r,
                                    const btn_page_cfg_t *pg,
                                    const ui_button_t *live_grid,
                                    float ox, float vy, float cw, float vh,
                                    float x_offset) {
    float bw = cw / (float)GRID_COLS;
    float bh = vh / (float)GRID_ROWS;

    for (int row = 0; row < GRID_ROWS; row++) {
        for (int col = 0; col < GRID_COLS; col++) {
            int i = row * GRID_COLS + col;
            const btn_cfg_t *cfg_b = &pg->btns[i];
            bool pressed = (live_grid != NULL) && live_grid[i].pressed;

            SDL_FRect rc = {
                ox + x_offset + (float)col * bw,
                vy + (float)row * bh,
                bw,
                bh
            };

            SDL_Color fill = pressed ? g_theme->btn_pressed : g_theme->surface;
            SDL_Color text_col = pressed ? g_theme->text_inv : g_theme->text_pri;
            set_color(r, fill);
            SDL_RenderFillRect(r, &rc);

            if (pressed) {
                SDL_FRect ind = { rc.x, rc.y, rc.w, 5.0f };
                set_color(r, g_theme->accent_amb);
                SDL_RenderFillRect(r, &ind);
            }

            float cx = rc.x + rc.w * 0.5f;
            float cy = rc.y + rc.h * 0.5f;
            bool has_label = (cfg_b->label[0] != '\0');

            if (cfg_b->icon_tex) {
                float icon_size = has_label ? 56.0f : 72.0f;
                if (icon_size > rc.h * 0.58f) {
                    icon_size = rc.h * 0.58f;
                }
                if (cfg_b->tint_mono) {
                    bool is_default_mono = (cfg_b->color.r == 235 &&
                                            cfg_b->color.g == 235 &&
                                            cfg_b->color.b == 235);
                    SDL_Color tint = pressed
                        ? g_theme->text_inv
                        : (is_default_mono ? g_theme->text_pri : cfg_b->color);
                    SDL_SetTextureColorMod(cfg_b->icon_tex, tint.r, tint.g, tint.b);
                } else {
                    SDL_SetTextureColorMod(cfg_b->icon_tex, 255, 255, 255);
                }

                float iy = has_label ? (cy - 14.0f - icon_size * 0.5f) : (cy - icon_size * 0.5f);
                SDL_FRect dst = { cx - icon_size * 0.5f, iy, icon_size, icon_size };
                if (!SDL_RenderTexture(r, cfg_b->icon_tex, NULL, &dst)) {
                    static bool logged_tex_err = false;
                    if (!logged_tex_err) {
                        fprintf(stderr, "[render] SDL_RenderTexture failed: %s\n", SDL_GetError());
                        logged_tex_err = true;
                    }
                }

                if (has_label) {
                    draw_text_centered(r, cfg_b->label, cx, cy + icon_size * 0.42f + 4.0f,
                                       1.5f, text_col);
                }
            } else if (has_label) {
                draw_text_centered(r, cfg_b->label, cx, cy, 1.75f, text_col);
            }
        }
    }

    set_color(r, g_theme->border);
    for (int c = 1; c < GRID_COLS; c++) {
        float x = ox + x_offset + (float)c * bw;
        SDL_RenderLine(r, x, vy, x, vy + vh);
    }
    for (int row = 1; row < GRID_ROWS; row++) {
        float y = vy + (float)row * bh;
        SDL_RenderLine(r, ox + x_offset, y, ox + x_offset + cw, y);
    }
}

static void render_volume_bar(SDL_Renderer *r, float ox, float cw, int h, int rotation,
                              const dash_config_t *cfg, int cur_page) {
    bool on_top = vol_bar_on_top(rotation);
    float by = on_top ? 0.0f : ((float)h - VOL_BAR_H);

    SDL_FRect bar = { ox, by, cw, VOL_BAR_H };
    set_color(r, g_theme->bg);
    SDL_RenderFillRect(r, &bar);

    bool has_prev = (cur_page > 0);
    bool has_next = (cur_page < cfg->page_count - 1);

    float cy = by + VOL_BAR_H * 0.5f;
    float rx0 = 0.0f, rx1 = 0.0f;
    vol_rocker_bounds(ox, cw, rotation, &rx0, &rx1);
    float rmid = (rx0 + rx1) * 0.5f;

    /* Highlighted rocker zone aligned with physical volume buttons */
    SDL_FRect rocker = { rx0, by, rx1 - rx0, VOL_BAR_H };
    set_color(r, g_theme->surface);
    SDL_RenderFillRect(r, &rocker);

    SDL_Color prev_col = has_prev ? g_theme->text_pri : g_theme->border;
    SDL_Color next_col = has_next ? g_theme->text_pri : g_theme->border;
    draw_chevron(r, (rx0 + rmid) * 0.5f, cy, 10.0f, false, prev_col);
    draw_chevron(r, (rmid + rx1) * 0.5f, cy, 10.0f, true, next_col);

    /* Vertical boundary ticks framing each volume key */
    set_color(r, g_theme->border);
    SDL_RenderLine(r, rx0, by, rx0, by + VOL_BAR_H);
    SDL_RenderLine(r, rmid, by, rmid, by + VOL_BAR_H);
    SDL_RenderLine(r, rx1, by, rx1, by + VOL_BAR_H);

    /* Page name + count on the opposite side */
    char mid_buf[64];
    snprintf(mid_buf, sizeof(mid_buf), "%s  %d/%d",
             cfg->pages[cur_page].name, cur_page + 1, cfg->page_count);
    if (rotation == 270) {
        draw_text_left(r, mid_buf, ox + 16.0f, cy, 1.0f, g_theme->text_muted);
    } else {
        draw_text_right(r, mid_buf, ox + cw - 16.0f, cy, 1.0f, g_theme->text_muted);
    }

    float line_y = on_top ? (by + VOL_BAR_H) : by;
    set_color(r, g_theme->border);
    SDL_RenderLine(r, ox, line_y, ox + cw, line_y);
}

static void render_buttons_page(SDL_Renderer *r, float ox, float cw, int h, int rotation,
                                const dash_config_t *cfg,
                                const pager_state_t *pager,
                                const ui_button_t *grid) {
    float vy = grid_viewport_y(rotation);
    float vh = grid_viewport_h(h);

    SDL_Rect clip = { (int)ox, (int)vy, (int)cw, (int)vh };
    SDL_SetRenderClipRect(r, &clip);

    if (pager->animating) {
        float t = (float)(SDL_GetTicks() - pager->anim_start_ms) / SLIDE_ANIM_MS;
        if (t > 1.0f) {
            t = 1.0f;
        }
        float ease = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
        float cur_x = pager->anim_start_offset * (1.0f - ease);
        float from_x = pager->anim_from_offset * ease;

        render_single_grid_page(r, &cfg->pages[pager->anim_from_page], NULL,
                                ox, vy, cw, vh, from_x);
        render_single_grid_page(r, &cfg->pages[pager->current_page], grid,
                                ox, vy, cw, vh, cur_x);

        float seam = (cur_x > 0.0f) ? (ox + cur_x) : (ox + cur_x + cw);
        set_color(r, g_theme->border);
        SDL_RenderLine(r, seam, vy, seam, vy + vh);
    } else if (pager->swipe_dragging && fabsf(pager->drag_dx) > 0.5f) {
        float dx = pager->drag_dx;
        render_single_grid_page(r, &cfg->pages[pager->current_page], NULL,
                                ox, vy, cw, vh, dx);
        if (dx < 0.0f && pager->current_page < cfg->page_count - 1) {
            render_single_grid_page(r, &cfg->pages[pager->current_page + 1], NULL,
                                    ox, vy, cw, vh, dx + cw);
            set_color(r, g_theme->border);
            SDL_RenderLine(r, ox + dx + cw, vy, ox + dx + cw, vy + vh);
        } else if (dx > 0.0f && pager->current_page > 0) {
            render_single_grid_page(r, &cfg->pages[pager->current_page - 1], NULL,
                                    ox, vy, cw, vh, dx - cw);
            set_color(r, g_theme->border);
            SDL_RenderLine(r, ox + dx, vy, ox + dx, vy + vh);
        }
    } else {
        render_single_grid_page(r, &cfg->pages[pager->current_page], grid,
                                ox, vy, cw, vh, 0.0f);
    }

    SDL_SetRenderClipRect(r, NULL);
    render_volume_bar(r, ox, cw, h, rotation, cfg, pager->current_page);
}

typedef struct {
    bool available;
    bool charging;
    int percent;
    Uint64 last_poll_ms;
} battery_status_t;

static bool read_sysfs_line(const char *path, char *buf, size_t buf_len) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return false;
    }
    bool ok = (fgets(buf, (int)buf_len, fp) != NULL);
    fclose(fp);
    if (!ok) {
        return false;
    }
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    return true;
}

static void poll_battery_status(battery_status_t *bat) {
    Uint64 now = SDL_GetTicks();
    if (bat->last_poll_ms != 0 && (now - bat->last_poll_ms) < 5000) {
        return;
    }
    bat->last_poll_ms = now;
    bat->available = false;
    bat->charging = false;
    bat->percent = -1;

    DIR *dir = opendir("/sys/class/power_supply");
    if (!dir) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        char path[320];
        char val[64];
        snprintf(path, sizeof(path), "/sys/class/power_supply/%s/type", ent->d_name);
        if (!read_sysfs_line(path, val, sizeof(val)) || strcmp(val, "Battery") != 0) {
            continue;
        }
        snprintf(path, sizeof(path), "/sys/class/power_supply/%s/capacity", ent->d_name);
        if (read_sysfs_line(path, val, sizeof(val))) {
            int p = atoi(val);
            if (p < 0) p = 0;
            if (p > 100) p = 100;
            bat->percent = p;
            bat->available = true;
        }
        snprintf(path, sizeof(path), "/sys/class/power_supply/%s/status", ent->d_name);
        if (read_sysfs_line(path, val, sizeof(val))) {
            if (strcmp(val, "Charging") == 0 || strcmp(val, "Full") == 0) {
                bat->charging = true;
            }
        }
        if (bat->available) {
            break;
        }
    }
    closedir(dir);
}

static void draw_battery_indicator(SDL_Renderer *r, float right_x, float cy) {
    static battery_status_t bat = { 0 };
    poll_battery_status(&bat);

    const float bw = 34.0f;
    const float bh = 18.0f;
    const float nub_w = 3.0f;
    const float nub_h = 8.0f;
    float bx = right_x - nub_w - bw;
    float by = cy - bh * 0.5f;

    SDL_Color col = g_theme->text_muted;
    char txt[16];
    if (!bat.available) {
        snprintf(txt, sizeof(txt), "N/A");
    } else {
        snprintf(txt, sizeof(txt), "%d%%", bat.percent);
        if (bat.charging) {
            col = g_theme->accent_grn;
        } else if (bat.percent <= 15) {
            col = g_theme->accent_red;
        } else if (bat.percent <= 30) {
            col = g_theme->accent_amb;
        } else {
            col = g_theme->text_pri;
        }
    }

    draw_text_right(r, txt, bx - 10.0f, cy, 1.75f, col);

    /* Battery outline + terminal nub */
    set_color(r, col);
    SDL_FRect body = { bx, by, bw, bh };
    SDL_RenderRect(r, &body);
    SDL_FRect nub = { bx + bw, cy - nub_h * 0.5f, nub_w, nub_h };
    SDL_RenderFillRect(r, &nub);

    /* Charge fill bar */
    if (bat.available && bat.percent > 0) {
        float inner_max = bw - 6.0f;
        float fill_w = inner_max * ((float)bat.percent / 100.0f);
        if (fill_w < 2.0f) {
            fill_w = 2.0f;
        }
        SDL_FRect fill = { bx + 3.0f, by + 3.0f, fill_w, bh - 6.0f };
        SDL_RenderFillRect(r, &fill);
    }

    /* Small charging bolt overlay when charging */
    if (bat.available && bat.charging) {
        float mx = bx + bw * 0.5f;
        SDL_Color bolt = g_theme->bg;
        draw_thick_line(r, mx + 2.0f, by + 3.0f, mx - 2.0f, cy, 2.0f, bolt);
        draw_thick_line(r, mx - 2.0f, cy, mx + 2.0f, cy, 2.0f, bolt);
        draw_thick_line(r, mx + 2.0f, cy, mx - 2.0f, by + bh - 3.0f, 2.0f, bolt);
    }
}

static void render_settings_page(SDL_Renderer *r, float ox, float cw, int h,
                                 int rotation,
                                 const ui_button_t *settings,
                                 const hid_gamepad_t *gp,
                                 bool usb_enabled,
                                 const bt_hid_t *bt,
                                 bool light_mode,
                                 float scroll_y) {
    (void)scroll_y;
    float view_h = (float)h - SET_HEADER_H;

    SDL_FRect list_bg = { ox, SET_HEADER_H, cw, view_h };
    set_color(r, g_theme->surface);
    SDL_RenderFillRect(r, &list_bg);

    for (int i = 0; i < SETTINGS_BTN_COUNT; i++) {
        const ui_button_t *b = &settings[i];
        bool is_power = (b->hid_button == ACTION_POWEROFF);
        SDL_Color fill = g_theme->surface;
        SDL_Color lbl_col = g_theme->text_muted;
        SDL_Color val_col = g_theme->text_pri;

        if (b->pressed) {
            fill = is_power ? g_theme->accent_red : g_theme->btn_pressed;
            lbl_col = is_power ? (SDL_Color){ 255, 255, 255, 255 } : g_theme->text_inv;
            val_col = lbl_col;
        } else if (is_power) {
            lbl_col = g_theme->accent_red;
        } else if (b->hid_button == ACTION_EXIT) {
            lbl_col = g_theme->text_pri;
        }

        set_color(r, fill);
        SDL_RenderFillRect(r, &b->rect);

        float cy = b->rect.y + b->rect.h * 0.5f;
        draw_text_left(r, b->label, ox + 20.0f, cy, 2.0f, lbl_col);

        if (b->hid_button == ACTION_USB_TOGGLE) {
            const char *v = !usb_enabled ? "OFF" : (gp->dry_run ? "DRY-RUN" : "ON");
            SDL_Color vc = b->pressed ? val_col
                : (!usb_enabled ? g_theme->text_muted
                   : (gp->dry_run ? g_theme->accent_amb : g_theme->accent_grn));
            draw_text_right(r, v, ox + cw - 20.0f, cy, 2.0f, vc);
        } else if (b->hid_button == ACTION_BLUETOOTH) {
            const char *v = bt->connected ? bt->connected_name
                : (bt->discoverable ? "DISCOVERABLE" : "OFF");
            SDL_Color vc = b->pressed ? val_col
                : (bt->connected ? g_theme->accent_grn
                   : (bt->discoverable ? g_theme->accent_amb : g_theme->text_muted));
            draw_text_right(r, v, ox + cw - 20.0f, cy, 1.75f, vc);
        } else if (b->hid_button == ACTION_DEVICE_NAME) {
            draw_text_right(r, bt->device_name, ox + cw - 20.0f, cy, 1.75f, val_col);
        } else if (b->hid_button == ACTION_THEME) {
            draw_text_right(r, light_mode ? "LIGHT" : "DARK", ox + cw - 20.0f, cy, 2.0f, val_col);
        }
    }

    /* 1px horizontal dividers */
    set_color(r, g_theme->border);
    for (int i = 0; i < SETTINGS_BTN_COUNT; i++) {
        SDL_RenderLine(r, ox, settings[i].rect.y, ox + cw, settings[i].rect.y);
    }

    /* Subtle 3px scrollbar thumb on edge opposite the sidebar */
    float max_s = settings_max_scroll(h);
    if (max_s > 0.0f) {
        float total_h = (float)SET_TOTAL_ROWS * SET_ROW_H;
        float thumb_h = view_h * (view_h / total_h);
        if (thumb_h < 24.0f) {
            thumb_h = 24.0f;
        }
        float thumb_y = SET_HEADER_H + (scroll_y / max_s) * (view_h - thumb_h);
        float sb_x = sidebar_on_left(rotation) ? (ox + cw - 4.0f) : (ox + 1.0f);
        SDL_FRect thumb = { sb_x, thumb_y, 3.0f, thumb_h };
        set_color(r, g_theme->text_muted);
        SDL_RenderFillRect(r, &thumb);
    }

    /* Fixed header on top (cleanly masks rows scrolled above SET_HEADER_H) */
    SDL_FRect hdr = { ox, 0.0f, cw, SET_HEADER_H };
    set_color(r, g_theme->bg);
    SDL_RenderFillRect(r, &hdr);
    draw_text_left(r, "SETTINGS", ox + 20.0f, SET_HEADER_H * 0.5f, 2.25f, g_theme->text_pri);
    draw_battery_indicator(r, ox + cw - 20.0f, SET_HEADER_H * 0.5f);
    set_color(r, g_theme->border);
    SDL_RenderLine(r, ox, SET_HEADER_H, ox + cw, SET_HEADER_H);
}

static void render_frame(SDL_Renderer *r, int w, int h,
                         dash_page_t page,
                         const telemetry_t *tel,
                         const map_data_t *map,
                         int tel_page,
                         const dash_config_t *cfg,
                         const pager_state_t *pager,
                         const ui_button_t *grid,
                         const ui_button_t *settings,
                         const prompt_modal_t *pm,
                         const touch_kbd_t *kbd,
                         bool light_mode,
                         bool usb_enabled,
                         const bt_hid_t *bt,
                         float settings_scroll_y,
                         const hid_gamepad_t *gp,
                         int rotation) {
    g_theme = light_mode ? &THEME_LIGHT : &THEME_DARK;
    set_color(r, g_theme->bg);
    SDL_RenderClear(r);

    if (kbd && kbd->active) {
        kbd_render(r, kbd, w, h,
                   g_theme->bg, g_theme->surface, g_theme->border,
                   g_theme->text_pri, g_theme->text_muted,
                   g_theme->text_inv, g_theme->btn_pressed);
        return;
    }

    if (pm && pm->active) {
        prompt_render(r, pm, w, h, sidebar_on_left(rotation),
                      g_theme->bg, g_theme->surface, g_theme->border,
                      g_theme->text_pri, g_theme->text_muted,
                      g_theme->text_inv, g_theme->btn_pressed,
                      g_theme->accent_red);
        return;
    }

    float ox = content_x(rotation);
    float cw = content_width(w);
    switch (page) {
    case PAGE_DASHBOARD:
        render_dashboard_page(r, ox, cw, h, tel, map, tel_page);
        break;
    case PAGE_BUTTONS:
        render_buttons_page(r, ox, cw, h, rotation, cfg, pager, grid);
        break;
    case PAGE_SETTINGS:
        render_settings_page(r, ox, cw, h, rotation, settings, gp,
                             usb_enabled, bt, light_mode, settings_scroll_y);
        break;
    }

    render_sidebar(r, w, h, rotation, page);
}

static bool parse_rotation_arg(const char *arg, int *out_rot) {
    char *end = NULL;
    long val = strtol(arg, &end, 10);
    if (!end || *end != '\0') {
        return false;
    }
    if (val == 0 || val == 90 || val == 180 || val == 270) {
        *out_rot = (int)val;
        return true;
    }
    return false;
}

static void print_usage(const char *prog) {
    printf("Usage: %s [options]\n"
           "  --hid <path>              HID gadget device (default: /dev/hidg0)\n"
           "  --config <dir>            Button config directory (default: config)\n"
           "  --fbdev <path>            Direct Linux framebuffer mode (e.g. /dev/fb0)\n"
           "  --touch <path|auto>       Evdev touchscreen for --fbdev (default: auto)\n"
           "  --rotate <0|90|180|270>   Screen rotation degrees (default: auto)\n"
           "  --dump-descriptor <path>  Write raw HID report descriptor and exit\n"
           "  --help                    Show this help\n",
           prog);
}

static void sync_ets2_context_popup(telemetry_t *tel, prompt_modal_t *pm,
                                    const touch_kbd_t *kbd) {
    if (tel->context_action == ETS2_CTX_NONE) {
        tel->dismissed_ctx = ETS2_CTX_NONE;
        if (pm->active && pm->kind == PROMPT_ETS2_ACTION) {
            prompt_close(pm);
        }
        return;
    }
    if (pm->active || (kbd && kbd->active) || tel->context_action == tel->dismissed_ctx) {
        return;
    }
    switch (tel->context_action) {
    case ETS2_CTX_REFUEL:
        prompt_open(pm, PROMPT_ETS2_ACTION, "FUEL STATION", "HOLD TO REFUEL",
                    "REFUEL", false, NULL, false, "DISMISS", false);
        break;
    case ETS2_CTX_SLEEP:
        prompt_open(pm, PROMPT_ETS2_ACTION, "REST STOP", "STOP TO SLEEP?",
                    "SLEEP", false, NULL, false, "DISMISS", false);
        break;
    case ETS2_CTX_SERVICE:
        prompt_open(pm, PROMPT_ETS2_ACTION, "SERVICE STATION", "OPEN REPAIR?",
                    "SERVICE", false, NULL, false, "DISMISS", false);
        break;
    case ETS2_CTX_FERRY:
        prompt_open(pm, PROMPT_ETS2_ACTION, "FERRY PORT", "BOARD FERRY?",
                    "BOARD", false, NULL, false, "DISMISS", false);
        break;
    case ETS2_CTX_DELIVER:
        prompt_open(pm, PROMPT_ETS2_ACTION, "DELIVERY ZONE", "UNLOAD CARGO?",
                    "DELIVER", false, NULL, false, "DISMISS", false);
        break;
    case ETS2_CTX_JOB:
        prompt_open(pm, PROMPT_ETS2_ACTION, "COMPANY", "OPEN JOB MENU?",
                    "OPEN", false, NULL, false, "DISMISS", false);
        break;
    default:
        break;
    }
}

static void open_ferry_list_modal(prompt_modal_t *pm, const char *config_dir, int initial_sel) {
    char path[384];
    const char *dir = (config_dir && config_dir[0] != '\0') ? config_dir : "config";
    snprintf(path, sizeof(path), "%s/map/ferries.conf", dir);

    char names_buf[PROMPT_MAX_LIST][32];
    char meta_buf[PROMPT_MAX_LIST][20];
    const char *names[PROMPT_MAX_LIST];
    const char *meta[PROMPT_MAX_LIST];
    int count = 0;

    FILE *fp = fopen(path, "r");
    if (fp) {
        char line[256];
        while (count < PROMPT_MAX_LIST && fgets(line, sizeof(line), fp)) {
            if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
                continue;
            }
            char *nl = strpbrk(line, "\r\n");
            if (nl) *nl = '\0';
            /* src_id|src_name|dst_id|dst_name|price_eur|time_min|dist_km */
            char *tok[7] = { 0 };
            int nt = 0;
            char *p = line;
            while (nt < 7 && p) {
                tok[nt++] = p;
                char *bar = strchr(p, '|');
                if (!bar) break;
                *bar = '\0';
                p = bar + 1;
            }
            if (nt >= 5 && tok[3][0] != '\0') {
                snprintf(names_buf[count], sizeof(names_buf[count]), "%s", tok[3]);
                snprintf(meta_buf[count], sizeof(meta_buf[count]), "%s EUR", tok[4]);
                names[count] = names_buf[count];
                meta[count] = meta_buf[count];
                count++;
            }
        }
        fclose(fp);
    }

    if (count == 0) {
        static const char *const default_names[] = {
            "DOVER", "CALAIS", "NEWCASTLE", "IJMUIDEN", "ROTTERDAM", "HARWICH"
        };
        static const char *const default_meta[] = {
            "580 EUR", "580 EUR", "1050 EUR", "1050 EUR", "890 EUR", "790 EUR"
        };
        prompt_open_list(pm, PROMPT_FERRY_LIST, "FERRY DESTINATIONS",
                         default_names, default_meta, 6, initial_sel);
        return;
    }

    prompt_open_list(pm, PROMPT_FERRY_LIST, "FERRY DESTINATIONS",
                     names, meta, count, initial_sel);
}

static void handle_prompt_slot(prompt_modal_t *pm, int slot,
                               bool *usb_enabled, hid_gamepad_t *gp,
                               const char *hid_path, bt_hid_t *bt,
                               bool *do_poweroff, bool *quit,
                               bool is_fbdev) {
    static int ferry_last_sel = 0;
    static char ferry_sel_label[64] = "";
    if (!pm->active || slot < 0 || slot > 2 || !pm->opts[slot]) {
        return;
    }
    prompt_kind_t kind = pm->kind;

    /* In-place UP/DOWN scrolling for ferry destination list */
    if (kind == PROMPT_FERRY_LIST) {
        if (slot == 0) {
            if (pm->list_sel > 0) {
                pm->list_sel--;
            }
            return;
        }
        if (slot == 2) {
            if (pm->list_sel + 1 < pm->list_count) {
                pm->list_sel++;
            }
            return;
        }
        /* slot 1 = OK -> open confirmation modal */
        ferry_last_sel = pm->list_sel;
        if (pm->list_meta[ferry_last_sel][0] != '\0') {
            snprintf(ferry_sel_label, sizeof(ferry_sel_label), "%s  %s",
                     pm->list_items[ferry_last_sel],
                     pm->list_meta[ferry_last_sel]);
        } else {
            snprintf(ferry_sel_label, sizeof(ferry_sel_label), "%s",
                     pm->list_items[ferry_last_sel]);
        }
        prompt_open(pm, PROMPT_FERRY_CONFIRM, "BOARD FERRY?", ferry_sel_label,
                    "CONFIRM", false, NULL, false, "BACK", false);
        return;
    }

    bool is_ferry_entry = (kind == PROMPT_ETS2_ACTION &&
                           strcmp(pm->title, "FERRY PORT") == 0);
    prompt_close(pm);

    switch (kind) {
    case PROMPT_POWEROFF:
        if (slot == 0) {
            *do_poweroff = true;
            *quit = true;
        }
        break;
    case PROMPT_BT_CONNECTED:
        if (slot == 0) {
            bt_hid_disconnect(bt);
            bt_hid_start_discoverable(bt);
            prompt_open(pm, PROMPT_BT_DISCOVERABLE,
                        "DISCOVERABLE AS", bt->device_name,
                        NULL, false, NULL, false, "DISMISS", false);
        }
        break;
    case PROMPT_BT_DISCOVERABLE:
        if (slot == 0) {
            /* Stop Bluetooth discovery */
            bt_hid_stop(bt);
        }
        /* slot 2 = DISMISS (stays discoverable in background until connected or cancelled) */
        break;
    case PROMPT_CONFIRM_DISABLE_USB:
        if (slot == 0) {
            /* Disable USB HID and start Bluetooth discoverable */
            if (*usb_enabled) {
                hid_gamepad_close(gp);
                *usb_enabled = false;
            }
            bt_hid_start_discoverable(bt);
            prompt_open(pm, PROMPT_BT_DISCOVERABLE,
                        "DISCOVERABLE AS", bt->device_name,
                        NULL, false, NULL, false, "DISMISS", false);
        }
        break;
    case PROMPT_CONFIRM_DISABLE_BT:
        if (slot == 0) {
            /* Stop Bluetooth and re-enable USB HID */
            bt_hid_stop(bt);
            if (!*usb_enabled) {
                hid_gamepad_open(gp, hid_path);
                *usb_enabled = true;
            }
            (void)is_fbdev;
        }
        break;
    case PROMPT_ETS2_ACTION:
        if (slot == 0) {
            if (is_ferry_entry) {
                open_ferry_list_modal(pm, "config", 0);
            } else {
                hid_gamepad_set_button(gp, ETS2_CTX_HID_BUTTON, true);
                SDL_Delay(50);
                hid_gamepad_set_button(gp, ETS2_CTX_HID_BUTTON, false);
            }
        }
        break;
    case PROMPT_FERRY_CONFIRM:
        if (slot == 0) {
            hid_gamepad_set_button(gp, ETS2_CTX_HID_BUTTON, true);
            SDL_Delay(50);
            hid_gamepad_set_button(gp, ETS2_CTX_HID_BUTTON, false);
        } else if (slot == 2) {
            open_ferry_list_modal(pm, "config", ferry_last_sel);
        }
        break;
    default:
        break;
    }
}

static int run_fbdev_mode(const char *fb_path, const char *touch_path,
                          const char *hid_path, const char *config_dir,
                          int rotation_arg) {
    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGUSR1, handle_reload);

    /* Ensure on-screen keyboard (buffyboard) does not fight fbdev or touch input */
    bool buffy_was_running = (system("pidof buffyboard >/dev/null 2>&1") == 0);
    if (buffy_was_running) {
        printf("[fbdev] stopping buffyboard\n");
        fflush(stdout);
        (void)system("sudo -n rc-service buffyboard stop >/dev/null 2>&1 || true");
        (void)system("sudo -n pkill -9 -x buffyboard >/dev/null 2>&1 || true");
    }

    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    fbdev_backend_t fb;
    if (!fbdev_open(&fb, fb_path, touch_path)) {
        SDL_Quit();
        return 1;
    }

    hid_gamepad_t gp;
    hid_gamepad_open(&gp, hid_path);

    telemetry_rx_t tel_rx;
    telemetry_rx_open(&tel_rx, TELEMETRY_UDP_PORT);

    int win_w = fb.fb_w;
    int win_h = fb.fb_h;
    int rotation = rotation_arg;
    if (rotation < 0) {
        rotation = (win_h > win_w) ? 270 : 0;
    }

    int logical_w = win_w;
    int logical_h = win_h;
    compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);

    SDL_Surface *surface = SDL_CreateSurface(logical_w, logical_h, fb.sdl_format);
    if (!surface) {
        fprintf(stderr, "SDL_CreateSurface failed: %s\n", SDL_GetError());
        hid_gamepad_close(&gp);
        fbdev_close(&fb);
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
    if (!renderer) {
        fprintf(stderr, "SDL_CreateSoftwareRenderer failed: %s\n", SDL_GetError());
        SDL_DestroySurface(surface);
        hid_gamepad_close(&gp);
        fbdev_close(&fb);
        SDL_Quit();
        return 1;
    }
    printf("[SDL3] renderer: %s (fbdev direct, rot=%d, logical=%dx%d)\n",
           SDL_GetRendererName(renderer), rotation, logical_w, logical_h);

    dash_config_t cfg;
    dash_config_load(&cfg, renderer, config_dir);

    map_data_t map;
    map_data_load(&map, config_dir);

    pager_state_t pager;
    memset(&pager, 0, sizeof(pager));
    pager.swipe_finger_id = -1;

    float settings_scroll_y = 0.0f;
    bool set_drag_tracking = false;
    bool set_dragging = false;
    float set_drag_start_y = 0.0f;
    float set_drag_start_scroll = 0.0f;

    bool usb_enabled = true;
    bt_hid_t bt;
    bt_hid_init(&bt, config_dir);
    prompt_modal_t pm;
    memset(&pm, 0, sizeof(pm));
    touch_kbd_t kbd;
    memset(&kbd, 0, sizeof(kbd));
    Uint64 last_bt_poll_ms = 0;

    ui_button_t grid[GRID_BTN_COUNT];
    ui_button_t settings[SETTINGS_BTN_COUNT];
    memset(grid, 0, sizeof(grid));
    sync_grid_from_config(grid, &cfg, pager.current_page);
    init_settings_buttons(settings);
    layout_grid_buttons(grid, logical_w, logical_h, rotation);
    layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);

    telemetry_t tel = {
        .connected     = false,
        .speed_kmh     = 0,
        .rpm           = 0,
        .rpm_max       = 2500,
        .gear          = 0,
        .game_time     = "--:--",
        .fuel_pct      = -1,
        .trip_km       = -1,
        .range_km      = -1,
        .avg_fuel      = -1.0f,
        .eta           = "--:--",
        .rest_time     = "--:--",
    };
    int tel_page = 0;
    dash_page_t page = PAGE_DASHBOARD;

    pointer_state_t pointers[MAX_POINTERS];
    memset(pointers, 0, sizeof(pointers));

    ui_actions_t act;
    memset(&act, 0, sizeof(act));
    bool light_mode = false;
    bool tel_drag_tracking = false;
    bool tel_drag_swiped = false;
    float tel_drag_start_x = 0.0f;
    bool refuel_held = false;
    bool pm_touch_slot0 = false;
    bool do_poweroff = false;
    int pending_rot = -1;
    Uint64 last_accel_ms = 0;

    bool hid_cursor = false;
    if (isatty(STDOUT_FILENO)) {
        printf("\033[?25l");
        fflush(stdout);
        hid_cursor = true;
    }

    while (!act.quit && !g_stop) {
        telemetry_packet_t pkt;
        telemetry_job_packet_t jpkt;
        int rx_mask = telemetry_rx_poll(&tel_rx, &pkt, &jpkt);
        if (rx_mask & 1) {
            apply_telemetry_packet(&tel, &pkt);
            if (map.route_count >= 3) {
                int local_nav = NAV_NONE;
                uint32_t local_dist = 0;
                map_compute_next_turn(&map, tel.truck_x, tel.truck_z, 3000.0f,
                                      &local_nav, &local_dist);
                tel.nav_maneuver = local_nav;
                tel.nav_dist_m = local_dist;
            }
            if (tel.context_action == ETS2_CTX_NONE &&
                map.poi_count > 0 && tel.speed_kmh < 5) {
                tel.context_action = map_find_nearby_poi(&map, tel.truck_x, tel.truck_z, 20.0f);
            }
            sync_ets2_context_popup(&tel, &pm, &kbd);
        }
        if (rx_mask & 2) {
            apply_job_packet(&tel, &jpkt);
        }

        if (g_reload) {
            g_reload = 0;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            dash_config_free(&cfg);
            dash_config_load(&cfg, renderer, config_dir);
            map_data_free(&map);
            map_data_load(&map, config_dir);
            if (pager.current_page >= cfg.page_count) {
                pager.current_page = cfg.page_count - 1;
            }
            pager.animating = false;
            pager.swipe_dragging = false;
            pager.drag_dx = 0.0f;
            sync_grid_from_config(grid, &cfg, pager.current_page);
            printf("[config] hot-reloaded (%d page(s))\n", cfg.page_count);
            fflush(stdout);
        }

        if (bt.enabled) {
            Uint64 now_ms = SDL_GetTicks();
            if (now_ms - last_bt_poll_ms >= 3000) {
                last_bt_poll_ms = now_ms;
                bool was_conn = bt.connected;
                bt_hid_poll_status(&bt);
                if (!was_conn && bt.connected && pm.active && pm.kind == PROMPT_BT_DISCOVERABLE) {
                    prompt_close(&pm);
                }
            }
        }

        if (pager.animating && (float)(SDL_GetTicks() - pager.anim_start_ms) >= SLIDE_ANIM_MS) {
            pager.animating = false;
        }

        if (rotation_arg < 0 && !pm.active && !kbd.active) {
            Uint64 now_ms = SDL_GetTicks();
            if (now_ms - last_accel_ms >= 250) {
                last_accel_ms = now_ms;
                int accel_rot = rotation;
                if (fbdev_poll_accel_rotation(rotation, &accel_rot)) {
                    pending_rot = accel_rot;
                    act.do_rotate = true;
                }
            }
        }

        int next_page = -1;
        int vol_ev = 0;
        if (fbdev_poll_menu_keys(&fb, &next_page, &vol_ev)) {
            if (pm.active) {
                if (next_page >= 0) {
                    if (pm.kind == PROMPT_ETS2_ACTION &&
                        tel.context_action == ETS2_CTX_REFUEL &&
                        next_page == 0) {
                        /* Hold-to-fill: handled continuously via fb.top_btn_held below */
                    } else {
                        if (pm.kind == PROMPT_ETS2_ACTION) {
                            tel.dismissed_ctx = tel.context_action;
                        }
                        handle_prompt_slot(&pm, next_page, &usb_enabled, &gp, hid_path,
                                           &bt, &do_poweroff, &act.quit, true);
                    }
                }
            } else if (!kbd.active) {
                if (next_page >= 0 && next_page != (int)page) {
                    clear_pointers(pointers);
                    release_all_buttons(grid, settings, NULL, &gp);
                    pager.swipe_tracking = false;
                    pager.swipe_dragging = false;
                    pager.drag_dx = 0.0f;
                    page = (dash_page_t)next_page;
                }
                if (vol_ev != 0 && page == PAGE_BUTTONS) {
                    int dir = (rotation == 270) ? vol_ev : -vol_ev;
                    pager_step(&pager, &cfg, grid, settings, NULL, pointers, &gp,
                               dir, content_width(logical_w));
                } else if (vol_ev != 0 && page == PAGE_DASHBOARD) {
                    int dir = (rotation == 270) ? vol_ev : -vol_ev;
                    if (dir > 0) {
                        map.scale *= 1.35f;
                        if (map.scale > 4.0f) map.scale = 4.0f;
                    } else {
                        map.scale /= 1.35f;
                        if (map.scale < 0.08f) map.scale = 0.08f;
                    }
                }
            }
        }

        if (fbdev_poll_touch(&fb)) {
            if (kbd.active) {
                static bool prev_kbd_s0 = false;
                bool s0 = fb.slots[0].active;
                if (s0 && !prev_kbd_s0) {
                    float lx, ly;
                    map_to_logical(fb.slots[0].sx, fb.slots[0].sy,
                                   win_w, win_h, rotation, &lx, &ly);
                    int kret = kbd_handle_tap(&kbd, logical_w, logical_h, lx, ly);
                    if (kret == 1 && kbd.buf[0] != '\0') {
                        bt_hid_save_name(&bt, kbd.buf);
                    }
                }
                prev_kbd_s0 = s0;
            } else if (pm.active) {
                static bool prev_pm_s0 = false;
                static int pm_down_slot = -1;
                bool s0 = fb.slots[0].active;
                bool on_left = sidebar_on_left(rotation);
                if (s0) {
                    float lx, ly;
                    map_to_logical(fb.slots[0].sx, fb.slots[0].sy,
                                   win_w, win_h, rotation, &lx, &ly);
                    int slot = prompt_hit_test(&pm, logical_w, logical_h, on_left, lx, ly);
                    if (!prev_pm_s0) {
                        pm_down_slot = slot;
                    }
                    for (int i = 0; i < 3; i++) {
                        pm.opt_pressed[i] = (i == slot);
                    }
                    pm_touch_slot0 = (slot == 0);
                } else if (prev_pm_s0) {
                    pm_touch_slot0 = false;
                    for (int i = 0; i < 3; i++) {
                        pm.opt_pressed[i] = false;
                    }
                    if (pm_down_slot >= 0) {
                        int chosen = pm_down_slot;
                        pm_down_slot = -1;
                        if (pm.kind == PROMPT_ETS2_ACTION &&
                            tel.context_action == ETS2_CTX_REFUEL &&
                            chosen == 0) {
                            /* Keep popup open after releasing REFUEL so user can top up again */
                        } else {
                            if (pm.kind == PROMPT_ETS2_ACTION) {
                                tel.dismissed_ctx = tel.context_action;
                            }
                            handle_prompt_slot(&pm, chosen, &usb_enabled, &gp, hid_path,
                                               &bt, &do_poweroff, &act.quit, true);
                        }
                    }
                }
                prev_pm_s0 = s0;
            } else {
                float cw = content_width(logical_w);
                bool switched_page = false;

                for (int s = 0; s < FBDEV_MAX_SLOTS && s < MAX_POINTERS; s++) {
                    if (fb.slots[s].active) {
                        float lx, ly;
                        map_to_logical(fb.slots[s].sx, fb.slots[s].sy,
                                       win_w, win_h, rotation, &lx, &ly);
                        int sb = sidebar_hit_test(logical_w, logical_h, rotation, lx, ly);
                        if (sb >= 0 && sb != (int)page) {
                            clear_pointers(pointers);
                            release_all_buttons(grid, settings, NULL, &gp);
                            pager.swipe_tracking = false;
                            pager.swipe_dragging = false;
                            pager.drag_dx = 0.0f;
                            page = (dash_page_t)sb;
                            switched_page = true;
                            break;
                        }
                    }
                }

                if (!switched_page && page == PAGE_DASHBOARD) {
                    float ox = content_x(rotation);
                    float cw = content_width(logical_w);
                    float info_x = ox + cw * 0.58f;
                    bool s0_active = fb.slots[0].active;
                    static bool prev_tel_s0 = false;
                    float s0_lx = 0.0f, s0_ly = 0.0f;
                    if (s0_active) {
                        map_to_logical(fb.slots[0].sx, fb.slots[0].sy,
                                       win_w, win_h, rotation, &s0_lx, &s0_ly);
                    }

                    if (s0_active && !prev_tel_s0 && s0_lx >= info_x && s0_ly >= TOP_BAR_H) {
                        tel_drag_tracking = true;
                        tel_drag_swiped = false;
                        tel_drag_start_x = s0_lx;
                    } else if (s0_active && tel_drag_tracking && !tel_drag_swiped) {
                        float dx = s0_lx - tel_drag_start_x;
                        if (dx < -32.0f && tel_page < 2) {
                            tel_page++;
                            tel_drag_swiped = true;
                        } else if (dx > 32.0f && tel_page > 0) {
                            tel_page--;
                            tel_drag_swiped = true;
                        }
                    } else if (!s0_active && prev_tel_s0 && tel_drag_tracking) {
                        if (!tel_drag_swiped) {
                            /* Quick tap on right panel cycles pages 0 -> 1 -> 2 -> 0 */
                            tel_page = (tel_page + 1) % 3;
                        }
                        tel_drag_tracking = false;
                        tel_drag_swiped = false;
                    }
                    prev_tel_s0 = s0_active;
                } else if (!switched_page && page == PAGE_BUTTONS) {
                    bool s0_active = fb.slots[0].active;
                    static bool prev_s0_active = false;
                    float s0_lx = 0.0f, s0_ly = 0.0f;
                    if (s0_active) {
                        map_to_logical(fb.slots[0].sx, fb.slots[0].sy,
                                       win_w, win_h, rotation, &s0_lx, &s0_ly);
                    }

                    bool vol_tapped = false;
                    static int pending_tap_btn = -1;
                    if (s0_active && !prev_s0_active) {
                        int vdir = vol_bar_hit_test(logical_w, logical_h, rotation, s0_lx, s0_ly);
                        if (vdir != 0) {
                            pager_step(&pager, &cfg, grid, settings, NULL, pointers, &gp, vdir, cw);
                            vol_tapped = true;
                            pending_tap_btn = -1;
                        } else {
                            pager.swipe_tracking = true;
                            pager.swipe_dragging = false;
                            pager.swipe_start_x = s0_lx;
                            pager.swipe_start_y = s0_ly;
                            pager.drag_dx = 0.0f;
                            pending_tap_btn = hit_test(grid, GRID_BTN_COUNT, s0_lx, s0_ly);
                            for (int i = 0; i < GRID_BTN_COUNT; i++) {
                                grid[i].pressed = (i == pending_tap_btn);
                            }
                        }
                    } else if (s0_active && pager.swipe_tracking) {
                        float dx = s0_lx - pager.swipe_start_x;
                        float dy = s0_ly - pager.swipe_start_y;
                        if (!pager.swipe_dragging && fabsf(dx) > SWIPE_THRESHOLD_PX && fabsf(dx) > fabsf(dy)) {
                            pager.swipe_dragging = true;
                            pending_tap_btn = -1;
                            clear_pointers(pointers);
                            for (int i = 0; i < GRID_BTN_COUNT; i++) {
                                grid[i].pressed = false;
                            }
                        }
                        if (pager.swipe_dragging) {
                            if ((dx > 0.0f && pager.current_page == 0) ||
                                (dx < 0.0f && pager.current_page == cfg.page_count - 1)) {
                                pager.drag_dx = dx * 0.25f;
                            } else {
                                pager.drag_dx = dx;
                            }
                        }
                    } else if (!s0_active && prev_s0_active && pager.swipe_tracking) {
                        if (pager.swipe_dragging) {
                            float dx = pager.drag_dx;
                            pager.swipe_dragging = false;
                            pager.drag_dx = 0.0f;
                            if (dx < -cw * 0.22f && pager.current_page < cfg.page_count - 1) {
                                clear_pointers(pointers);
                                release_all_buttons(grid, settings, NULL, &gp);
                                pager.anim_from_page = pager.current_page;
                                pager.current_page++;
                                pager.anim_start_offset = dx + cw;
                                pager.anim_from_offset = dx;
                                pager.anim_start_ms = SDL_GetTicks();
                                pager.animating = true;
                                sync_grid_from_config(grid, &cfg, pager.current_page);
                            } else if (dx > cw * 0.22f && pager.current_page > 0) {
                                clear_pointers(pointers);
                                release_all_buttons(grid, settings, NULL, &gp);
                                pager.anim_from_page = pager.current_page;
                                pager.current_page--;
                                pager.anim_start_offset = dx - cw;
                                pager.anim_from_offset = dx;
                                pager.anim_start_ms = SDL_GetTicks();
                                pager.animating = true;
                                sync_grid_from_config(grid, &cfg, pager.current_page);
                            }
                        } else if (pending_tap_btn >= 0 && pending_tap_btn < GRID_BTN_COUNT) {
                            /* Fire HID click only on clean finger lift-off (not during swipe) */
                            int hb = grid[pending_tap_btn].hid_button;
                            if (hb >= 0) {
                                hid_gamepad_set_button(&gp, hb, true);
                                SDL_Delay(35);
                                hid_gamepad_set_button(&gp, hb, false);
                            }
                        }
                        for (int i = 0; i < GRID_BTN_COUNT; i++) {
                            grid[i].pressed = false;
                        }
                        pending_tap_btn = -1;
                        pager.swipe_tracking = false;
                    }
                    prev_s0_active = s0_active;
                    (void)vol_tapped;
                } else if (!switched_page && page == PAGE_SETTINGS) {
                    bool s0_active = fb.slots[0].active;
                    static bool prev_set_s0 = false;
                    float s0_ly = 0.0f;
                    if (s0_active) {
                        float dummy_lx = 0.0f;
                        map_to_logical(fb.slots[0].sx, fb.slots[0].sy,
                                       win_w, win_h, rotation, &dummy_lx, &s0_ly);
                    }

                    if (s0_active && !prev_set_s0 && s0_ly >= SET_HEADER_H) {
                        set_drag_tracking = true;
                        set_dragging = false;
                        set_drag_start_y = s0_ly;
                        set_drag_start_scroll = settings_scroll_y;
                    } else if (s0_active && set_drag_tracking) {
                        float dy = s0_ly - set_drag_start_y;
                        if (!set_dragging && fabsf(dy) > SET_DRAG_THRESH_PX) {
                            set_dragging = true;
                            clear_pointers(pointers);
                            release_all_buttons(grid, settings, NULL, &gp);
                        }
                        if (set_dragging) {
                            settings_scroll_y = clamp_settings_scroll(set_drag_start_scroll - dy, logical_h);
                            layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
                        }
                    } else if (!s0_active && prev_set_s0) {
                        set_drag_tracking = false;
                        set_dragging = false;
                    }
                    prev_set_s0 = s0_active;

                    if (!set_dragging) {
                        clear_pointers(pointers);
                        for (int s = 0; s < FBDEV_MAX_SLOTS && s < MAX_POINTERS; s++) {
                            if (fb.slots[s].active) {
                                float lx, ly;
                                map_to_logical(fb.slots[s].sx, fb.slots[s].sy,
                                               win_w, win_h, rotation, &lx, &ly);
                                if (ly >= SET_HEADER_H) {
                                    pointers[s].active = true;
                                    pointers[s].is_mouse = false;
                                    pointers[s].finger_id = (SDL_FingerID)s;
                                    pointers[s].button_idx = hit_test(settings, SETTINGS_BTN_COUNT, lx, ly);
                                }
                            }
                        }
                        update_page_buttons(settings, SETTINGS_BTN_COUNT, pointers, &gp, &act);
                    }
                }
            }
        }

        /* Continuous hold-to-fill state for ETS2_CTX_REFUEL */
        bool want_refuel = (pm.active &&
                            pm.kind == PROMPT_ETS2_ACTION &&
                            tel.context_action == ETS2_CTX_REFUEL &&
                            (fb.top_btn_held || pm_touch_slot0));
        if (want_refuel != refuel_held) {
            refuel_held = want_refuel;
            hid_gamepad_set_button(&gp, ETS2_CTX_HID_BUTTON, refuel_held);
        }
        if (pm.active && pm.kind == PROMPT_ETS2_ACTION &&
            tel.context_action == ETS2_CTX_REFUEL) {
            pm.opt_pressed[0] = refuel_held;
        }

        if (act.tap_usb) {
            act.tap_usb = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            if (usb_enabled) {
                hid_gamepad_close(&gp);
                usb_enabled = false;
            } else if (bt.connected || bt.discoverable) {
                prompt_open(&pm, PROMPT_CONFIRM_DISABLE_BT,
                            "BLUETOOTH IS ACTIVE", "DISCONNECT BT FIRST?",
                            "DISCONNECT BT", true, NULL, false, "KEEP BT", false);
            } else {
                hid_gamepad_open(&gp, hid_path);
                usb_enabled = true;
            }
        }
        if (act.tap_bluetooth) {
            act.tap_bluetooth = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            if (bt.connected) {
                prompt_open(&pm, PROMPT_BT_CONNECTED,
                            "CONNECTED TO", bt.connected_name,
                            "DISCONNECT", true, NULL, false, "DISMISS", false);
            } else if (bt.discoverable) {
                prompt_open(&pm, PROMPT_BT_DISCOVERABLE,
                            "DISCOVERABLE AS", bt.device_name,
                            "STOP BT", true, NULL, false, "DISMISS", false);
            } else if (usb_enabled) {
                prompt_open(&pm, PROMPT_CONFIRM_DISABLE_USB,
                            "USB IS CONNECTED", "DISCONNECT USB FIRST?",
                            "DISCONNECT USB", true, NULL, false, "KEEP USB", false);
            } else {
                bt_hid_start_discoverable(&bt);
                prompt_open(&pm, PROMPT_BT_DISCOVERABLE,
                            "DISCOVERABLE AS", bt.device_name,
                            NULL, false, NULL, false, "DISMISS", false);
            }
        }
        if (act.tap_device_name) {
            act.tap_device_name = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            kbd_open(&kbd, "DEVICE NAME", bt.device_name);
        }
        if (act.toggle_theme) {
            act.toggle_theme = false;
            light_mode = !light_mode;
        }
        if (act.open_poweroff_modal) {
            act.open_poweroff_modal = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            prompt_open(&pm, PROMPT_POWEROFF,
                        "SHUT DOWN DEVICE?", NULL,
                        "SHUT DOWN", true, NULL, false, "CANCEL", false);
        }

        if (act.do_rotate) {
            act.do_rotate = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            if (pending_rot == 90 || pending_rot == 270) {
                rotation = pending_rot;
            } else {
                rotation = (rotation == 270) ? 90 : 270;
            }
            pending_rot = -1;
            compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);

            dash_config_free(&cfg);
            SDL_DestroyRenderer(renderer);
            SDL_DestroySurface(surface);
            surface = SDL_CreateSurface(logical_w, logical_h, fb.sdl_format);
            renderer = surface ? SDL_CreateSoftwareRenderer(surface) : NULL;
            if (!surface || !renderer) {
                fprintf(stderr, "Failed to recreate surface/renderer on rotate: %s\n",
                        SDL_GetError());
                break;
            }
            dash_config_reload_textures(&cfg, renderer);
            settings_scroll_y = clamp_settings_scroll(settings_scroll_y, logical_h);
            layout_grid_buttons(grid, logical_w, logical_h, rotation);
            layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
        }

        render_frame(renderer, logical_w, logical_h, page, &tel, &map, tel_page,
                     &cfg, &pager, grid, settings, &pm, &kbd,
                     light_mode, usb_enabled, &bt,
                     settings_scroll_y, &gp, rotation);
        SDL_RenderPresent(renderer);
        fbdev_present(&fb, surface, rotation);
        SDL_Delay(16);
    }

    if (hid_cursor) {
        printf("\033[?25h");
        fflush(stdout);
    }
    dash_config_free(&cfg);
    if (renderer) {
        SDL_DestroyRenderer(renderer);
    }
    if (surface) {
        SDL_DestroySurface(surface);
    }
    map_data_free(&map);
    telemetry_rx_close(&tel_rx);
    hid_gamepad_close(&gp);
    fbdev_close(&fb);
    SDL_Quit();
    if (do_poweroff) {
        printf("[power] shutting down device...\n");
        fflush(stdout);
        (void)system("sudo -n poweroff");
        return 0;
    }
    if (buffy_was_running) {
        (void)system("sudo -n rc-service buffyboard start >/dev/null 2>&1 || true");
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *hid_path = "/dev/hidg0";
    const char *config_dir = "config";
    const char *fb_path = NULL;
    const char *touch_path = "auto";
    int rotation_arg = -1; /* auto */

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--hid") == 0 && i + 1 < argc) {
            hid_path = argv[++i];
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_dir = argv[++i];
        } else if (strcmp(argv[i], "--fbdev") == 0) {
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                fb_path = argv[++i];
            } else {
                fb_path = "/dev/fb0";
            }
        } else if (strcmp(argv[i], "--touch") == 0 && i + 1 < argc) {
            touch_path = argv[++i];
        } else if (strcmp(argv[i], "--rotate") == 0 && i + 1 < argc) {
            if (!parse_rotation_arg(argv[++i], &rotation_arg)) {
                fprintf(stderr, "Invalid --rotate value: %s (use 0, 90, 180, or 270)\n",
                        argv[i]);
                return 1;
            }
        } else if (strcmp(argv[i], "--dump-descriptor") == 0 && i + 1 < argc) {
            return hid_gamepad_write_descriptor(argv[++i]) ? 0 : 1;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        }
    }

    if (fb_path) {
        return run_fbdev_mode(fb_path, touch_path, hid_path, config_dir, rotation_arg);
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    const char *video_driver = SDL_GetCurrentVideoDriver();
    bool is_kmsdrm = (video_driver && strcmp(video_driver, "kmsdrm") == 0);
    printf("[SDL3] video driver: %s\n", video_driver ? video_driver : "unknown");

    SDL_WindowFlags win_flags = is_kmsdrm ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_RESIZABLE;
    SDL_Window *window = SDL_CreateWindow("EuroTruckDash",
                                          DEFAULT_WIN_WIDTH, DEFAULT_WIN_HEIGHT,
                                          win_flags);
    if (!window) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *renderer = SDL_CreateRenderer(window, NULL);
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, SDL_SOFTWARE_RENDERER);
    }
    if (!renderer) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(renderer, 1);

    hid_gamepad_t gp;
    hid_gamepad_open(&gp, hid_path);

    telemetry_rx_t tel_rx;
    telemetry_rx_open(&tel_rx, TELEMETRY_UDP_PORT);

    dash_config_t cfg;
    dash_config_load(&cfg, renderer, config_dir);

    map_data_t map;
    map_data_load(&map, config_dir);

    pager_state_t pager;
    memset(&pager, 0, sizeof(pager));
    pager.swipe_finger_id = -1;

    ui_button_t grid[GRID_BTN_COUNT];
    ui_button_t settings[SETTINGS_BTN_COUNT];
    memset(grid, 0, sizeof(grid));
    sync_grid_from_config(grid, &cfg, pager.current_page);
    init_settings_buttons(settings);

    telemetry_t tel = {
        .connected     = false,
        .speed_kmh     = 0,
        .rpm           = 0,
        .rpm_max       = 2500,
        .gear          = 0,
        .game_time     = "--:--",
        .fuel_pct      = -1,
        .trip_km       = -1,
        .range_km      = -1,
        .avg_fuel      = -1.0f,
        .eta           = "--:--",
        .rest_time     = "--:--",
    };
    int tel_page = 0;
    dash_page_t page = PAGE_DASHBOARD;

    pointer_state_t pointers[MAX_POINTERS];
    memset(pointers, 0, sizeof(pointers));

    int win_w = DEFAULT_WIN_WIDTH;
    int win_h = DEFAULT_WIN_HEIGHT;
    SDL_GetWindowSize(window, &win_w, &win_h);

    int rotation = rotation_arg;
    if (rotation < 0) {
        rotation = (is_kmsdrm && win_h > win_w) ? 270 : 0;
    }

    float settings_scroll_y = 0.0f;
    bool usb_enabled = true;
    bt_hid_t bt;
    bt_hid_init(&bt, config_dir);
    prompt_modal_t pm;
    memset(&pm, 0, sizeof(pm));
    touch_kbd_t kbd;
    memset(&kbd, 0, sizeof(kbd));

    int logical_w = win_w;
    int logical_h = win_h;
    compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
    layout_grid_buttons(grid, logical_w, logical_h, rotation);
    layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);

    SDL_Texture *canvas = recreate_canvas(renderer, NULL, logical_w, logical_h, rotation);
    if (rotation != 0 && !canvas) {
        rotation = 0;
        compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
        layout_grid_buttons(grid, logical_w, logical_h, rotation);
        layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
    }

    ui_actions_t act;
    memset(&act, 0, sizeof(act));
    bool light_mode = false;
    bool dummy_poweroff = false;

    while (!act.quit) {
        telemetry_packet_t pkt;
        telemetry_job_packet_t jpkt;
        int rx_mask = telemetry_rx_poll(&tel_rx, &pkt, &jpkt);
        if (rx_mask & 1) {
            apply_telemetry_packet(&tel, &pkt);
            if (map.route_count >= 3) {
                int local_nav = NAV_NONE;
                uint32_t local_dist = 0;
                map_compute_next_turn(&map, tel.truck_x, tel.truck_z, 3000.0f,
                                      &local_nav, &local_dist);
                tel.nav_maneuver = local_nav;
                tel.nav_dist_m = local_dist;
            }
            if (tel.context_action == ETS2_CTX_NONE &&
                map.poi_count > 0 && tel.speed_kmh < 5) {
                tel.context_action = map_find_nearby_poi(&map, tel.truck_x, tel.truck_z, 20.0f);
            }
            sync_ets2_context_popup(&tel, &pm, &kbd);
        }
        if (rx_mask & 2) {
            apply_job_packet(&tel, &jpkt);
        }

        if (pager.animating && (float)(SDL_GetTicks() - pager.anim_start_ms) >= SLIDE_ANIM_MS) {
            pager.animating = false;
        }

        ui_button_t *active_btns = NULL;
        int active_count = 0;
        if (!pm.active && !kbd.active) {
            if (page == PAGE_BUTTONS) {
                active_btns = grid;
                active_count = GRID_BTN_COUNT;
            } else if (page == PAGE_SETTINGS) {
                active_btns = settings;
                active_count = SETTINGS_BTN_COUNT;
            }
        }

        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_EVENT_QUIT:
                act.quit = true;
                break;

            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                SDL_GetWindowSize(window, &win_w, &win_h);
                compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
                settings_scroll_y = clamp_settings_scroll(settings_scroll_y, logical_h);
                layout_grid_buttons(grid, logical_w, logical_h, rotation);
                layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
                canvas = recreate_canvas(renderer, canvas, logical_w, logical_h, rotation);
                break;

            case SDL_EVENT_MOUSE_WHEEL:
                if (!pm.active && !kbd.active && page == PAGE_SETTINGS) {
                    settings_scroll_y = clamp_settings_scroll(settings_scroll_y - e.wheel.y * 40.0f, logical_h);
                    layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
                }
                break;

            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (e.button.which == SDL_TOUCH_MOUSEID) {
                    break;
                }
                if (e.button.button == SDL_BUTTON_LEFT) {
                    float lx, ly;
                    map_to_logical(e.button.x, e.button.y, win_w, win_h, rotation, &lx, &ly);
                    if (kbd.active) {
                        int kret = kbd_handle_tap(&kbd, logical_w, logical_h, lx, ly);
                        if (kret == 1 && kbd.buf[0] != '\0') {
                            bt_hid_save_name(&bt, kbd.buf);
                        }
                        break;
                    }
                    if (pm.active) {
                        bool on_left = sidebar_on_left(rotation);
                        int slot = prompt_hit_test(&pm, logical_w, logical_h, on_left, lx, ly);
                        if (slot >= 0) {
                            if (pm.kind == PROMPT_ETS2_ACTION) {
                                tel.dismissed_ctx = tel.context_action;
                            }
                            handle_prompt_slot(&pm, slot, &usb_enabled, &gp, hid_path,
                                               &bt, &dummy_poweroff, &act.quit, false);
                        }
                        break;
                    }
                    {
                        int sb = sidebar_hit_test(logical_w, logical_h, rotation, lx, ly);
                        if (sb >= 0) {
                            if (sb != (int)page) {
                                clear_pointers(pointers);
                                release_all_buttons(grid, settings, NULL, &gp);
                                page = (dash_page_t)sb;
                            }
                            break;
                        }
                        if (page == PAGE_DASHBOARD) {
                            float ox = content_x(rotation);
                            float cw = content_width(logical_w);
                            if (lx >= ox + cw * 0.58f && ly >= TOP_BAR_H) {
                                tel_page = (tel_page + 1) % 3;
                                break;
                            }
                        }
                        if (page == PAGE_BUTTONS) {
                            int vdir = vol_bar_hit_test(logical_w, logical_h, rotation, lx, ly);
                            if (vdir != 0) {
                                pager_step(&pager, &cfg, grid, settings, NULL, pointers, &gp,
                                           vdir, content_width(logical_w));
                                break;
                            }
                        }
                    }
                    if (active_btns) {
                        int p = find_or_alloc_pointer(pointers, true, 0);
                        if (p >= 0) {
                            pointers[p].button_idx = hit_test(active_btns, active_count, lx, ly);
                            update_page_buttons(active_btns, active_count, pointers,
                                                &gp, &act);
                        }
                    }
                }
                break;

            case SDL_EVENT_MOUSE_MOTION:
                if (e.motion.which == SDL_TOUCH_MOUSEID || !active_btns) {
                    break;
                }
                if (e.motion.state & SDL_BUTTON_LMASK) {
                    float lx, ly;
                    map_to_logical(e.motion.x, e.motion.y, win_w, win_h, rotation, &lx, &ly);
                    int p = find_or_alloc_pointer(pointers, true, 0);
                    if (p >= 0) {
                        pointers[p].button_idx = hit_test(active_btns, active_count, lx, ly);
                        update_page_buttons(active_btns, active_count, pointers,
                                            &gp, &act);
                    }
                }
                break;

            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.which == SDL_TOUCH_MOUSEID || !active_btns) {
                    break;
                }
                if (e.button.button == SDL_BUTTON_LEFT) {
                    for (int i = 0; i < MAX_POINTERS; i++) {
                        if (pointers[i].active && pointers[i].is_mouse) {
                            pointers[i].active = false;
                            pointers[i].button_idx = -1;
                            break;
                        }
                    }
                    update_page_buttons(active_btns, active_count, pointers,
                                        &gp, &act);
                }
                break;

            case SDL_EVENT_KEY_DOWN:
                if (e.key.repeat) {
                    break;
                }
                if (kbd.active) {
                    if (e.key.key == SDLK_ESCAPE) {
                        kbd.active = false;
                    } else if (e.key.key == SDLK_BACKSPACE) {
                        size_t len = strlen(kbd.buf);
                        if (len > 0) {
                            kbd.buf[len - 1] = '\0';
                        }
                    } else if (e.key.key == SDLK_RETURN) {
                        if (kbd.buf[0] != '\0') {
                            bt_hid_save_name(&bt, kbd.buf);
                        }
                        kbd.active = false;
                    }
                    break;
                }
                if (pm.active) {
                    if (e.key.key == SDLK_ESCAPE) {
                        if (pm.kind == PROMPT_ETS2_ACTION) {
                            tel.dismissed_ctx = tel.context_action;
                        }
                        prompt_close(&pm);
                    } else if (e.key.key == SDLK_1) {
                        if (pm.kind == PROMPT_ETS2_ACTION) {
                            tel.dismissed_ctx = tel.context_action;
                        }
                        handle_prompt_slot(&pm, 0, &usb_enabled, &gp, hid_path,
                                           &bt, &dummy_poweroff, &act.quit, false);
                    } else if (e.key.key == SDLK_2) {
                        handle_prompt_slot(&pm, 1, &usb_enabled, &gp, hid_path,
                                           &bt, &dummy_poweroff, &act.quit, false);
                    } else if (e.key.key == SDLK_3) {
                        if (pm.kind == PROMPT_ETS2_ACTION) {
                            tel.dismissed_ctx = tel.context_action;
                        }
                        handle_prompt_slot(&pm, 2, &usb_enabled, &gp, hid_path,
                                           &bt, &dummy_poweroff, &act.quit, false);
                    }
                    break;
                }
                if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_Q) {
                    act.quit = true;
                } else if (e.key.key == SDLK_1) {
                    clear_pointers(pointers);
                    release_all_buttons(grid, settings, NULL, &gp);
                    page = PAGE_DASHBOARD;
                } else if (e.key.key == SDLK_2) {
                    clear_pointers(pointers);
                    release_all_buttons(grid, settings, NULL, &gp);
                    page = PAGE_BUTTONS;
                } else if (e.key.key == SDLK_3) {
                    clear_pointers(pointers);
                    release_all_buttons(grid, settings, NULL, &gp);
                    page = PAGE_SETTINGS;
                } else if (e.key.key == SDLK_LEFT && page == PAGE_DASHBOARD) {
                    if (tel_page > 0) tel_page--;
                } else if (e.key.key == SDLK_RIGHT && page == PAGE_DASHBOARD) {
                    if (tel_page < 2) tel_page++;
                } else if (e.key.key == SDLK_LEFT && page == PAGE_BUTTONS) {
                    pager_step(&pager, &cfg, grid, settings, NULL, pointers, &gp,
                               -1, content_width(logical_w));
                } else if (e.key.key == SDLK_RIGHT && page == PAGE_BUTTONS) {
                    pager_step(&pager, &cfg, grid, settings, NULL, pointers, &gp,
                               1, content_width(logical_w));
                } else if (e.key.key == SDLK_UP && page == PAGE_SETTINGS) {
                    settings_scroll_y = clamp_settings_scroll(settings_scroll_y - 48.0f, logical_h);
                    layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
                } else if (e.key.key == SDLK_DOWN && page == PAGE_SETTINGS) {
                    settings_scroll_y = clamp_settings_scroll(settings_scroll_y + 48.0f, logical_h);
                    layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
                } else if (e.key.key == SDLK_R) {
                    act.do_rotate = true;
                }
                break;

            default:
                break;
            }
        }

        if (act.tap_usb) {
            act.tap_usb = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            if (usb_enabled) {
                hid_gamepad_close(&gp);
                usb_enabled = false;
            } else if (bt.connected || bt.discoverable) {
                prompt_open(&pm, PROMPT_CONFIRM_DISABLE_BT,
                            "BLUETOOTH IS ACTIVE", "DISCONNECT BT FIRST?",
                            "DISCONNECT BT", true, NULL, false, "KEEP BT", false);
            } else {
                hid_gamepad_open(&gp, hid_path);
                usb_enabled = true;
            }
        }
        if (act.tap_bluetooth) {
            act.tap_bluetooth = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            if (bt.connected) {
                prompt_open(&pm, PROMPT_BT_CONNECTED,
                            "CONNECTED TO", bt.connected_name,
                            "DISCONNECT", true, NULL, false, "DISMISS", false);
            } else if (bt.discoverable) {
                prompt_open(&pm, PROMPT_BT_DISCOVERABLE,
                            "DISCOVERABLE AS", bt.device_name,
                            "STOP BT", true, NULL, false, "DISMISS", false);
            } else if (usb_enabled) {
                prompt_open(&pm, PROMPT_CONFIRM_DISABLE_USB,
                            "USB IS CONNECTED", "DISCONNECT USB FIRST?",
                            "DISCONNECT USB", true, NULL, false, "KEEP USB", false);
            } else {
                bt_hid_start_discoverable(&bt);
                prompt_open(&pm, PROMPT_BT_DISCOVERABLE,
                            "DISCOVERABLE AS", bt.device_name,
                            NULL, false, NULL, false, "DISMISS", false);
            }
        }
        if (act.tap_device_name) {
            act.tap_device_name = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            kbd_open(&kbd, "DEVICE NAME", bt.device_name);
        }
        if (act.toggle_theme) {
            act.toggle_theme = false;
            light_mode = !light_mode;
        }
        if (act.open_poweroff_modal) {
            act.open_poweroff_modal = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            prompt_open(&pm, PROMPT_POWEROFF,
                        "SHUT DOWN DEVICE?", NULL,
                        "SHUT DOWN", true, NULL, false, "CANCEL", false);
        }
        (void)dummy_poweroff;

        if (act.do_rotate) {
            act.do_rotate = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, NULL, &gp);
            rotation = (rotation == 270) ? 90 : 270;
            compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
            settings_scroll_y = clamp_settings_scroll(settings_scroll_y, logical_h);
            layout_grid_buttons(grid, logical_w, logical_h, rotation);
            layout_settings_buttons(settings, logical_w, logical_h, rotation, settings_scroll_y);
            canvas = recreate_canvas(renderer, canvas, logical_w, logical_h, rotation);
        }

        if (rotation != 0 && canvas) {
            SDL_SetRenderTarget(renderer, canvas);
            render_frame(renderer, logical_w, logical_h, page, &tel, &map, tel_page,
                         &cfg, &pager, grid, settings, &pm, &kbd,
                         light_mode, usb_enabled, &bt,
                         settings_scroll_y, &gp, rotation);
            SDL_SetRenderTarget(renderer, NULL);
            set_color(renderer, g_theme->bg);
            SDL_RenderClear(renderer);
            SDL_FRect dst = {
                ((float)win_w - (float)logical_w) * 0.5f,
                ((float)win_h - (float)logical_h) * 0.5f,
                (float)logical_w,
                (float)logical_h
            };
            SDL_RenderTextureRotated(renderer, canvas, NULL, &dst,
                                     (double)rotation, NULL, SDL_FLIP_NONE);
        } else {
            render_frame(renderer, logical_w, logical_h, page, &tel, &map, tel_page,
                         &cfg, &pager, grid, settings, &pm, &kbd,
                         light_mode, usb_enabled, &bt,
                         settings_scroll_y, &gp, rotation);
        }

        SDL_RenderPresent(renderer);
        SDL_Delay(16);
    }

    dash_config_free(&cfg);
    if (canvas) {
        SDL_DestroyTexture(canvas);
    }
    map_data_free(&map);
    telemetry_rx_close(&tel_rx);
    hid_gamepad_close(&gp);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
