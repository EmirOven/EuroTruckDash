#ifndef BUTTON_CONFIG_H
#define BUTTON_CONFIG_H

#include <SDL3/SDL.h>
#include <stdbool.h>

#define MAX_BTN_PAGES   8
#define GRID_COLS       4
#define GRID_ROWS       3
#define GRID_BTN_COUNT  (GRID_COLS * GRID_ROWS)

typedef struct {
    char label[24];
    int hid_button;       /* -1 = unassigned, 0..15 = HID button 1..16 */
    char icon_file[64];   /* filename inside <config_dir>/icons/ */
    SDL_Color color;      /* foreground color when tint_mono is true */
    bool tint_mono;       /* true = tint with color / inverted on press */
    SDL_Texture *icon_tex;
    int icon_w;
    int icon_h;
} btn_cfg_t;

typedef struct {
    char name[32];
    btn_cfg_t btns[GRID_BTN_COUNT];
} btn_page_cfg_t;

typedef struct {
    char config_dir[256];
    int page_count;
    btn_page_cfg_t pages[MAX_BTN_PAGES];
} dash_config_t;

/*
 * Load button pages from <config_dir>/buttons.conf and ETDI icon textures
 * from <config_dir>/icons/. Falls back to 2 default pages if missing/empty.
 */
void dash_config_load(dash_config_t *cfg, SDL_Renderer *renderer, const char *config_dir);

/* Destroy all loaded SDL_Texture icons. */
void dash_config_free(dash_config_t *cfg);

/*
 * Recreate all SDL_Texture icons on a new renderer (used when the software
 * surface/renderer is recreated during rotation).
 */
void dash_config_reload_textures(dash_config_t *cfg, SDL_Renderer *renderer);

#endif /* BUTTON_CONFIG_H */
