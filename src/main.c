#include "fbdev_backend.h"
#include "hid_gamepad.h"

#include <SDL3/SDL.h>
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
#define TOP_BAR_H          64.0f

#define GRID_COLS          4
#define GRID_ROWS          3
#define GRID_BTN_COUNT     (GRID_COLS * GRID_ROWS) /* 12 generic joypad buttons */
#define SETTINGS_BTN_COUNT 2 /* ROTATE, EXIT */
#define MAX_BUTTONS        GRID_BTN_COUNT

#define ACTION_EXIT       (-1)
#define ACTION_ROTATE     (-2)

typedef enum {
    PAGE_DASHBOARD = 0,
    PAGE_BUTTONS   = 1,
    PAGE_SETTINGS  = 2,
} dash_page_t;

/* Clean flat monochrome palette with minimal purposeful color accents */
static const SDL_Color COL_BG          = {  10,  10,  10, 255 };
static const SDL_Color COL_SURFACE     = {  20,  20,  20, 255 };
static const SDL_Color COL_BORDER      = {  58,  58,  58, 255 };
static const SDL_Color COL_TEXT_MUTED  = { 136, 136, 136, 255 };
static const SDL_Color COL_TEXT_PRI    = { 235, 235, 235, 255 };
static const SDL_Color COL_TEXT_INV    = {  10,  10,  10, 255 };
static const SDL_Color COL_BTN_PRESSED = { 232, 232, 232, 255 };
static const SDL_Color COL_ACCENT_AMB  = { 245, 158,  11, 255 };
static const SDL_Color COL_ACCENT_GRN  = {  34, 197,  94, 255 };
static const SDL_Color COL_ACCENT_RED  = { 220,  38,  38, 255 };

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
    int speed_kmh;
    int rpm;
    int rpm_max;
    char game_time[16];
} telemetry_t;

static volatile sig_atomic_t g_stop = 0;

static void handle_signal(int sig) {
    (void)sig;
    g_stop = 1;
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

    /* Handle */
    draw_thick_line(r, hx0, hy0, hx1, hy1, 5.5f, fg);
    draw_filled_circle(r, hx0, hy0, 2.75f, fg);

    /* Head */
    float head_x = cx + size * 0.20f;
    float head_y = cy - size * 0.20f;
    draw_filled_circle(r, head_x, head_y, size * 0.26f, fg);

    /* Open jaw notch cut out using slot background color */
    float nx0 = head_x + size * 0.04f;
    float ny0 = head_y - size * 0.04f;
    float nx1 = head_x + size * 0.30f;
    float ny1 = head_y - size * 0.30f;
    draw_thick_line(r, nx0, ny0, nx1, ny1, size * 0.21f, bg);
}

static void draw_text_centered(SDL_Renderer *r, const char *text,
                               float cx, float cy, float scale, SDL_Color col) {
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

static float content_x(int rotation) {
    return sidebar_on_left(rotation) ? SIDEBAR_W : 0.0f;
}

static float content_width(int logical_w) {
    float cw = (float)logical_w - SIDEBAR_W;
    return cw > 100.0f ? cw : (float)logical_w;
}

static int sidebar_slot_to_page(int slot, bool on_left) {
    return on_left ? (2 - slot) : slot;
}

static void init_grid_buttons(ui_button_t *grid) {
    for (int i = 0; i < GRID_BTN_COUNT; i++) {
        snprintf(grid[i].label, sizeof(grid[i].label), "BTN %d", i + 1);
        grid[i].hid_button = i;
        grid[i].pressed = false;
    }
}

static void init_settings_buttons(ui_button_t *settings) {
    snprintf(settings[0].label, sizeof(settings[0].label), "ROTATE");
    settings[0].hid_button = ACTION_ROTATE;
    settings[0].pressed = false;

    snprintf(settings[1].label, sizeof(settings[1].label), "EXIT");
    settings[1].hid_button = ACTION_EXIT;
    settings[1].pressed = false;
}

static void layout_grid_buttons(ui_button_t *grid, int w, int h, int rotation) {
    float ox = content_x(rotation);
    float cw = content_width(w);
    float bw = cw / (float)GRID_COLS;
    float bh = (float)h / (float)GRID_ROWS;

    for (int r = 0; r < GRID_ROWS; r++) {
        for (int c = 0; c < GRID_COLS; c++) {
            int idx = r * GRID_COLS + c;
            grid[idx].rect = (SDL_FRect){
                ox + (float)c * bw,
                (float)r * bh,
                bw,
                bh
            };
        }
    }
}

static void layout_settings_buttons(ui_button_t *settings, int w, int h, int rotation) {
    float ox = content_x(rotation);
    float cw = content_width(w);
    float btn_w = cw * 0.5f;
    float btn_h = 72.0f;
    float y = (float)h - btn_h;

    settings[0].rect = (SDL_FRect){ ox, y, btn_w, btn_h };
    settings[1].rect = (SDL_FRect){ ox + btn_w, y, cw - btn_w, btn_h };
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
                                hid_gamepad_t *gp) {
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
    if (any_hid) {
        hid_gamepad_reset(gp);
    }
}

static void update_page_buttons(ui_button_t *buttons, int btn_count,
                                const pointer_state_t *pointers,
                                hid_gamepad_t *gp,
                                bool *quit,
                                bool *do_rotate) {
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
            } else if (buttons[i].hid_button == ACTION_EXIT && !held[i]) {
                *quit = true;
            } else if (buttons[i].hid_button == ACTION_ROTATE && !held[i]) {
                *do_rotate = true;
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
        SDL_Color bg = active ? COL_BTN_PRESSED : COL_SURFACE;
        SDL_Color fg = active ? COL_TEXT_INV : COL_TEXT_MUTED;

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

    /* 1px separators */
    float div_x = on_left ? (sx + sw) : sx;
    set_color(r, COL_BORDER);
    SDL_RenderLine(r, div_x, 0.0f, div_x, (float)h);
    SDL_RenderLine(r, sx, slot_h, sx + sw, slot_h);
    SDL_RenderLine(r, sx, slot_h * 2.0f, sx + sw, slot_h * 2.0f);
}

static void render_dashboard_page(SDL_Renderer *r, float ox, float cw, int h,
                                  const telemetry_t *tel) {
    /* Top telemetry bar: flush full content width, divided by 1px lines */
    SDL_FRect top = { ox, 0.0f, cw, TOP_BAR_H };
    set_color(r, COL_SURFACE);
    SDL_RenderFillRect(r, &top);

    float third = cw / 3.0f;
    char buf[32];

    /* Speedometer */
    snprintf(buf, sizeof(buf), "%d", tel->speed_kmh);
    draw_text_centered(r, buf, ox + third * 0.5f, 24.0f, 3.0f, COL_TEXT_PRI);
    draw_text_centered(r, "KM/H", ox + third * 0.5f, 49.0f, 1.25f, COL_TEXT_MUTED);

    /* RPM counter + simple bar */
    float rpm_cx = ox + third * 1.5f;
    snprintf(buf, sizeof(buf), "%d RPM", tel->rpm);
    draw_text_centered(r, buf, rpm_cx, 23.0f, 2.0f, COL_TEXT_PRI);

    SDL_FRect bar_bg = { ox + third + 18.0f, 42.0f, third - 36.0f, 10.0f };
    set_color(r, COL_BG);
    SDL_RenderFillRect(r, &bar_bg);
    set_color(r, COL_BORDER);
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
        set_color(r, frac > 0.85f ? COL_ACCENT_RED : COL_TEXT_PRI);
        SDL_RenderFillRect(r, &bar_fill);
    }

    /* In-game time */
    draw_text_centered(r, tel->game_time, ox + third * 2.5f, 24.0f, 2.5f, COL_TEXT_PRI);
    draw_text_centered(r, "TIME", ox + third * 2.5f, 49.0f, 1.25f, COL_TEXT_MUTED);

    /* Main content area flush below top bar */
    float body_y = TOP_BAR_H;
    float body_h = (float)h - body_y;
    float map_w = cw * 0.62f;

    /* Left: Map panel */
    SDL_FRect map_rc = { ox, body_y, map_w, body_h };
    set_color(r, COL_BG);
    SDL_RenderFillRect(r, &map_rc);
    draw_text_centered(r, "MAP", ox + map_w * 0.5f, body_y + body_h * 0.5f, 2.5f, COL_TEXT_MUTED);

    /* Right: Placeholder panel */
    SDL_FRect info_rc = { ox + map_w, body_y, cw - map_w, body_h };
    set_color(r, COL_SURFACE);
    SDL_RenderFillRect(r, &info_rc);
    draw_text_centered(r, "NO TELEMETRY",
                       ox + map_w + (cw - map_w) * 0.5f,
                       body_y + body_h * 0.5f,
                       1.5f, COL_TEXT_MUTED);

    /* Crisp 1px dividers */
    set_color(r, COL_BORDER);
    SDL_RenderLine(r, ox + third, 0.0f, ox + third, TOP_BAR_H);
    SDL_RenderLine(r, ox + third * 2.0f, 0.0f, ox + third * 2.0f, TOP_BAR_H);
    SDL_RenderLine(r, ox, TOP_BAR_H, ox + cw, TOP_BAR_H);
    SDL_RenderLine(r, ox + map_w, TOP_BAR_H, ox + map_w, (float)h);
}

static void render_buttons_page(SDL_Renderer *r, float ox, float cw, int h,
                                const ui_button_t *grid) {
    /* Fill cells flush */
    for (int i = 0; i < GRID_BTN_COUNT; i++) {
        const ui_button_t *b = &grid[i];
        SDL_Color fill = b->pressed ? COL_BTN_PRESSED : COL_SURFACE;
        SDL_Color text = b->pressed ? COL_TEXT_INV : COL_TEXT_PRI;
        set_color(r, fill);
        SDL_RenderFillRect(r, &b->rect);

        if (b->pressed) {
            SDL_FRect ind = { b->rect.x, b->rect.y, b->rect.w, 5.0f };
            set_color(r, COL_ACCENT_AMB);
            SDL_RenderFillRect(r, &ind);
        }

        draw_text_centered(r, b->label,
                           b->rect.x + b->rect.w * 0.5f,
                           b->rect.y + b->rect.h * 0.5f,
                           2.0f, text);
    }

    /* 1px grid lines */
    set_color(r, COL_BORDER);
    float bw = cw / (float)GRID_COLS;
    float bh = (float)h / (float)GRID_ROWS;
    for (int c = 1; c < GRID_COLS; c++) {
        float x = ox + (float)c * bw;
        SDL_RenderLine(r, x, 0.0f, x, (float)h);
    }
    for (int row = 1; row < GRID_ROWS; row++) {
        float y = (float)row * bh;
        SDL_RenderLine(r, ox, y, ox + cw, y);
    }
}

static void render_settings_page(SDL_Renderer *r, float ox, float cw, int h,
                                 const ui_button_t *settings,
                                 const hid_gamepad_t *gp,
                                 int rotation) {
    float body_h = (float)h - 72.0f;
    SDL_FRect panel = { ox, 0.0f, cw, body_h };
    set_color(r, COL_SURFACE);
    SDL_RenderFillRect(r, &panel);

    draw_text_left(r, "SETTINGS", ox + 20.0f, 32.0f, 2.5f, COL_TEXT_PRI);

    set_color(r, COL_BORDER);
    SDL_RenderLine(r, ox, 64.0f, ox + cw, 64.0f);

    float row_y = 64.0f;
    float row_h = 54.0f;

    /* USB HID row */
    draw_text_left(r, "USB HID", ox + 20.0f, row_y + row_h * 0.5f, 1.5f, COL_TEXT_MUTED);
    draw_text_right(r, gp->dry_run ? "DRY-RUN" : "CONNECTED",
                    ox + cw - 20.0f, row_y + row_h * 0.5f, 1.5f,
                    gp->dry_run ? COL_ACCENT_AMB : COL_ACCENT_GRN);
    row_y += row_h;
    set_color(r, COL_BORDER);
    SDL_RenderLine(r, ox, row_y, ox + cw, row_y);

    /* Orientation row */
    char rot_buf[32];
    snprintf(rot_buf, sizeof(rot_buf), "%d DEG", rotation);
    draw_text_left(r, "ORIENTATION", ox + 20.0f, row_y + row_h * 0.5f, 1.5f, COL_TEXT_MUTED);
    draw_text_right(r, rot_buf, ox + cw - 20.0f, row_y + row_h * 0.5f, 1.5f, COL_TEXT_PRI);
    row_y += row_h;
    set_color(r, COL_BORDER);
    SDL_RenderLine(r, ox, row_y, ox + cw, row_y);

    /* HID button mask row */
    char mask_buf[32];
    snprintf(mask_buf, sizeof(mask_buf), "0x%04X", gp->buttons);
    draw_text_left(r, "HID MASK", ox + 20.0f, row_y + row_h * 0.5f, 1.5f, COL_TEXT_MUTED);
    draw_text_right(r, mask_buf, ox + cw - 20.0f, row_y + row_h * 0.5f, 1.5f, COL_TEXT_PRI);
    row_y += row_h;
    set_color(r, COL_BORDER);
    SDL_RenderLine(r, ox, row_y, ox + cw, row_y);

    /* Bottom action buttons flush against each other */
    SDL_Color rot_fill = settings[0].pressed ? COL_BTN_PRESSED : COL_BG;
    SDL_Color rot_text = settings[0].pressed ? COL_TEXT_INV : COL_TEXT_PRI;
    set_color(r, rot_fill);
    SDL_RenderFillRect(r, &settings[0].rect);
    draw_text_centered(r, settings[0].label,
                       settings[0].rect.x + settings[0].rect.w * 0.5f,
                       settings[0].rect.y + settings[0].rect.h * 0.5f,
                       2.0f, rot_text);

    SDL_Color exit_fill = settings[1].pressed ? COL_ACCENT_RED : COL_BG;
    set_color(r, exit_fill);
    SDL_RenderFillRect(r, &settings[1].rect);
    draw_text_centered(r, settings[1].label,
                       settings[1].rect.x + settings[1].rect.w * 0.5f,
                       settings[1].rect.y + settings[1].rect.h * 0.5f,
                       2.0f, COL_TEXT_PRI);

    /* 1px lines around bottom buttons */
    set_color(r, COL_BORDER);
    SDL_RenderLine(r, ox, body_h, ox + cw, body_h);
    SDL_RenderLine(r, settings[1].rect.x, body_h, settings[1].rect.x, (float)h);
}

static void render_frame(SDL_Renderer *r, int w, int h,
                         dash_page_t page,
                         const telemetry_t *tel,
                         const ui_button_t *grid,
                         const ui_button_t *settings,
                         const hid_gamepad_t *gp,
                         int rotation) {
    set_color(r, COL_BG);
    SDL_RenderClear(r);

    float ox = content_x(rotation);
    float cw = content_width(w);
    switch (page) {
    case PAGE_DASHBOARD:
        render_dashboard_page(r, ox, cw, h, tel);
        break;
    case PAGE_BUTTONS:
        render_buttons_page(r, ox, cw, h, grid);
        break;
    case PAGE_SETTINGS:
        render_settings_page(r, ox, cw, h, settings, gp, rotation);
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
           "  --fbdev <path>            Direct Linux framebuffer mode (e.g. /dev/fb0)\n"
           "  --touch <path|auto>       Evdev touchscreen for --fbdev (default: auto)\n"
           "  --rotate <0|90|180|270>   Screen rotation degrees (default: auto)\n"
           "  --dump-descriptor <path>  Write raw HID report descriptor and exit\n"
           "  --help                    Show this help\n",
           prog);
}

static int run_fbdev_mode(const char *fb_path, const char *touch_path,
                          const char *hid_path, int rotation_arg) {
    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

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

    ui_button_t grid[GRID_BTN_COUNT];
    ui_button_t settings[SETTINGS_BTN_COUNT];
    init_grid_buttons(grid);
    init_settings_buttons(settings);
    layout_grid_buttons(grid, logical_w, logical_h, rotation);
    layout_settings_buttons(settings, logical_w, logical_h, rotation);

    telemetry_t tel = { .speed_kmh = 0, .rpm = 0, .rpm_max = 2500, .game_time = "--:--" };
    dash_page_t page = PAGE_DASHBOARD;

    pointer_state_t pointers[MAX_POINTERS];
    memset(pointers, 0, sizeof(pointers));

    bool quit = false;
    bool do_rotate = false;
    int pending_rot = -1;
    Uint64 last_accel_ms = 0;

    bool hid_cursor = false;
    if (isatty(STDOUT_FILENO)) {
        printf("\033[?25l");
        fflush(stdout);
        hid_cursor = true;
    }

    while (!quit && !g_stop) {
        /* Poll accelerometer every 250ms in auto-rotate mode (landscape only: 270 <-> 90) */
        if (rotation_arg < 0) {
            Uint64 now_ms = SDL_GetTicks();
            if (now_ms - last_accel_ms >= 250) {
                last_accel_ms = now_ms;
                int accel_rot = rotation;
                if (fbdev_poll_accel_rotation(rotation, &accel_rot)) {
                    pending_rot = accel_rot;
                    do_rotate = true;
                }
            }
        }

        int next_page = (int)page;
        if (fbdev_poll_menu_keys(&fb, &next_page) && next_page != (int)page) {
            clear_pointers(pointers);
            release_all_buttons(grid, settings, &gp);
            page = (dash_page_t)next_page;
        }

        if (fbdev_poll_touch(&fb)) {
            static bool prev_s0 = false;
            if (fb.slots[0].active && !prev_s0) {
                float dlx, dly;
                map_to_logical(fb.slots[0].sx, fb.slots[0].sy,
                               win_w, win_h, rotation, &dlx, &dly);
                printf("[touch] raw=(%d,%d) fb=(%.0f,%.0f) rot=%d -> ui=(%.0f,%.0f) page=%d\n",
                       fb.slots[0].raw_x, fb.slots[0].raw_y,
                       fb.slots[0].sx, fb.slots[0].sy,
                       rotation, dlx, dly, (int)page);
                fflush(stdout);
            }
            prev_s0 = fb.slots[0].active;

            bool switched_page = false;
            for (int s = 0; s < FBDEV_MAX_SLOTS && s < MAX_POINTERS; s++) {
                if (fb.slots[s].active) {
                    float lx, ly;
                    map_to_logical(fb.slots[s].sx, fb.slots[s].sy,
                                   win_w, win_h, rotation, &lx, &ly);
                    int sb = sidebar_hit_test(logical_w, logical_h, rotation, lx, ly);
                    if (sb >= 0 && sb != (int)page) {
                        clear_pointers(pointers);
                        release_all_buttons(grid, settings, &gp);
                        page = (dash_page_t)sb;
                        switched_page = true;
                        break;
                    }
                }
            }

            if (!switched_page) {
                ui_button_t *active_btns = NULL;
                int active_count = 0;
                if (page == PAGE_BUTTONS) {
                    active_btns = grid;
                    active_count = GRID_BTN_COUNT;
                } else if (page == PAGE_SETTINGS) {
                    active_btns = settings;
                    active_count = SETTINGS_BTN_COUNT;
                }

                if (active_btns) {
                    clear_pointers(pointers);
                    for (int s = 0; s < FBDEV_MAX_SLOTS && s < MAX_POINTERS; s++) {
                        if (fb.slots[s].active) {
                            float lx, ly;
                            map_to_logical(fb.slots[s].sx, fb.slots[s].sy,
                                           win_w, win_h, rotation, &lx, &ly);
                            pointers[s].active = true;
                            pointers[s].is_mouse = false;
                            pointers[s].finger_id = (SDL_FingerID)s;
                            pointers[s].button_idx = hit_test(active_btns, active_count, lx, ly);
                        }
                    }
                    update_page_buttons(active_btns, active_count, pointers,
                                        &gp, &quit, &do_rotate);
                }
            }
        }

        if (do_rotate) {
            do_rotate = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, &gp);
            if (pending_rot == 90 || pending_rot == 270) {
                rotation = pending_rot;
            } else {
                rotation = (rotation == 270) ? 90 : 270;
            }
            pending_rot = -1;
            compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);

            SDL_DestroyRenderer(renderer);
            SDL_DestroySurface(surface);
            surface = SDL_CreateSurface(logical_w, logical_h, fb.sdl_format);
            renderer = surface ? SDL_CreateSoftwareRenderer(surface) : NULL;
            if (!surface || !renderer) {
                fprintf(stderr, "Failed to recreate surface/renderer on rotate: %s\n",
                        SDL_GetError());
                break;
            }
            layout_grid_buttons(grid, logical_w, logical_h, rotation);
            layout_settings_buttons(settings, logical_w, logical_h, rotation);
        }

        render_frame(renderer, logical_w, logical_h, page, &tel, grid, settings, &gp, rotation);
        SDL_RenderPresent(renderer);
        fbdev_present(&fb, surface, rotation);
        SDL_Delay(16);
    }

    if (hid_cursor) {
        printf("\033[?25h");
        fflush(stdout);
    }
    if (renderer) {
        SDL_DestroyRenderer(renderer);
    }
    if (surface) {
        SDL_DestroySurface(surface);
    }
    hid_gamepad_close(&gp);
    fbdev_close(&fb);
    SDL_Quit();
    return 0;
}

int main(int argc, char **argv) {
    const char *hid_path = "/dev/hidg0";
    const char *fb_path = NULL;
    const char *touch_path = "auto";
    int rotation_arg = -1; /* auto */

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--hid") == 0 && i + 1 < argc) {
            hid_path = argv[++i];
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
        return run_fbdev_mode(fb_path, touch_path, hid_path, rotation_arg);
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

    ui_button_t grid[GRID_BTN_COUNT];
    ui_button_t settings[SETTINGS_BTN_COUNT];
    init_grid_buttons(grid);
    init_settings_buttons(settings);

    telemetry_t tel = { .speed_kmh = 0, .rpm = 0, .rpm_max = 2500, .game_time = "--:--" };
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

    int logical_w = win_w;
    int logical_h = win_h;
    compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
    layout_grid_buttons(grid, logical_w, logical_h, rotation);
    layout_settings_buttons(settings, logical_w, logical_h, rotation);

    SDL_Texture *canvas = recreate_canvas(renderer, NULL, logical_w, logical_h, rotation);
    if (rotation != 0 && !canvas) {
        rotation = 0;
        compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
        layout_grid_buttons(grid, logical_w, logical_h, rotation);
        layout_settings_buttons(settings, logical_w, logical_h, rotation);
    }

    bool quit = false;
    bool do_rotate = false;

    while (!quit) {
        ui_button_t *active_btns = NULL;
        int active_count = 0;
        if (page == PAGE_BUTTONS) {
            active_btns = grid;
            active_count = GRID_BTN_COUNT;
        } else if (page == PAGE_SETTINGS) {
            active_btns = settings;
            active_count = SETTINGS_BTN_COUNT;
        }

        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_EVENT_QUIT:
                quit = true;
                break;

            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                SDL_GetWindowSize(window, &win_w, &win_h);
                compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
                layout_grid_buttons(grid, logical_w, logical_h, rotation);
                layout_settings_buttons(settings, logical_w, logical_h, rotation);
                canvas = recreate_canvas(renderer, canvas, logical_w, logical_h, rotation);
                break;

            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (e.button.which == SDL_TOUCH_MOUSEID) {
                    break;
                }
                if (e.button.button == SDL_BUTTON_LEFT) {
                    float lx, ly;
                    map_to_logical(e.button.x, e.button.y, win_w, win_h, rotation, &lx, &ly);
                    int sb = sidebar_hit_test(logical_w, logical_h, rotation, lx, ly);
                    if (sb >= 0) {
                        if (sb != (int)page) {
                            clear_pointers(pointers);
                            release_all_buttons(grid, settings, &gp);
                            page = (dash_page_t)sb;
                        }
                        break;
                    }
                    if (active_btns) {
                        int p = find_or_alloc_pointer(pointers, true, 0);
                        if (p >= 0) {
                            pointers[p].button_idx = hit_test(active_btns, active_count, lx, ly);
                            update_page_buttons(active_btns, active_count, pointers,
                                                &gp, &quit, &do_rotate);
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
                                            &gp, &quit, &do_rotate);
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
                                        &gp, &quit, &do_rotate);
                }
                break;

            case SDL_EVENT_KEY_DOWN:
                if (e.key.repeat) {
                    break;
                }
                if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_Q) {
                    quit = true;
                } else if (e.key.key == SDLK_1) {
                    clear_pointers(pointers);
                    release_all_buttons(grid, settings, &gp);
                    page = PAGE_DASHBOARD;
                } else if (e.key.key == SDLK_2) {
                    clear_pointers(pointers);
                    release_all_buttons(grid, settings, &gp);
                    page = PAGE_BUTTONS;
                } else if (e.key.key == SDLK_3) {
                    clear_pointers(pointers);
                    release_all_buttons(grid, settings, &gp);
                    page = PAGE_SETTINGS;
                } else if (e.key.key == SDLK_R) {
                    do_rotate = true;
                }
                break;

            default:
                break;
            }
        }

        if (do_rotate) {
            do_rotate = false;
            clear_pointers(pointers);
            release_all_buttons(grid, settings, &gp);
            rotation = (rotation == 270) ? 90 : 270;
            compute_logical_size(win_w, win_h, rotation, &logical_w, &logical_h);
            layout_grid_buttons(grid, logical_w, logical_h, rotation);
            layout_settings_buttons(settings, logical_w, logical_h, rotation);
            canvas = recreate_canvas(renderer, canvas, logical_w, logical_h, rotation);
        }

        if (rotation != 0 && canvas) {
            SDL_SetRenderTarget(renderer, canvas);
            render_frame(renderer, logical_w, logical_h, page, &tel, grid, settings, &gp, rotation);
            SDL_SetRenderTarget(renderer, NULL);
            set_color(renderer, COL_BG);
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
            render_frame(renderer, logical_w, logical_h, page, &tel, grid, settings, &gp, rotation);
        }

        SDL_RenderPresent(renderer);
        SDL_Delay(16);
    }

    if (canvas) {
        SDL_DestroyTexture(canvas);
    }
    hid_gamepad_close(&gp);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
