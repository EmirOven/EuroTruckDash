#include "fbdev_backend.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static float normalize_coord(int raw, int min_v, int max_v, int size_px) {
    if (max_v <= min_v || size_px <= 1) {
        return (float)raw;
    }
    float t = (float)(raw - min_v) / (float)(max_v - min_v);
    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    return t * (float)(size_px - 1);
}

static void update_slot_screen_coords(fbdev_backend_t *fb, fbdev_touch_slot_t *s) {
    int span_x = fb->abs_x_max - fb->abs_x_min;
    int span_y = fb->abs_y_max - fb->abs_y_min;
    bool fb_portrait = (fb->fb_h > fb->fb_w);
    bool ts_landscape = (span_x > span_y);

    if (fb_portrait && ts_landscape) {
        /*
         * Wave II mXT224 reports X in 0..800 (long edge) and Y in 0..480 (short edge)
         * while /dev/fb0 is 480x800 (portrait). Swap axes into portrait fb coords
         * before rotation mapping in main.c.
         */
        s->sx = normalize_coord(s->raw_y, fb->abs_y_min, fb->abs_y_max, fb->fb_w);
        s->sy = normalize_coord(s->raw_x, fb->abs_x_min, fb->abs_x_max, fb->fb_h);
    } else {
        s->sx = normalize_coord(s->raw_x, fb->abs_x_min, fb->abs_x_max, fb->fb_w);
        s->sy = normalize_coord(s->raw_y, fb->abs_y_min, fb->abs_y_max, fb->fb_h);
    }
}

bool fbdev_open(fbdev_backend_t *fb, const char *fb_path, const char *touch_path) {
    memset(fb, 0, sizeof(*fb));
    fb->fb_fd = -1;
    fb->touch_fd = -1;
    fb->fb_map = MAP_FAILED;
    for (int i = 0; i < FBDEV_MAX_SLOTS; i++) {
        fb->slots[i].tracking_id = -1;
    }
    for (int i = 0; i < FBDEV_MAX_KEY_FDS; i++) {
        fb->key_fds[i] = -1;
    }

    const char *fdev = (fb_path && fb_path[0] != '\0') ? fb_path : "/dev/fb0";
    fb->fb_fd = open(fdev, O_RDWR);
    if (fb->fb_fd < 0) {
        fprintf(stderr, "[fbdev] open %s failed: %s\n", fdev, strerror(errno));
        return false;
    }

    struct fb_fix_screeninfo finfo;
    struct fb_var_screeninfo vinfo;
    if (ioctl(fb->fb_fd, FBIOGET_FSCREENINFO, &finfo) < 0 ||
        ioctl(fb->fb_fd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        fprintf(stderr, "[fbdev] ioctl screen info failed on %s: %s\n",
                fdev, strerror(errno));
        fbdev_close(fb);
        return false;
    }

    if (vinfo.bits_per_pixel != 32) {
        fprintf(stderr, "[fbdev] unsupported bpp %u on %s (expected 32)\n",
                vinfo.bits_per_pixel, fdev);
        fbdev_close(fb);
        return false;
    }

    fb->fb_w = (int)vinfo.xres;
    fb->fb_h = (int)vinfo.yres;
    fb->fb_stride_bytes = (int)finfo.line_length;
    fb->fb_bpp = (int)vinfo.bits_per_pixel;
    fb->fb_size = (size_t)finfo.smem_len;

    if (vinfo.red.offset == 0 && vinfo.blue.offset == 16) {
        fb->sdl_format = SDL_PIXELFORMAT_XBGR8888;
    } else {
        fb->sdl_format = SDL_PIXELFORMAT_XRGB8888;
    }

    fb->fb_map = mmap(NULL, fb->fb_size, PROT_READ | PROT_WRITE, MAP_SHARED,
                      fb->fb_fd, 0);
    if (fb->fb_map == MAP_FAILED) {
        fprintf(stderr, "[fbdev] mmap %s (%zu bytes) failed: %s\n",
                fdev, fb->fb_size, strerror(errno));
        fbdev_close(fb);
        return false;
    }

    printf("[fbdev] opened %s (%dx%d, %d bpp, stride %d, fmt=%s)\n",
           fdev, fb->fb_w, fb->fb_h, fb->fb_bpp, fb->fb_stride_bytes,
           SDL_GetPixelFormatName(fb->sdl_format));

    /* Default touch calibration to framebuffer bounds */
    fb->abs_x_min = 0;
    fb->abs_x_max = fb->fb_w > 1 ? fb->fb_w - 1 : 1;
    fb->abs_y_min = 0;
    fb->abs_y_max = fb->fb_h > 1 ? fb->fb_h - 1 : 1;

    /* Auto-detect touchscreen if touch_path is NULL, empty, or "auto" */
    char detected_touch[32];
    const char *tdev = NULL;
    if (touch_path && touch_path[0] != '\0' && strcmp(touch_path, "auto") != 0) {
        tdev = touch_path;
    } else {
        for (int i = 0; i < 16; i++) {
            char path[32];
            snprintf(path, sizeof(path), "/dev/input/event%d", i);
            int fd = open(path, O_RDONLY | O_NONBLOCK);
            if (fd < 0) {
                continue;
            }
            char name[128];
            memset(name, 0, sizeof(name));
            if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) > 0) {
                if (strstr(name, "Touchscreen") || strstr(name, "maXTouch") ||
                    strstr(name, "mxt") || strstr(name, "touch")) {
                    snprintf(detected_touch, sizeof(detected_touch), "%s", path);
                    tdev = detected_touch;
                    close(fd);
                    break;
                }
            }
            close(fd);
        }
        if (!tdev) {
            tdev = "/dev/input/event0";
        }
    }
    fb->touch_fd = open(tdev, O_RDONLY | O_NONBLOCK);
    if (fb->touch_fd < 0) {
        fprintf(stderr, "[evdev] warning: cannot open %s (%s); touch disabled\n",
                tdev, strerror(errno));
    } else {
        struct input_absinfo abs_x;
        struct input_absinfo abs_y;
        bool got_x = (ioctl(fb->touch_fd, EVIOCGABS(ABS_MT_POSITION_X), &abs_x) == 0 &&
                      abs_x.maximum > abs_x.minimum);
        bool got_y = (ioctl(fb->touch_fd, EVIOCGABS(ABS_MT_POSITION_Y), &abs_y) == 0 &&
                      abs_y.maximum > abs_y.minimum);
        if (!got_x && ioctl(fb->touch_fd, EVIOCGABS(ABS_X), &abs_x) == 0 &&
            abs_x.maximum > abs_x.minimum) {
            got_x = true;
        }
        if (!got_y && ioctl(fb->touch_fd, EVIOCGABS(ABS_Y), &abs_y) == 0 &&
            abs_y.maximum > abs_y.minimum) {
            got_y = true;
        }
        if (got_x) {
            fb->abs_x_min = abs_x.minimum;
            fb->abs_x_max = abs_x.maximum;
        }
        if (got_y) {
            fb->abs_y_min = abs_y.minimum;
            fb->abs_y_max = abs_y.maximum;
        }
        printf("[evdev] opened %s (X %d..%d, Y %d..%d)\n",
               tdev, fb->abs_x_min, fb->abs_x_max, fb->abs_y_min, fb->abs_y_max);
    }

    /* Auto-discover physical button devices (gpio-keys, samsung-keypad) */
    for (int i = 0; i < 16 && fb->key_fd_count < FBDEV_MAX_KEY_FDS; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) {
            continue;
        }
        char name[128];
        memset(name, 0, sizeof(name));
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) < 0) {
            close(fd);
            continue;
        }
        if (strstr(name, "gpio-keys") || strstr(name, "keypad")) {
            bool grabbed = (ioctl(fd, EVIOCGRAB, 1) == 0);
            fb->key_fds[fb->key_fd_count] = fd;
            fb->key_grabbed[fb->key_fd_count] = grabbed;
            fb->key_fd_count++;
            printf("[evdev] opened key device %s (%s, grab=%s)\n",
                   path, name, grabbed ? "yes" : "no");
        } else {
            close(fd);
        }
    }

    return true;
}

void fbdev_close(fbdev_backend_t *fb) {
    if (!fb) {
        return;
    }
    for (int i = 0; i < fb->key_fd_count; i++) {
        if (fb->key_fds[i] >= 0) {
            if (fb->key_grabbed[i]) {
                ioctl(fb->key_fds[i], EVIOCGRAB, 0);
            }
            close(fb->key_fds[i]);
            fb->key_fds[i] = -1;
            fb->key_grabbed[i] = false;
        }
    }
    fb->key_fd_count = 0;
    if (fb->touch_fd >= 0) {
        close(fb->touch_fd);
        fb->touch_fd = -1;
    }
    if (fb->fb_map != MAP_FAILED && fb->fb_map != NULL) {
        munmap(fb->fb_map, fb->fb_size);
        fb->fb_map = MAP_FAILED;
    }
    if (fb->fb_fd >= 0) {
        close(fb->fb_fd);
        fb->fb_fd = -1;
    }
}

void fbdev_present(const fbdev_backend_t *fb, SDL_Surface *surface, int rotation) {
    if (!fb || !fb->fb_map || fb->fb_map == MAP_FAILED || !surface || !surface->pixels) {
        return;
    }

    const int src_w = surface->w;
    const int src_h = surface->h;
    const int src_stride = surface->pitch / 4;
    const int dst_stride = fb->fb_stride_bytes / 4;
    const int fb_w = fb->fb_w;
    const int fb_h = fb->fb_h;

    const uint32_t *src = (const uint32_t *)surface->pixels;
    uint32_t *dst = (uint32_t *)fb->fb_map;

    if (rotation == 0) {
        int copy_w = src_w < fb_w ? src_w : fb_w;
        int copy_h = src_h < fb_h ? src_h : fb_h;
        for (int ly = 0; ly < copy_h; ly++) {
            memcpy(dst + ly * dst_stride, src + ly * src_stride,
                   (size_t)copy_w * sizeof(uint32_t));
        }
    } else if (rotation == 90) {
        for (int ly = 0; ly < src_h; ly++) {
            int sx = fb_w - 1 - ly;
            if ((unsigned)sx >= (unsigned)fb_w) {
                continue;
            }
            const uint32_t *src_row = src + ly * src_stride;
            int max_lx = src_w < fb_h ? src_w : fb_h;
            for (int lx = 0; lx < max_lx; lx++) {
                dst[lx * dst_stride + sx] = src_row[lx];
            }
        }
    } else if (rotation == 180) {
        for (int ly = 0; ly < src_h; ly++) {
            int sy = fb_h - 1 - ly;
            if ((unsigned)sy >= (unsigned)fb_h) {
                continue;
            }
            const uint32_t *src_row = src + ly * src_stride;
            uint32_t *dst_row = dst + sy * dst_stride;
            int max_lx = src_w < fb_w ? src_w : fb_w;
            for (int lx = 0; lx < max_lx; lx++) {
                dst_row[fb_w - 1 - lx] = src_row[lx];
            }
        }
    } else if (rotation == 270) {
        for (int ly = 0; ly < src_h; ly++) {
            int sx = ly;
            if ((unsigned)sx >= (unsigned)fb_w) {
                continue;
            }
            const uint32_t *src_row = src + ly * src_stride;
            int max_lx = src_w < fb_h ? src_w : fb_h;
            for (int lx = 0; lx < max_lx; lx++) {
                int sy = fb_h - 1 - lx;
                dst[sy * dst_stride + sx] = src_row[lx];
            }
        }
    }
}

bool fbdev_poll_touch(fbdev_backend_t *fb) {
    if (!fb || fb->touch_fd < 0) {
        return false;
    }

    struct input_event evs[32];
    bool dirty = false;
    bool changed = false;

    for (;;) {
        ssize_t n = read(fb->touch_fd, evs, sizeof(evs));
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        size_t count = (size_t)n / sizeof(struct input_event);
        for (size_t i = 0; i < count; i++) {
            const struct input_event *ev = &evs[i];
            if (ev->type == EV_ABS) {
                switch (ev->code) {
                case ABS_MT_SLOT:
                    if (ev->value >= 0 && ev->value < FBDEV_MAX_SLOTS) {
                        fb->current_slot = ev->value;
                    }
                    break;
                case ABS_MT_TRACKING_ID:
                    if (ev->value < 0) {
                        fb->slots[fb->current_slot].active = false;
                        fb->slots[fb->current_slot].tracking_id = -1;
                    } else {
                        fb->slots[fb->current_slot].active = true;
                        fb->slots[fb->current_slot].tracking_id = ev->value;
                    }
                    dirty = true;
                    break;
                case ABS_MT_POSITION_X:
                    fb->slots[fb->current_slot].raw_x = ev->value;
                    update_slot_screen_coords(fb, &fb->slots[fb->current_slot]);
                    dirty = true;
                    break;
                case ABS_MT_POSITION_Y:
                    fb->slots[fb->current_slot].raw_y = ev->value;
                    update_slot_screen_coords(fb, &fb->slots[fb->current_slot]);
                    dirty = true;
                    break;
                case ABS_X:
                    fb->slots[0].raw_x = ev->value;
                    update_slot_screen_coords(fb, &fb->slots[0]);
                    dirty = true;
                    break;
                case ABS_Y:
                    fb->slots[0].raw_y = ev->value;
                    update_slot_screen_coords(fb, &fb->slots[0]);
                    dirty = true;
                    break;
                default:
                    break;
                }
            } else if (ev->type == EV_KEY && ev->code == BTN_TOUCH) {
                fb->slots[0].active = (ev->value != 0);
                fb->slots[0].tracking_id = (ev->value != 0) ? 0 : -1;
                dirty = true;
            } else if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
                if (dirty) {
                    changed = true;
                    dirty = false;
                }
            }
        }
    }

    return changed || dirty;
}

bool fbdev_poll_menu_keys(fbdev_backend_t *fb, int *page_event, int *vol_event) {
    if (page_event) {
        *page_event = -1;
    }
    if (vol_event) {
        *vol_event = 0;
    }
    if (!fb || fb->key_fd_count <= 0) {
        return false;
    }

    struct input_event evs[32];
    bool got_event = false;

    for (int d = 0; d < fb->key_fd_count; d++) {
        int fd = fb->key_fds[d];
        if (fd < 0) {
            continue;
        }
        for (;;) {
            ssize_t n = read(fd, evs, sizeof(evs));
            if (n <= 0) {
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            size_t count = (size_t)n / sizeof(struct input_event);
            for (size_t i = 0; i < count; i++) {
                const struct input_event *ev = &evs[i];
                if (ev->type != EV_KEY) {
                    continue;
                }
                if (ev->code == KEY_POWER || ev->code == KEY_END) {
                    if (ev->value == 1) {
                        fb->top_btn_held = true;
                    } else if (ev->value == 0) {
                        fb->top_btn_held = false;
                    }
                }
                if (ev->value != 1) {
                    continue;
                }
                if (page_event) {
                    if (ev->code == KEY_POWER || ev->code == KEY_END) {
                        *page_event = 0; /* Top button -> Dashboard */
                        got_event = true;
                    } else if (ev->code == KEY_HOME) {
                        *page_event = 1; /* Middle button -> Buttons */
                        got_event = true;
                    } else if (ev->code == KEY_SEND) {
                        *page_event = 2; /* Bottom button -> Settings */
                        got_event = true;
                    }
                }
                if (vol_event) {
                    if (ev->code == KEY_VOLUMEUP) {
                        *vol_event = 1;
                        got_event = true;
                    } else if (ev->code == KEY_VOLUMEDOWN) {
                        *vol_event = -1;
                        got_event = true;
                    }
                }
            }
        }
    }

    return got_event;
}

static bool read_iio_int(const char *path, int *out_val) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf) {
        return false;
    }
    *out_val = (int)v;
    return true;
}

bool fbdev_poll_accel_rotation(int current_rot, int *out_rot) {
    static const int THRESHOLD = 160;   /* ~0.62g for bma023 (~256 raw = 1g) */
    static const int HOLD_POLLS = 3;    /* ~750ms sustained tilt (called every 250ms) */
    static int pending_rot = -1;
    static int hold_count = 0;

    int ax = 0;
    int ay = 0;

    if (!read_iio_int("/sys/bus/iio/devices/iio:device0/in_accel_x_raw", &ax) ||
        !read_iio_int("/sys/bus/iio/devices/iio:device0/in_accel_y_raw", &ay)) {
        pending_rot = -1;
        hold_count = 0;
        return false;
    }

    int abs_x = ax < 0 ? -ax : ax;
    int abs_y = ay < 0 ? -ay : ay;

    int next_rot = current_rot;
    if (abs_y >= THRESHOLD && abs_y >= abs_x) {
        next_rot = (ay < 0) ? 270 : 90;
    } else if (abs_x >= THRESHOLD && abs_x > abs_y) {
        next_rot = (ax > 0) ? 270 : 90;
    } else {
        pending_rot = -1;
        hold_count = 0;
        return false;
    }

    if (next_rot == current_rot) {
        pending_rot = -1;
        hold_count = 0;
        return false;
    }

    if (next_rot != pending_rot) {
        pending_rot = next_rot;
        hold_count = 1;
        return false;
    }

    hold_count++;
    if (hold_count < HOLD_POLLS) {
        return false;
    }

    hold_count = 0;
    pending_rot = -1;
    printf("[accel] x=%d y=%d -> rot=%d\n", ax, ay, next_rot);
    fflush(stdout);
    *out_rot = next_rot;
    return true;
}
