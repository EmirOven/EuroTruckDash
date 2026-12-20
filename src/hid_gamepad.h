#ifndef HID_GAMEPAD_H
#define HID_GAMEPAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HID_GAMEPAD_REPORT_SIZE 4
#define HID_GAMEPAD_MAX_BUTTONS 16

typedef struct {
    int fd;
    int bt_udp_fd;
    bool dry_run;
    char device_path[128];
    uint16_t buttons;
    int8_t axis_x;
    int8_t axis_y;
} hid_gamepad_t;

extern const uint8_t hid_gamepad_report_desc[];
extern const size_t hid_gamepad_report_desc_len;

/*
 * Open the Linux USB HID gadget device (e.g. "/dev/hidg0").
 * If the device does not exist or cannot be opened, enters dry-run mode
 * and returns false so the UI can still run for testing.
 */
bool hid_gamepad_open(hid_gamepad_t *gp, const char *path);

/* Release all inputs and close the device descriptor. */
void hid_gamepad_close(hid_gamepad_t *gp);

/* Set a button state (0-based index, 0..15) and send the HID report. */
bool hid_gamepad_set_button(hid_gamepad_t *gp, int button_index, bool pressed);

/* Release all buttons and center axes, sending a clean report. */
bool hid_gamepad_reset(hid_gamepad_t *gp);

/* Write the raw HID report descriptor to a file (used for configfs setup). */
bool hid_gamepad_write_descriptor(const char *path);

#endif /* HID_GAMEPAD_H */
