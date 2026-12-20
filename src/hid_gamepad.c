#include "hid_gamepad.h"

#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define BT_HID_UDP_PORT 25556

/*
 * Standard USB HID Joystick Report Descriptor (4-byte input report):
 *   Byte 0-1: 16 generic buttons (bit 0 = Button 1 .. bit 15 = Button 16)
 *   Byte 2:   X axis (-127..127)
 *   Byte 3:   Y axis (-127..127)
 *
 * Uses Usage (Joystick) 0x04 instead of Usage (Game Pad) 0x05 so Linux/SDL/ETS2
 * expose generic joystick buttons (BTN_JOYSTICK 0x120..0x12F) rather than
 * mapping to Xbox gamepad buttons (BTN_SOUTH, BTN_EAST, skipped BTN_C/BTN_Z).
 */
const uint8_t hid_gamepad_report_desc[] = {
    0x05, 0x01, /* Usage Page (Generic Desktop Controls) */
    0x09, 0x04, /* Usage (Joystick)                      */
    0xA1, 0x01, /* Collection (Application)              */
    0x05, 0x09, /*   Usage Page (Button)                 */
    0x19, 0x01, /*   Usage Minimum (Button 1)            */
    0x29, 0x10, /*   Usage Maximum (Button 16)           */
    0x15, 0x00, /*   Logical Minimum (0)                 */
    0x25, 0x01, /*   Logical Maximum (1)                 */
    0x75, 0x01, /*   Report Size (1)                     */
    0x95, 0x10, /*   Report Count (16)                   */
    0x81, 0x02, /*   Input (Data, Variable, Absolute)    */
    0x05, 0x01, /*   Usage Page (Generic Desktop Controls) */
    0x09, 0x30, /*   Usage (X)                           */
    0x09, 0x31, /*   Usage (Y)                           */
    0x15, 0x81, /*   Logical Minimum (-127)              */
    0x25, 0x7F, /*   Logical Maximum (127)               */
    0x75, 0x08, /*   Report Size (8)                     */
    0x95, 0x02, /*   Report Count (2)                    */
    0x81, 0x02, /*   Input (Data, Variable, Absolute)    */
    0xC0        /* End Collection                        */
};

const size_t hid_gamepad_report_desc_len = sizeof(hid_gamepad_report_desc);

static bool send_report(hid_gamepad_t *gp) {
    uint8_t report[HID_GAMEPAD_REPORT_SIZE];
    report[0] = (uint8_t)(gp->buttons & 0xFFu);
    report[1] = (uint8_t)((gp->buttons >> 8) & 0xFFu);
    report[2] = (uint8_t)gp->axis_x;
    report[3] = (uint8_t)gp->axis_y;

    /* Always forward to local Bluetooth HID server if running (open lazily) */
    if (gp->bt_udp_fd < 0) {
        gp->bt_udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
    }
    if (gp->bt_udp_fd >= 0) {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(BT_HID_UDP_PORT);
        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        (void)sendto(gp->bt_udp_fd, report, sizeof(report), MSG_DONTWAIT,
                     (const struct sockaddr *)&dst, sizeof(dst));
    }

    if (gp->dry_run || gp->fd < 0) {
        fprintf(stdout, "[HID dry-run] buttons=0x%04x x=%d y=%d\n",
                gp->buttons, (int)gp->axis_x, (int)gp->axis_y);
        fflush(stdout);
        return true;
    }

    ssize_t written = write(gp->fd, report, sizeof(report));
    if (written == (ssize_t)sizeof(report)) {
        return true;
    }

    if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return false;
    }

    fprintf(stderr, "[HID] write to %s failed: %s\n",
            gp->device_path, strerror(errno));
    return false;
}

bool hid_gamepad_open(hid_gamepad_t *gp, const char *path) {
    memset(gp, 0, sizeof(*gp));
    gp->fd = -1;
    gp->bt_udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
    gp->dry_run = true;

    const char *dev = (path && path[0] != '\0') ? path : "/dev/hidg0";
    snprintf(gp->device_path, sizeof(gp->device_path), "%s", dev);

    int fd = open(gp->device_path, O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "[HID] cannot open %s (%s); running in dry-run mode\n",
                gp->device_path, strerror(errno));
        return false;
    }

    gp->fd = fd;
    gp->dry_run = false;
    fprintf(stdout, "[HID] opened %s (report size %d bytes, desc %zu bytes)\n",
            gp->device_path, HID_GAMEPAD_REPORT_SIZE, hid_gamepad_report_desc_len);
    return true;
}

void hid_gamepad_close(hid_gamepad_t *gp) {
    if (!gp) {
        return;
    }
    if (!gp->dry_run && gp->fd >= 0) {
        hid_gamepad_reset(gp);
        close(gp->fd);
    }
    gp->fd = -1;
    /* Keep gp->bt_udp_fd open so Bluetooth HID reports continue after closing /dev/hidg0 */
    gp->dry_run = true;
}

bool hid_gamepad_set_button(hid_gamepad_t *gp, int button_index, bool pressed) {
    if (!gp || button_index < 0 || button_index >= HID_GAMEPAD_MAX_BUTTONS) {
        return false;
    }

    uint16_t mask = (uint16_t)(1u << button_index);
    uint16_t next = pressed ? (uint16_t)(gp->buttons | mask)
                            : (uint16_t)(gp->buttons & (uint16_t)~mask);
    if (next == gp->buttons) {
        return true;
    }

    gp->buttons = next;
    return send_report(gp);
}

bool hid_gamepad_reset(hid_gamepad_t *gp) {
    if (!gp) {
        return false;
    }
    gp->buttons = 0;
    gp->axis_x = 0;
    gp->axis_y = 0;
    return send_report(gp);
}

bool hid_gamepad_write_descriptor(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "failed to open %s for writing: %s\n", path, strerror(errno));
        return false;
    }
    size_t n = fwrite(hid_gamepad_report_desc, 1, hid_gamepad_report_desc_len, fp);
    fclose(fp);
    if (n != hid_gamepad_report_desc_len) {
        fprintf(stderr, "short write to %s (%zu/%zu bytes)\n",
                path, n, hid_gamepad_report_desc_len);
        return false;
    }
    return true;
}
