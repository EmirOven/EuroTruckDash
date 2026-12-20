#ifndef FBDEV_BACKEND_H
#define FBDEV_BACKEND_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FBDEV_MAX_SLOTS    10
#define FBDEV_MAX_KEY_FDS  4

typedef struct {
    bool active;
    int tracking_id;
    int raw_x;
    int raw_y;
    float sx;
    float sy;
} fbdev_touch_slot_t;

typedef struct {
    int fb_fd;
    uint8_t *fb_map;
    size_t fb_size;
    int fb_w;
    int fb_h;
    int fb_stride_bytes;
    int fb_bpp;
    SDL_PixelFormat sdl_format;

    int touch_fd;
    int abs_x_min;
    int abs_x_max;
    int abs_y_min;
    int abs_y_max;
    int current_slot;
    fbdev_touch_slot_t slots[FBDEV_MAX_SLOTS];

    int key_fds[FBDEV_MAX_KEY_FDS];
    bool key_grabbed[FBDEV_MAX_KEY_FDS];
    int key_fd_count;
    bool top_btn_held;
} fbdev_backend_t;

/*
 * Open Linux framebuffer device (e.g. "/dev/fb0") and evdev touchscreen
 * (e.g. "/dev/input/event0"). Returns false if the framebuffer cannot be
 * opened/mapped or is not 32 bpp. Missing touch device is non-fatal.
 */
bool fbdev_open(fbdev_backend_t *fb, const char *fb_path, const char *touch_path);

/* Unmap framebuffer and close file descriptors. */
void fbdev_close(fbdev_backend_t *fb);

/*
 * Present an SDL3 software surface to the mapped framebuffer, applying
 * clockwise rotation (0, 90, 180, or 270 degrees).
 */
void fbdev_present(const fbdev_backend_t *fb, SDL_Surface *surface, int rotation);

/*
 * Drain pending non-blocking evdev events and update internal multitouch state.
 * Returns true if any slot changed (on SYN_REPORT).
 */
bool fbdev_poll_touch(fbdev_backend_t *fb);

/*
 * Drain pending non-blocking EV_KEY events from discovered gpio-keys / keypad
 * input devices.
 *   page_event: set to 0 (KEY_POWER/KEY_END = Dashboard), 1 (KEY_HOME = Buttons),
 *               2 (KEY_SEND = Settings), or -1 if no page button was pressed.
 *   vol_event:  set to +1 (KEY_VOLUMEUP), -1 (KEY_VOLUMEDOWN), or 0 if none.
 * Returns true if either a page-switch or volume button was pressed.
 */
bool fbdev_poll_menu_keys(fbdev_backend_t *fb, int *page_event, int *vol_event);

/*
 * Poll Linux IIO accelerometer (/sys/bus/iio/devices/iio:device0) for
 * landscape-only orientation (270 or 90 degrees). Returns true if a strong
 * tilt was detected and out_rotation was updated.
 */
bool fbdev_poll_accel_rotation(int current_rot, int *out_rot);

#endif /* FBDEV_BACKEND_H */
