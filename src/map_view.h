#ifndef MAP_VIEW_H
#define MAP_VIEW_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

/*
 * Binary format for <config_dir>/map/roads.bin (magic "ETMR"):
 *   Header (12 bytes): magic[4], uint32_t version(1), uint32_t segment_count
 *   Records (16 bytes each): float x0, float z0, float x1, float z1
 *
 * Binary format for <config_dir>/map/route.bin (magic "ETRT"):
 *   Header (12 bytes): magic[4], uint32_t version(1), uint32_t point_count
 *   Records (12 bytes each): float x, float z, uint32_t flags
 *     flags bit 0 = roundabout exit (exit number in bits 1..3)
 *
 * Binary format for <config_dir>/map/pois.bin (magic "ETDP"):
 *   Header (12 bytes): magic[4], uint32_t version(1), uint32_t poi_count
 *   Records (12 bytes each): float x, float z, uint8_t kind (ETS2_CTX_*), uint8_t pad[3]
 */

typedef struct {
    float x, z;
    uint8_t kind; /* ETS2_CTX_REFUEL..ETS2_CTX_JOB */
    uint8_t pad[3];
} map_poi_t;

typedef struct {
    float x0, z0;
    float x1, z1;
} map_segment_t;

typedef struct {
    float x, z;
    uint32_t flags;
} route_point_t;

typedef struct {
    map_segment_t *roads;
    uint32_t road_count;

    route_point_t *route;
    uint32_t route_count;

    map_poi_t *pois;
    uint32_t poi_count;

    float scale; /* pixels per world meter */
} map_data_t;

/* Load roads.bin and route.bin from <config_dir>/map/. Missing files are non-fatal. */
void map_data_load(map_data_t *map, const char *config_dir);

/* Free allocated road/route/poi arrays. */
void map_data_free(map_data_t *map);

/*
 * Return the ETS2_CTX_* kind of the closest POI within radius_m of (tx, tz),
 * or 0 (ETS2_CTX_NONE) if none is in range.
 */
uint32_t map_find_nearby_poi(const map_data_t *map, float tx, float tz, float radius_m);

/*
 * Locally compute next turn-by-turn maneuver (within max_dist_m, e.g. 3000m)
 * along map->route from live truck position (tx, tz).
 * Sets *out_maneuver (NAV_*) and *out_dist_m.
 */
void map_compute_next_turn(const map_data_t *map,
                           float tx, float tz,
                           float max_dist_m,
                           int *out_maneuver,
                           uint32_t *out_dist_m);

/*
 * Render heading-up vector map inside rect:
 *   - roads in light gray
 *   - active route in blue
 *   - truck arrow centered near the lower-middle of rect
 */
void map_render(SDL_Renderer *r, const map_data_t *map,
                SDL_FRect rect,
                float truck_x, float truck_z, float heading_deg,
                SDL_Color bg_col, SDL_Color road_col,
                SDL_Color route_col, SDL_Color truck_col);

#endif /* MAP_VIEW_H */
