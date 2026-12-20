#define _POSIX_C_SOURCE 200809L
#include "bt_hid.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void sanitize_shell_name(const char *src, char *dst, size_t dst_len) {
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 1 < dst_len; i++) {
        char c = src[i];
        if (isalnum((unsigned char)c) || c == ' ' || c == '-' || c == '_') {
            dst[j++] = c;
        }
    }
    dst[j] = '\0';
}

static void trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) {
        memmove(s, s + 1, strlen(s));
    }
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) {
        s[--n] = '\0';
    }
}

void bt_hid_init(bt_hid_t *bt, const char *config_dir) {
    memset(bt, 0, sizeof(*bt));
    snprintf(bt->config_dir, sizeof(bt->config_dir), "%s",
             (config_dir && config_dir[0] != '\0') ? config_dir : "config");
    snprintf(bt->device_name, sizeof(bt->device_name), "ETS Dashboard");

    char path[384];
    snprintf(path, sizeof(path), "%s/device.conf", bt->config_dir);
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return;
    }

    char line[160];
    while (fgets(line, sizeof(line), fp)) {
        trim_ws(line);
        if (strncmp(line, "device_name=", 12) == 0) {
            const char *val = line + 12;
            if (val[0] != '\0') {
                snprintf(bt->device_name, sizeof(bt->device_name), "%s", val);
            }
        }
    }
    fclose(fp);
}

bool bt_hid_save_name(bt_hid_t *bt, const char *name) {
    if (!bt || !name || name[0] == '\0') {
        return false;
    }
    snprintf(bt->device_name, sizeof(bt->device_name), "%s", name);

    char cmd[320];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", bt->config_dir);
    (void)system(cmd);

    char path[384];
    snprintf(path, sizeof(path), "%s/device.conf", bt->config_dir);
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return false;
    }
    fprintf(fp, "device_name=%s\n", bt->device_name);
    fclose(fp);

    bt_hid_apply_alias(bt);
    return true;
}

void bt_hid_apply_alias(const bt_hid_t *bt) {
    if (!bt) {
        return;
    }
    char safe[48];
    sanitize_shell_name(bt->device_name, safe, sizeof(safe));
    if (safe[0] == '\0') {
        snprintf(safe, sizeof(safe), "ETS Dashboard");
    }
    char cmd[256];
    snprintf(cmd, sizeof(cmd),
             "(bluetoothctl system-alias '%s' >/dev/null 2>&1) &", safe);
    (void)system(cmd);
}

void bt_hid_start_discoverable(bt_hid_t *bt) {
    if (!bt) {
        return;
    }
    char safe[48];
    sanitize_shell_name(bt->device_name, safe, sizeof(safe));
    if (safe[0] == '\0') {
        snprintf(safe, sizeof(safe), "ETS Dashboard");
    }
    bt->enabled = true;
    bt->discoverable = true;

    char cmd[960];
    snprintf(cmd, sizeof(cmd),
             "(sudo -n rc-service bluetooth start; "
             "sleep 1; "
             "if ! pgrep -f '[b]t_hid_server.py' >/dev/null 2>&1; then "
             "  setsid sudo -n python3 scripts/bt_hid_server.py </dev/null >/tmp/bt-hid.log 2>&1 & "
             "  sleep 1; "
             "fi; "
             "bluetoothctl power on; "
             "bluetoothctl system-alias '%s'; "
             "bluetoothctl pairable on; "
             "bluetoothctl discoverable on; "
             "if ! pidof bluetoothctl >/dev/null 2>&1; then "
             "  (while true; do printf 'yes\\n'; sleep 1; done | "
             "   bluetoothctl --agent NoInputNoOutput) >/dev/null 2>&1 & "
             "fi) >/dev/null 2>&1 &",
             safe);
    printf("[bt] starting discoverable as '%s'\n", safe);
    fflush(stdout);
    (void)system(cmd);
}

void bt_hid_disconnect(bt_hid_t *bt) {
    if (!bt) {
        return;
    }
    char cmd[256];
    if (bt->connected_mac[0] != '\0') {
        snprintf(cmd, sizeof(cmd),
                 "(bluetoothctl disconnect %s; bluetoothctl discoverable off) >/dev/null 2>&1 &",
                 bt->connected_mac);
    } else {
        snprintf(cmd, sizeof(cmd),
                 "(bluetoothctl discoverable off) >/dev/null 2>&1 &");
    }
    printf("[bt] disconnecting %s\n", bt->connected_mac[0] ? bt->connected_mac : "(none)");
    fflush(stdout);
    bt->connected = false;
    bt->discoverable = false;
    bt->connected_mac[0] = '\0';
    bt->connected_name[0] = '\0';
    (void)system(cmd);
}

void bt_hid_stop(bt_hid_t *bt) {
    if (!bt) {
        return;
    }
    char cmd[512];
    if (bt->connected_mac[0] != '\0') {
        snprintf(cmd, sizeof(cmd),
                 "(for p in $(pidof bluetoothctl 2>/dev/null || true); do kill \"$p\" 2>/dev/null || true; done; "
                 "sudo -n pkill -f '[b]t_hid_server.py' 2>/dev/null || true; "
                 "bluetoothctl disconnect %s; bluetoothctl discoverable off; "
                 "bluetoothctl pairable off; bluetoothctl power off; "
                 "sudo -n rc-service bluetooth stop) >/dev/null 2>&1 &",
                 bt->connected_mac);
    } else {
        snprintf(cmd, sizeof(cmd),
                 "(for p in $(pidof bluetoothctl 2>/dev/null || true); do kill \"$p\" 2>/dev/null || true; done; "
                 "sudo -n pkill -f '[b]t_hid_server.py' 2>/dev/null || true; "
                 "bluetoothctl discoverable off; "
                 "bluetoothctl pairable off; bluetoothctl power off; "
                 "sudo -n rc-service bluetooth stop) >/dev/null 2>&1 &");
    }
    printf("[bt] stopping bluetooth (%s)\n",
           bt->connected_mac[0] ? bt->connected_mac : "none");
    fflush(stdout);
    bt->enabled = false;
    bt->connected = false;
    bt->discoverable = false;
    bt->connected_mac[0] = '\0';
    bt->connected_name[0] = '\0';
    (void)system(cmd);
}

void bt_hid_poll_status(bt_hid_t *bt) {
    if (!bt || !bt->enabled) {
        return;
    }

    FILE *fp = popen("timeout 1 bluetoothctl devices Connected 2>/dev/null", "r");
    if (!fp) {
        return;
    }

    char line[192];
    bool found = false;
    while (fgets(line, sizeof(line), fp)) {
        /* Format: "Device AA:BB:CC:DD:EE:FF My PC Name" */
        if (strncmp(line, "Device ", 7) == 0 && strlen(line) >= 24) {
            char mac[24];
            memset(mac, 0, sizeof(mac));
            memcpy(mac, line + 7, 17);
            char *name = line + 24;
            while (*name && isspace((unsigned char)*name)) {
                name++;
            }
            trim_ws(name);
            snprintf(bt->connected_mac, sizeof(bt->connected_mac), "%s", mac);
            snprintf(bt->connected_name, sizeof(bt->connected_name), "%s",
                     name[0] ? name : mac);
            bt->connected = true;
            bt->discoverable = false;
            found = true;
            break;
        }
    }
    pclose(fp);

    if (!found && bt->connected) {
        bt->connected = false;
        bt->connected_mac[0] = '\0';
        bt->connected_name[0] = '\0';
    }
}
