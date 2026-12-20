#include "button_config.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trim_whitespace(char *s) {
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static bool parse_hex_color(const char *s, SDL_Color *out) {
    if (!s) {
        return false;
    }
    if (*s == '#') {
        s++;
    }
    if (strlen(s) != 6) {
        return false;
    }
    char *end = NULL;
    unsigned long val = strtoul(s, &end, 16);
    if (!end || *end != '\0') {
        return false;
    }
    out->r = (uint8_t)((val >> 16) & 0xFFu);
    out->g = (uint8_t)((val >> 8) & 0xFFu);
    out->b = (uint8_t)(val & 0xFFu);
    out->a = 255;
    return true;
}

static void init_default_pages(dash_config_t *cfg) {
    static const SDL_Color default_col = { 235, 235, 235, 255 };

    cfg->page_count = 2;
    snprintf(cfg->pages[0].name, sizeof(cfg->pages[0].name), "PAGE 1");
    for (int i = 0; i < GRID_BTN_COUNT; i++) {
        btn_cfg_t *b = &cfg->pages[0].btns[i];
        snprintf(b->label, sizeof(b->label), "BTN %d", i + 1);
        b->hid_button = i;
        b->icon_file[0] = '\0';
        b->color = default_col;
        b->tint_mono = true;
    }

    snprintf(cfg->pages[1].name, sizeof(cfg->pages[1].name), "PAGE 2");
    for (int i = 0; i < GRID_BTN_COUNT; i++) {
        btn_cfg_t *b = &cfg->pages[1].btns[i];
        int hid = 12 + i;
        if (hid < 16) {
            snprintf(b->label, sizeof(b->label), "BTN %d", hid + 1);
            b->hid_button = hid;
        } else {
            b->label[0] = '\0';
            b->hid_button = -1;
        }
        b->icon_file[0] = '\0';
        b->color = default_col;
        b->tint_mono = true;
    }
}

static void free_button_texture(btn_cfg_t *b) {
    if (b->icon_tex) {
        SDL_DestroyTexture(b->icon_tex);
        b->icon_tex = NULL;
    }
    b->icon_w = 0;
    b->icon_h = 0;
}

static SDL_Texture *load_etdi_texture(SDL_Renderer *renderer, const char *path,
                                      int *out_w, int *out_h) {
    if (!renderer || !path || path[0] == '\0') {
        return NULL;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "[config] cannot open icon: %s\n", path);
        return NULL;
    }

    uint8_t hdr[8];
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        fclose(fp);
        return NULL;
    }
    if (memcmp(hdr, "ETDI", 4) != 0) {
        fprintf(stderr, "[config] invalid ETDI magic in %s\n", path);
        fclose(fp);
        return NULL;
    }

    uint16_t w = (uint16_t)(hdr[4] | ((uint16_t)hdr[5] << 8));
    uint16_t h = (uint16_t)(hdr[6] | ((uint16_t)hdr[7] << 8));
    if (w == 0 || h == 0 || w > 512 || h > 512) {
        fclose(fp);
        return NULL;
    }

    size_t data_len = (size_t)w * (size_t)h * 4u;
    uint8_t *pixels = (uint8_t *)malloc(data_len);
    if (!pixels) {
        fclose(fp);
        return NULL;
    }

    size_t nread = fread(pixels, 1, data_len, fp);
    fclose(fp);
    if (nread != data_len) {
        fprintf(stderr, "[config] short read in icon %s\n", path);
        free(pixels);
        return NULL;
    }

    /* Copy RGBA8888 bytes into an owned ARGB8888 surface (matches XRGB8888 byte order) */
    SDL_Surface *surf = SDL_CreateSurface((int)w, (int)h, SDL_PIXELFORMAT_ARGB8888);
    if (!surf) {
        fprintf(stderr, "[config] SDL_CreateSurface failed for %s: %s\n",
                path, SDL_GetError());
        free(pixels);
        return NULL;
    }

    int dst_stride = surf->pitch / 4;
    for (int y = 0; y < (int)h; y++) {
        const uint8_t *sr = pixels + (size_t)y * (size_t)w * 4u;
        uint32_t *dr = (uint32_t *)((uint8_t *)surf->pixels + y * surf->pitch);
        (void)dst_stride;
        for (int x = 0; x < (int)w; x++) {
            uint32_t r = sr[x * 4 + 0];
            uint32_t g = sr[x * 4 + 1];
            uint32_t b = sr[x * 4 + 2];
            uint32_t a = sr[x * 4 + 3];
            dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    free(pixels);

    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
    SDL_DestroySurface(surf);

    if (!tex) {
        fprintf(stderr, "[config] SDL_CreateTextureFromSurface failed for %s: %s\n",
                path, SDL_GetError());
        return NULL;
    }

    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
    *out_w = (int)w;
    *out_h = (int)h;
    return tex;
}

void dash_config_reload_textures(dash_config_t *cfg, SDL_Renderer *renderer) {
    if (!cfg) {
        return;
    }

    int loaded = 0;
    for (int p = 0; p < cfg->page_count; p++) {
        for (int i = 0; i < GRID_BTN_COUNT; i++) {
            btn_cfg_t *b = &cfg->pages[p].btns[i];
            free_button_texture(b);
            if (renderer && b->icon_file[0] != '\0') {
                char full_path[384];
                snprintf(full_path, sizeof(full_path), "%s/icons/%s",
                         cfg->config_dir, b->icon_file);
                b->icon_tex = load_etdi_texture(renderer, full_path, &b->icon_w, &b->icon_h);
                if (b->icon_tex) {
                    loaded++;
                }
            }
        }
    }
    printf("[config] loaded %d icon texture(s)\n", loaded);
    fflush(stdout);
}

void dash_config_free(dash_config_t *cfg) {
    if (!cfg) {
        return;
    }
    for (int p = 0; p < MAX_BTN_PAGES; p++) {
        for (int i = 0; i < GRID_BTN_COUNT; i++) {
            free_button_texture(&cfg->pages[p].btns[i]);
        }
    }
}

void dash_config_load(dash_config_t *cfg, SDL_Renderer *renderer, const char *config_dir) {
    static const SDL_Color default_col = { 235, 235, 235, 255 };

    memset(cfg, 0, sizeof(*cfg));
    for (int p = 0; p < MAX_BTN_PAGES; p++) {
        for (int i = 0; i < GRID_BTN_COUNT; i++) {
            cfg->pages[p].btns[i].hid_button = -1;
            cfg->pages[p].btns[i].color = default_col;
            cfg->pages[p].btns[i].tint_mono = true;
        }
    }

    snprintf(cfg->config_dir, sizeof(cfg->config_dir), "%s",
             (config_dir && config_dir[0] != '\0') ? config_dir : "config");

    char conf_path[384];
    snprintf(conf_path, sizeof(conf_path), "%s/buttons.conf", cfg->config_dir);

    FILE *fp = fopen(conf_path, "r");
    if (!fp) {
        printf("[config] %s not found; using default 2-page layout\n", conf_path);
        init_default_pages(cfg);
        return;
    }

    char line[256];
    int cur_page = -1;

    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_whitespace(line);
        if (s[0] == '\0' || s[0] == '#') {
            continue;
        }

        if (strcmp(s, "[page]") == 0) {
            if (cfg->page_count >= MAX_BTN_PAGES) {
                cur_page = -1;
                continue;
            }
            cur_page = cfg->page_count++;
            snprintf(cfg->pages[cur_page].name, sizeof(cfg->pages[cur_page].name),
                     "PAGE %d", cur_page + 1);
            continue;
        }

        if (cur_page < 0) {
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        char *key = trim_whitespace(s);
        char *val = trim_whitespace(eq + 1);

        if (strcmp(key, "name") == 0) {
            snprintf(cfg->pages[cur_page].name, sizeof(cfg->pages[cur_page].name),
                     "%s", val);
            continue;
        }

        if (strncmp(key, "btn.", 4) == 0) {
            char *dot = strchr(key + 4, '.');
            if (!dot) {
                continue;
            }
            *dot = '\0';
            int idx = atoi(key + 4);
            const char *field = dot + 1;
            if (idx < 0 || idx >= GRID_BTN_COUNT) {
                continue;
            }

            btn_cfg_t *b = &cfg->pages[cur_page].btns[idx];
            if (strcmp(field, "label") == 0) {
                snprintf(b->label, sizeof(b->label), "%s", val);
            } else if (strcmp(field, "hid") == 0) {
                int h = atoi(val);
                b->hid_button = (h >= 0 && h < 16) ? h : -1;
            } else if (strcmp(field, "icon") == 0) {
                snprintf(b->icon_file, sizeof(b->icon_file), "%s", val);
            } else if (strcmp(field, "color") == 0) {
                parse_hex_color(val, &b->color);
            } else if (strcmp(field, "tint") == 0) {
                b->tint_mono = (atoi(val) != 0);
            }
        }
    }

    fclose(fp);

    if (cfg->page_count <= 0) {
        fprintf(stderr, "[config] %s had no valid pages; using defaults\n", conf_path);
        init_default_pages(cfg);
    } else {
        printf("[config] loaded %d page(s) from %s\n", cfg->page_count, conf_path);
    }

    dash_config_reload_textures(cfg, renderer);
}
