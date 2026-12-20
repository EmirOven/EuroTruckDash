#ifndef BT_HID_H
#define BT_HID_H

#include <stdbool.h>

typedef struct {
    bool enabled;
    bool discoverable;
    bool connected;
    char device_name[48];
    char connected_name[64];
    char connected_mac[24];
    char config_dir[256];
} bt_hid_t;

/* Load device_name from <config_dir>/device.conf (default "ETS Dashboard"). */
void bt_hid_init(bt_hid_t *bt, const char *config_dir);

/* Persist device_name to <config_dir>/device.conf. */
bool bt_hid_save_name(bt_hid_t *bt, const char *name);

/* Set adapter discoverable with bt->device_name (non-blocking background command). */
void bt_hid_start_discoverable(bt_hid_t *bt);

/* Disconnect active BT device and stop discoverability (non-blocking). */
void bt_hid_disconnect(bt_hid_t *bt);

/* Stop Bluetooth service completely (non-blocking). */
void bt_hid_stop(bt_hid_t *bt);

/* Update BlueZ system-alias (non-blocking). */
void bt_hid_apply_alias(const bt_hid_t *bt);

/* Refresh connected/enabled status from BlueZ (call infrequently, e.g. every few seconds). */
void bt_hid_poll_status(bt_hid_t *bt);

#endif /* BT_HID_H */
