#!/bin/sh
set -eu

# Sets up a composite USB gadget on Linux configfs exposing:
#   - hid.usb0 -> /dev/hidg0 (16-button, 2-axis USB HID Gamepad)
#   - ecm.usb0 -> usb0 Ethernet (keeps SSH over USB alive!)
#
# REQUIRES kernel config:
#   CONFIG_USB_CONFIGFS=y
#   CONFIG_USB_CONFIGFS_F_HID=y
#   CONFIG_USB_CONFIGFS_ECM=y (and/or CONFIG_USB_CONFIGFS_RNDIS=y)
#   CONFIG_USB_ETH should be disabled or built as a module (not built-in).

GADGET_DIR=/sys/kernel/config/usb_gadget/eurotruck
UDC_NAME="${UDC_NAME:-$(ls /sys/class/udc | head -n1)}"
APP_BIN="${APP_BIN:-$(dirname "$0")/../eurotruck-dash}"

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root: sudo $0" >&2
    exit 1
fi

if [ -z "$UDC_NAME" ]; then
    echo "No UDC found in /sys/class/udc" >&2
    exit 1
fi

if ! mountpoint -q /sys/kernel/config; then
    mount -t configfs none /sys/kernel/config
fi

if [ ! -d /sys/kernel/config/usb_gadget ]; then
    echo "ERROR: /sys/kernel/config/usb_gadget is missing." >&2
    echo "Rebuild the kernel with CONFIG_USB_CONFIGFS=y and CONFIG_USB_CONFIGFS_F_HID=y." >&2
    exit 1
fi

# Tear down previous instance if re-running
if [ -d "$GADGET_DIR" ]; then
    echo "" > "$GADGET_DIR/UDC" 2>/dev/null || true
    rm -f "$GADGET_DIR/configs/c.1/hid.usb0" "$GADGET_DIR/configs/c.1/ecm.usb0" 2>/dev/null || true
    rmdir "$GADGET_DIR/configs/c.1/strings/0x409" "$GADGET_DIR/configs/c.1" 2>/dev/null || true
    rmdir "$GADGET_DIR/functions/hid.usb0" "$GADGET_DIR/functions/ecm.usb0" 2>/dev/null || true
    rmdir "$GADGET_DIR/strings/0x409" "$GADGET_DIR" 2>/dev/null || true
fi

mkdir -p "$GADGET_DIR"
cd "$GADGET_DIR"

# Linux Foundation composite gadget IDs (change PID/VID for custom identity)
echo 0x1d6b > idVendor
echo 0x0104 > idProduct
echo 0x0100 > bcdDevice
echo 0x0200 > bcdUSB

mkdir -p strings/0x409
echo "0001"           > strings/0x409/serialnumber
echo "EuroTruckDash" > strings/0x409/manufacturer
echo "EuroTruck Dash" > strings/0x409/product

mkdir -p configs/c.1/strings/0x409
echo "ECM + HID Gamepad" > configs/c.1/strings/0x409/configuration
echo 250 > configs/c.1/MaxPower

# USB Ethernet (ECM) so SSH over usb0 stays up
mkdir -p functions/ecm.usb0
ln -s functions/ecm.usb0 configs/c.1/

# USB HID Gamepad -> /dev/hidg0
mkdir -p functions/hid.usb0
echo 0 > functions/hid.usb0/protocol
echo 0 > functions/hid.usb0/subclass
echo 4 > functions/hid.usb0/report_length

if [ -x "$APP_BIN" ]; then
    "$APP_BIN" --dump-descriptor functions/hid.usb0/report_desc
else
    # Identical 39-byte descriptor to src/hid_gamepad.c (Usage: Joystick 0x04)
    printf '\x05\x01\x09\x04\xa1\x01\x05\x09\x19\x01\x29\x10\x15\x00\x25\x01\x75\x01\x95\x10\x81\x02\x05\x01\x09\x30\x09\x31\x15\x81\x25\x7f\x75\x08\x95\x02\x81\x02\xc0' \
        > functions/hid.usb0/report_desc
fi
ln -s functions/hid.usb0 configs/c.1/

# Bind to USB Device Controller
if ! echo "$UDC_NAME" > UDC; then
    echo "ERROR: Failed to bind $UDC_NAME." >&2
    echo "If g_ether is built-in (CONFIG_USB_ETH=y), it already owns $UDC_NAME." >&2
    exit 1
fi

# Give non-root users in 'input' group access to /dev/hidg0
for _ in 1 2 3 4 5; do
    if [ -e /dev/hidg0 ]; then
        chgrp input /dev/hidg0 || true
        chmod 660 /dev/hidg0 || true
        break
    fi
    sleep 0.2
done

# Bring up usb0 with the existing SSH address
ip addr add 172.16.42.1/24 dev usb0 2>/dev/null || true
ip link set usb0 up 2>/dev/null || true

echo "USB gadget ready on $UDC_NAME (check /dev/hidg0 and usb0)."
