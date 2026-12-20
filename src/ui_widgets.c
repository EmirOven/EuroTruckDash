#include "ui_widgets.h"

#include <stdio.h>
#include <string.h>

static void set_c(SDL_Renderer *r, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
}

static void draw_txt_center(SDL_Renderer *r, const char *text,
                            float cx, float cy, float scale, SDL_Color col) {
    if (!text || text[0] == '\0') {
        return;
    }
    float tw = (float)strlen(text) * 8.0f * scale;
    float th = 8.0f * scale;
    SDL_SetRenderScale(r, scale, scale);
    set_c(r, col);
    SDL_RenderDebugText(r, (cx - tw * 0.5f) / scale, (cy - th * 0.5f) / scale, text);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

/* ---------------- Standard Full-Screen Face-Button Prompt ---------------- */

void prompt_open(prompt_modal_t *pm, prompt_kind_t kind,
                 const char *title, const char *subtitle,
                 const char *opt0, bool danger0,
                 const char *opt1, bool danger1,
                 const char *opt2, bool danger2) {
    memset(pm, 0, sizeof(*pm));
    pm->active = true;
    pm->kind = kind;
    snprintf(pm->title, sizeof(pm->title), "%s", title ? title : "");
    snprintf(pm->subtitle, sizeof(pm->subtitle), "%s", subtitle ? subtitle : "");
    pm->opts[0] = opt0; pm->opt_danger[0] = danger0;
    pm->opts[1] = opt1; pm->opt_danger[1] = danger1;
    pm->opts[2] = opt2; pm->opt_danger[2] = danger2;
}

void prompt_open_list(prompt_modal_t *pm, prompt_kind_t kind,
                      const char *title,
                      const char *const *items,
                      const char *const *meta,
                      int count, int initial_sel) {
    memset(pm, 0, sizeof(*pm));
    pm->active = true;
    pm->kind = kind;
    snprintf(pm->title, sizeof(pm->title), "%s", title ? title : "");
    pm->opts[0] = "UP";
    pm->opts[1] = "OK";
    pm->opts[2] = "DOWN";
    if (count > PROMPT_MAX_LIST) {
        count = PROMPT_MAX_LIST;
    }
    pm->list_count = count;
    for (int i = 0; i < count; i++) {
        snprintf(pm->list_items[i], sizeof(pm->list_items[i]), "%s",
                 (items && items[i]) ? items[i] : "");
        snprintf(pm->list_meta[i], sizeof(pm->list_meta[i]), "%s",
                 (meta && meta[i]) ? meta[i] : "");
    }
    if (initial_sel < 0) initial_sel = 0;
    if (count > 0 && initial_sel >= count) initial_sel = count - 1;
    pm->list_sel = initial_sel;
}

void prompt_close(prompt_modal_t *pm) {
    memset(pm, 0, sizeof(*pm));
}

int prompt_hit_test(const prompt_modal_t *pm, int w, int h,
                    bool buttons_on_left, float lx, float ly) {
    if (!pm || !pm->active) {
        return -1;
    }
    float half_w = (float)w * 0.5f;
    float ox = buttons_on_left ? 0.0f : half_w;
    if (lx < ox || lx >= ox + half_w || ly < 0.0f || ly >= (float)h) {
        return -1;
    }
    int slot = (int)(ly / ((float)h / 3.0f));
    if (slot < 0) slot = 0;
    if (slot > 2) slot = 2;
    return pm->opts[slot] ? slot : -1;
}

void prompt_render(SDL_Renderer *r, const prompt_modal_t *pm,
                   int w, int h, bool buttons_on_left,
                   SDL_Color bg, SDL_Color surface, SDL_Color border,
                   SDL_Color text_pri, SDL_Color text_muted,
                   SDL_Color text_inv, SDL_Color btn_pressed,
                   SDL_Color accent_red) {
    if (!pm || !pm->active) {
        return;
    }

    float half_w = (float)w * 0.5f;
    float msg_x = buttons_on_left ? half_w : 0.0f;
    float opt_x = buttons_on_left ? 0.0f : half_w;
    float slot_h = (float)h / 3.0f;

    /* Message half (away from face buttons) */
    SDL_FRect msg_rc = { msg_x, 0.0f, half_w, (float)h };
    set_c(r, bg);
    SDL_RenderFillRect(r, &msg_rc);

    float mcx = msg_x + half_w * 0.5f;
    if (pm->list_count > 0) {
        /* Scrollable destination list inside message half */
        float hdr_h = 54.0f;
        draw_txt_center(r, pm->title, mcx, hdr_h * 0.5f, 1.75f, text_pri);
        set_c(r, border);
        SDL_RenderLine(r, msg_x, hdr_h, msg_x + half_w, hdr_h);

        int max_vis = 6;
        int start = pm->list_sel - max_vis / 2;
        if (start < 0) start = 0;
        if (start + max_vis > pm->list_count) start = pm->list_count - max_vis;
        if (start < 0) start = 0;
        int vis = (pm->list_count < max_vis) ? pm->list_count : max_vis;
        float row_h = ((float)h - hdr_h) / (float)max_vis;

        for (int i = 0; i < vis; i++) {
            int idx = start + i;
            bool sel = (idx == pm->list_sel);
            float ry = hdr_h + (float)i * row_h;
            SDL_FRect row_rc = { msg_x, ry, half_w, row_h };
            set_c(r, sel ? btn_pressed : bg);
            SDL_RenderFillRect(r, &row_rc);

            SDL_Color lcol = sel ? text_inv : text_pri;
            SDL_Color mcol = sel ? text_inv : text_muted;
            SDL_SetRenderScale(r, 1.5f, 1.5f);
            set_c(r, lcol);
            SDL_RenderDebugText(r, (msg_x + 14.0f) / 1.5f,
                                (ry + row_h * 0.5f - 6.0f) / 1.5f, pm->list_items[idx]);
            if (pm->list_meta[idx][0] != '\0') {
                float mw = (float)strlen(pm->list_meta[idx]) * 8.0f * 1.25f;
                SDL_SetRenderScale(r, 1.25f, 1.25f);
                set_c(r, mcol);
                SDL_RenderDebugText(r, (msg_x + half_w - 14.0f - mw) / 1.25f,
                                    (ry + row_h * 0.5f - 5.0f) / 1.25f, pm->list_meta[idx]);
            }
            SDL_SetRenderScale(r, 1.0f, 1.0f);
            set_c(r, border);
            SDL_RenderLine(r, msg_x, ry + row_h, msg_x + half_w, ry + row_h);
        }
    } else if (pm->subtitle[0] != '\0') {
        draw_txt_center(r, pm->title, mcx, (float)h * 0.5f - 22.0f, 2.0f, text_pri);
        draw_txt_center(r, pm->subtitle, mcx, (float)h * 0.5f + 22.0f, 1.75f, text_muted);
    } else {
        draw_txt_center(r, pm->title, mcx, (float)h * 0.5f, 2.25f, text_pri);
    }

    /* Options half (aligned with the 3 physical face buttons) */
    for (int i = 0; i < 3; i++) {
        SDL_FRect rc = { opt_x, (float)i * slot_h, half_w, slot_h };
        if (pm->opts[i]) {
            SDL_Color fill = surface;
            SDL_Color txt = pm->opt_danger[i] ? accent_red : text_pri;
            if (pm->opt_pressed[i]) {
                fill = pm->opt_danger[i] ? accent_red : btn_pressed;
                txt = pm->opt_danger[i] ? (SDL_Color){ 255, 255, 255, 255 } : text_inv;
            }
            set_c(r, fill);
            SDL_RenderFillRect(r, &rc);
            draw_txt_center(r, pm->opts[i], rc.x + rc.w * 0.5f, rc.y + rc.h * 0.5f, 2.0f, txt);
        } else {
            set_c(r, bg);
            SDL_RenderFillRect(r, &rc);
        }
    }

    /* 1px dividers */
    set_c(r, border);
    SDL_RenderLine(r, half_w, 0.0f, half_w, (float)h);
    SDL_RenderLine(r, opt_x, slot_h, opt_x + half_w, slot_h);
    SDL_RenderLine(r, opt_x, slot_h * 2.0f, opt_x + half_w, slot_h * 2.0f);
}

/* ---------------- Built-in Touch Keyboard ---------------- */

static const char *KBD_ROWS[4] = {
    "1234567890",
    "QWERTYUIOP",
    "ASDFGHJKL-",
    "ZXCVBNM_ ",
};

void kbd_open(touch_kbd_t *kbd, const char *title, const char *initial_text) {
    memset(kbd, 0, sizeof(*kbd));
    kbd->active = true;
    kbd->shift = true;
    kbd->pressed_key = -1;
    snprintf(kbd->title, sizeof(kbd->title), "%s", title ? title : "EDIT TEXT");
    snprintf(kbd->buf, sizeof(kbd->buf), "%s", initial_text ? initial_text : "");
}

void kbd_close(touch_kbd_t *kbd) {
    if (kbd) {
        kbd->active = false;
    }
}

int kbd_handle_tap(touch_kbd_t *kbd, int w, int h, float lx, float ly) {
    if (!kbd || !kbd->active) {
        return 0;
    }
    float hdr_h = 92.0f;
    float bot_h = 72.0f;
    float keys_h = (float)h - hdr_h - bot_h;
    float row_h = keys_h / 4.0f;

    /* Bottom action row: CANCEL | SHIFT | BKSP | SAVE */
    if (ly >= (float)h - bot_h) {
        int col = (int)(lx / ((float)w / 4.0f));
        if (col == 0) {
            kbd_close(kbd);
            return -1;
        }
        if (col == 1) {
            kbd->shift = !kbd->shift;
            return 0;
        }
        if (col == 2) {
            size_t len = strlen(kbd->buf);
            if (len > 0) {
                kbd->buf[len - 1] = '\0';
            }
            return 0;
        }
        kbd_close(kbd);
        return 1;
    }

    if (ly < hdr_h) {
        return 0;
    }

    int row = (int)((ly - hdr_h) / row_h);
    if (row < 0 || row >= 4) {
        return 0;
    }
    const char *keys = KBD_ROWS[row];
    int n = (int)strlen(keys);
    int col = (int)(lx / ((float)w / (float)n));
    if (col < 0 || col >= n) {
        return 0;
    }

    size_t len = strlen(kbd->buf);
    if (len + 1 < sizeof(kbd->buf)) {
        char ch = keys[col];
        if (!kbd->shift && ch >= 'A' && ch <= 'Z') {
            ch = (char)(ch + ('a' - 'A'));
        }
        kbd->buf[len] = ch;
        kbd->buf[len + 1] = '\0';
    }
    return 0;
}

void kbd_render(SDL_Renderer *r, const touch_kbd_t *kbd,
                int w, int h,
                SDL_Color bg, SDL_Color surface, SDL_Color border,
                SDL_Color text_pri, SDL_Color text_muted,
                SDL_Color text_inv, SDL_Color btn_pressed) {
    if (!kbd || !kbd->active) {
        return;
    }
    float hdr_h = 92.0f;
    float bot_h = 72.0f;
    float keys_h = (float)h - hdr_h - bot_h;
    float row_h = keys_h / 4.0f;

    SDL_FRect full = { 0.0f, 0.0f, (float)w, (float)h };
    set_c(r, bg);
    SDL_RenderFillRect(r, &full);

    /* Title + input text */
    draw_txt_center(r, kbd->title, (float)w * 0.5f, 24.0f, 1.5f, text_muted);
    char disp[64];
    snprintf(disp, sizeof(disp), "%s_", kbd->buf);
    draw_txt_center(r, disp, (float)w * 0.5f, 60.0f, 2.25f, text_pri);

    set_c(r, border);
    SDL_RenderLine(r, 0.0f, hdr_h, (float)w, hdr_h);

    /* 4 rows of keys */
    for (int row = 0; row < 4; row++) {
        const char *keys = KBD_ROWS[row];
        int n = (int)strlen(keys);
        float kw = (float)w / (float)n;
        float y = hdr_h + (float)row * row_h;

        for (int c = 0; c < n; c++) {
            SDL_FRect rc = { (float)c * kw, y, kw, row_h };
            set_c(r, surface);
            SDL_RenderFillRect(r, &rc);
            set_c(r, border);
            SDL_RenderRect(r, &rc);

            char ch = keys[c];
            char lbl[8];
            if (ch == ' ') {
                snprintf(lbl, sizeof(lbl), "SPACE");
                draw_txt_center(r, lbl, rc.x + rc.w * 0.5f, rc.y + rc.h * 0.5f, 1.25f, text_pri);
            } else {
                if (!kbd->shift && ch >= 'A' && ch <= 'Z') {
                    ch = (char)(ch + ('a' - 'A'));
                }
                lbl[0] = ch;
                lbl[1] = '\0';
                draw_txt_center(r, lbl, rc.x + rc.w * 0.5f, rc.y + rc.h * 0.5f, 2.0f, text_pri);
            }
        }
    }

    /* Bottom row: CANCEL | ABC/abc | BKSP | SAVE */
    const char *blbls[4] = { "CANCEL", kbd->shift ? "CAPS" : "lower", "BKSP", "SAVE" };
    float bw = (float)w / 4.0f;
    float by = (float)h - bot_h;
    for (int i = 0; i < 4; i++) {
        SDL_FRect rc = { (float)i * bw, by, bw, bot_h };
        bool highlight = (i == 3);
        set_c(r, highlight ? btn_pressed : bg);
        SDL_RenderFillRect(r, &rc);
        set_c(r, border);
        SDL_RenderRect(r, &rc);
        draw_txt_center(r, blbls[i], rc.x + rc.w * 0.5f, rc.y + rc.h * 0.5f,
                        1.75f, highlight ? text_inv : text_pri);
    }
}
