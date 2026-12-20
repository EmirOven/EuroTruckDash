#include "map_view.h"
#include "telemetry.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEG2RAD 0.0174532925f
#define RAD2DEG 57.2957795f

static void set_col(SDL_Renderer *r, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
}

static void draw_thick_seg(SDL_Renderer *r,
                           float x0, float y0, float x1, float y1,
                           float thickness, SDL_Color col) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f) {
        return;
    }
    float nx = -dy / len * (thickness * 0.5f);
    float ny =  dx / len * (thickness * 0.5f);
    SDL_FColor fc = {
        (float)col.r / 255.0f,
        (float)col.g / 255.0f,
        (float)col.b / 255.0f,
        (float)col.a / 255.0f
    };
    SDL_Vertex v[6] = {
        { { x0 + nx, y0 + ny }, fc, { 0.0f, 0.0f } },
        { { x1 + nx, y1 + ny }, fc, { 0.0f, 0.0f } },
        { { x1 - nx, y1 - ny }, fc, { 0.0f, 0.0f } },
        { { x0 + nx, y0 + ny }, fc, { 0.0f, 0.0f } },
        { { x1 - nx, y1 - ny }, fc, { 0.0f, 0.0f } },
        { { x0 - nx, y0 - ny }, fc, { 0.0f, 0.0f } },
    };
    SDL_RenderGeometry(r, NULL, v, 6, NULL, 0);
}

void map_data_free(map_data_t *map) {
    if (!map) {
        return;
    }
    free(map->roads);
    free(map->route);
    free(map->pois);
    map->roads = NULL;
    map->route = NULL;
    map->pois = NULL;
    map->road_count = 0;
    map->route_count = 0;
    map->poi_count = 0;
}

void map_data_load(map_data_t *map, const char *config_dir) {
    if (!map) {
        return;
    }
    memset(map, 0, sizeof(*map));
    map->scale = 0.22f; /* default ~22 px per 100m */

    const char *dir = (config_dir && config_dir[0] != '\0') ? config_dir : "config";
    char path[384];

    /* Load roads.bin */
    snprintf(path, sizeof(path), "%s/map/roads.bin", dir);
    FILE *fp = fopen(path, "rb");
    if (fp) {
        uint8_t hdr[12];
        if (fread(hdr, 1, sizeof(hdr), fp) == sizeof(hdr) &&
            memcmp(hdr, "ETMR", 4) == 0) {
            uint32_t ver = 0, cnt = 0;
            memcpy(&ver, hdr + 4, 4);
            memcpy(&cnt, hdr + 8, 4);
            if (ver == 1 && cnt > 0 && cnt <= 200000u) {
                map_segment_t *buf = (map_segment_t *)malloc((size_t)cnt * sizeof(map_segment_t));
                if (buf && fread(buf, sizeof(map_segment_t), cnt, fp) == cnt) {
                    map->roads = buf;
                    map->road_count = cnt;
                    printf("[map] loaded %u road segment(s) from %s\n", cnt, path);
                } else {
                    free(buf);
                }
            }
        }
        fclose(fp);
    }

    /* Load route.bin */
    snprintf(path, sizeof(path), "%s/map/route.bin", dir);
    fp = fopen(path, "rb");
    if (fp) {
        uint8_t hdr[12];
        if (fread(hdr, 1, sizeof(hdr), fp) == sizeof(hdr) &&
            memcmp(hdr, "ETRT", 4) == 0) {
            uint32_t ver = 0, cnt = 0;
            memcpy(&ver, hdr + 4, 4);
            memcpy(&cnt, hdr + 8, 4);
            if (ver == 1 && cnt > 0 && cnt <= 50000u) {
                route_point_t *buf = (route_point_t *)malloc((size_t)cnt * sizeof(route_point_t));
                if (buf && fread(buf, sizeof(route_point_t), cnt, fp) == cnt) {
                    map->route = buf;
                    map->route_count = cnt;
                    printf("[map] loaded %u route point(s) from %s\n", cnt, path);
                } else {
                    free(buf);
                }
            }
        }
        fclose(fp);
    }

    /* Load pois.bin (optional: fuel/rest/service/ferry/company triggers) */
    snprintf(path, sizeof(path), "%s/map/pois.bin", dir);
    fp = fopen(path, "rb");
    if (fp) {
        uint8_t hdr[12];
        if (fread(hdr, 1, sizeof(hdr), fp) == sizeof(hdr) &&
            memcmp(hdr, "ETDP", 4) == 0) {
            uint32_t ver = 0, cnt = 0;
            memcpy(&ver, hdr + 4, 4);
            memcpy(&cnt, hdr + 8, 4);
            if (ver == 1 && cnt > 0 && cnt <= 100000u) {
                map_poi_t *buf = (map_poi_t *)malloc((size_t)cnt * sizeof(map_poi_t));
                if (buf && fread(buf, sizeof(map_poi_t), cnt, fp) == cnt) {
                    map->pois = buf;
                    map->poi_count = cnt;
                    printf("[map] loaded %u POI(s) from %s\n", cnt, path);
                } else {
                    free(buf);
                }
            }
        }
        fclose(fp);
    }
    fflush(stdout);
}

uint32_t map_find_nearby_poi(const map_data_t *map, float tx, float tz, float radius_m) {
    if (!map || !map->pois || map->poi_count == 0 || radius_m <= 0.0f) {
        return 0;
    }
    float best_d2 = radius_m * radius_m;
    uint32_t best_kind = 0;
    for (uint32_t i = 0; i < map->poi_count; i++) {
        float dx = map->pois[i].x - tx;
        float dz = map->pois[i].z - tz;
        float d2 = dx * dx + dz * dz;
        if (d2 <= best_d2) {
            best_d2 = d2;
            best_kind = (uint32_t)map->pois[i].kind;
        }
    }
    return best_kind;
}

static float wrap_angle_deg(float a) {
    while (a > 180.0f) {
        a -= 360.0f;
    }
    while (a < -180.0f) {
        a += 360.0f;
    }
    return a;
}

void map_compute_next_turn(const map_data_t *map,
                           float tx, float tz,
                           float max_dist_m,
                           int *out_maneuver,
                           uint32_t *out_dist_m) {
    *out_maneuver = NAV_NONE;
    *out_dist_m = 0;

    if (!map || !map->route || map->route_count < 3) {
        return;
    }

    /* Find closest segment on the route to (tx, tz) */
    uint32_t best_seg = 0;
    float best_d2 = 1e30f;
    float best_t = 0.0f;

    for (uint32_t i = 0; i + 1 < map->route_count; i++) {
        float x0 = map->route[i].x,     z0 = map->route[i].z;
        float x1 = map->route[i + 1].x, z1 = map->route[i + 1].z;
        float dx = x1 - x0, dz = z1 - z0;
        float l2 = dx * dx + dz * dz;
        float t = 0.0f;
        if (l2 > 1e-4f) {
            t = ((tx - x0) * dx + (tz - z0) * dz) / l2;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
        }
        float px = x0 + t * dx;
        float pz = z0 + t * dz;
        float ex = tx - px, ez = tz - pz;
        float d2 = ex * ex + ez * ez;
        if (d2 < best_d2) {
            best_d2 = d2;
            best_seg = i;
            best_t = t;
        }
    }

    /* Walk forward up to max_dist_m accumulating distance */
    float dx0 = map->route[best_seg + 1].x - map->route[best_seg].x;
    float dz0 = map->route[best_seg + 1].z - map->route[best_seg].z;
    float dist = sqrtf(dx0 * dx0 + dz0 * dz0) * (1.0f - best_t);

    for (uint32_t i = best_seg + 1; i + 1 < map->route_count; i++) {
        if (dist > max_dist_m) {
            return;
        }

        const route_point_t *prev = &map->route[i - 1];
        const route_point_t *curr = &map->route[i];
        const route_point_t *next = &map->route[i + 1];

        /* Explicit roundabout exit flag */
        if (curr->flags & 1u) {
            uint32_t exit_num = (curr->flags >> 1) & 0x7u;
            if (exit_num < 1 || exit_num > 6) exit_num = 1;
            *out_maneuver = NAV_ROUNDABOUT_1 + (int)(exit_num - 1);
            *out_dist_m = (uint32_t)dist;
            return;
        }

        float vx1 = curr->x - prev->x, vz1 = curr->z - prev->z;
        float vx2 = next->x - curr->x, vz2 = next->z - curr->z;
        if (vx1 * vx1 + vz1 * vz1 > 1.0f && vx2 * vx2 + vz2 * vz2 > 1.0f) {
            float a1 = atan2f(vx1, -vz1) * RAD2DEG;
            float a2 = atan2f(vx2, -vz2) * RAD2DEG;
            float delta = wrap_angle_deg(a2 - a1);
            float ad = fabsf(delta);

            if (ad >= 25.0f) {
                if (ad < 65.0f) {
                    *out_maneuver = (delta > 0.0f) ? NAV_SLIGHT_RIGHT : NAV_SLIGHT_LEFT;
                } else if (ad < 125.0f) {
                    *out_maneuver = (delta > 0.0f) ? NAV_RIGHT : NAV_LEFT;
                } else {
                    *out_maneuver = (delta > 0.0f) ? NAV_SHARP_RIGHT : NAV_SHARP_LEFT;
                }
                *out_dist_m = (uint32_t)dist;
                return;
            }
        }

        dist += sqrtf(vx2 * vx2 + vz2 * vz2);
    }
}

static void world_to_screen(float wx, float wz,
                            float tx, float tz,
                            float cos_h, float sin_h,
                            float scale, float cx, float cy,
                            float *sx, float *sy) {
    float dx = wx - tx;
    float dz = wz - tz;
    /* Rotate so truck heading points straight up (-Y on screen) */
    float rx =  dx * cos_h + dz * sin_h;
    float ry = -dx * sin_h + dz * cos_h;
    *sx = cx + rx * scale;
    *sy = cy + ry * scale;
}

void map_render(SDL_Renderer *r, const map_data_t *map,
                SDL_FRect rect,
                float truck_x, float truck_z, float heading_deg,
                SDL_Color bg_col, SDL_Color road_col,
                SDL_Color route_col, SDL_Color truck_col) {
    set_col(r, bg_col);
    SDL_RenderFillRect(r, &rect);

    if (!map || (map->road_count == 0 && map->route_count == 0)) {
        return;
    }

    SDL_Rect clip = { (int)rect.x, (int)rect.y, (int)rect.w, (int)rect.h };
    SDL_SetRenderClipRect(r, &clip);

    float cx = rect.x + rect.w * 0.5f;
    float cy = rect.y + rect.h * 0.62f; /* slightly lower so more road ahead shows */
    float rad = -heading_deg * DEG2RAD;
    float cos_h = cosf(rad);
    float sin_h = sinf(rad);
    float scale = map->scale > 0.01f ? map->scale : 0.22f;

    /* 1. Draw roads in light gray */
    for (uint32_t i = 0; i < map->road_count; i++) {
        float x0, y0, x1, y1;
        world_to_screen(map->roads[i].x0, map->roads[i].z0,
                        truck_x, truck_z, cos_h, sin_h, scale, cx, cy, &x0, &y0);
        world_to_screen(map->roads[i].x1, map->roads[i].z1,
                        truck_x, truck_z, cos_h, sin_h, scale, cx, cy, &x1, &y1);
        draw_thick_seg(r, x0, y0, x1, y1, 4.0f, road_col);
    }

    /* 2. Draw active GPS route in blue on top */
    if (map->route_count >= 2) {
        for (uint32_t i = 0; i + 1 < map->route_count; i++) {
            float x0, y0, x1, y1;
            world_to_screen(map->route[i].x, map->route[i].z,
                            truck_x, truck_z, cos_h, sin_h, scale, cx, cy, &x0, &y0);
            world_to_screen(map->route[i + 1].x, map->route[i + 1].z,
                            truck_x, truck_z, cos_h, sin_h, scale, cx, cy, &x1, &y1);
            draw_thick_seg(r, x0, y0, x1, y1, 6.0f, route_col);
        }
    }

    /* 3. Draw truck navigation chevron pointing up */
    SDL_FColor fc = {
        (float)truck_col.r / 255.0f,
        (float)truck_col.g / 255.0f,
        (float)truck_col.b / 255.0f,
        (float)truck_col.a / 255.0f
    };
    SDL_Vertex tv[3] = {
        { { cx,        cy - 11.0f }, fc, { 0.0f, 0.0f } },
        { { cx - 8.0f, cy +  9.0f }, fc, { 0.0f, 0.0f } },
        { { cx + 8.0f, cy +  9.0f }, fc, { 0.0f, 0.0f } },
    };
    SDL_RenderGeometry(r, NULL, tv, 3, NULL, 0);

    SDL_SetRenderClipRect(r, NULL);
}
