#ifndef UI_WIDGETS_H
#define UI_WIDGETS_H

#include <SDL3/SDL.h>
#include <stdbool.h>

typedef enum {
    PROMPT_NONE = 0,
    PROMPT_POWEROFF,
    PROMPT_BT_CONNECTED,
    PROMPT_BT_DISCOVERABLE,
    PROMPT_CONFIRM_DISABLE_USB,
    PROMPT_CONFIRM_DISABLE_BT,
    PROMPT_ETS2_ACTION,
    PROMPT_FERRY_LIST,
    PROMPT_FERRY_CONFIRM,
} prompt_kind_t;

#define PROMPT_MAX_LIST 16

/*
 * Standard full-screen modal prompt:
 *   - Message half occupies the side away from the physical face buttons.
 *   - Options half occupies the side aligned with the 3 physical face buttons:
 *       slot 0 = top (KEY_POWER), slot 1 = middle (KEY_HOME), slot 2 = bottom (KEY_SEND).
 */
typedef struct {
    bool active;
    prompt_kind_t kind;
    char title[64];
    char subtitle[64];
    const char *opts[3];
    bool opt_danger[3];
    bool opt_pressed[3];
    /* Optional scrollable list rendered in the message half (e.g. ferry destinations) */
    int list_count;
    int list_sel;
    char list_items[PROMPT_MAX_LIST][32];
    char list_meta[PROMPT_MAX_LIST][20];
} prompt_modal_t;

void prompt_open_list(prompt_modal_t *pm, prompt_kind_t kind,
                      const char *title,
                      const char *const *items,
                      const char *const *meta,
                      int count, int initial_sel);

void prompt_open(prompt_modal_t *pm, prompt_kind_t kind,
                 const char *title, const char *subtitle,
                 const char *opt0, bool danger0,
                 const char *opt1, bool danger1,
                 const char *opt2, bool danger2);

void prompt_close(prompt_modal_t *pm);

/* Returns option index (0=top, 1=mid, 2=bot) hit by (lx, ly), or -1. */
int prompt_hit_test(const prompt_modal_t *pm, int w, int h,
                    bool buttons_on_left, float lx, float ly);

void prompt_render(SDL_Renderer *r, const prompt_modal_t *pm,
                   int w, int h, bool buttons_on_left,
                   SDL_Color bg, SDL_Color surface, SDL_Color border,
                   SDL_Color text_pri, SDL_Color text_muted,
                   SDL_Color text_inv, SDL_Color btn_pressed,
                   SDL_Color accent_red);

/* Built-in full-screen touch keyboard for editing short text fields (e.g. device name). */
typedef struct {
    bool active;
    bool shift;
    char title[48];
    char buf[48];
    int pressed_key; /* -1 none */
} touch_kbd_t;

void kbd_open(touch_kbd_t *kbd, const char *title, const char *initial_text);
void kbd_close(touch_kbd_t *kbd);

/*
 * Handle a tap/release at (lx, ly).
 * Returns: 0 = keep open, 1 = SAVE pressed (read kbd->buf), -1 = CANCEL pressed.
 */
int kbd_handle_tap(touch_kbd_t *kbd, int w, int h, float lx, float ly);

void kbd_render(SDL_Renderer *r, const touch_kbd_t *kbd,
                int w, int h,
                SDL_Color bg, SDL_Color surface, SDL_Color border,
                SDL_Color text_pri, SDL_Color text_muted,
                SDL_Color text_inv, SDL_Color btn_pressed);

#endif /* UI_WIDGETS_H */
