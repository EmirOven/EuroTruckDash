# EuroTruckDash

A minimalist, mostly monochrome touchscreen dashboard and USB HID button box for Euro Truck Simulator 2, written in C with SDL3. Runs directly on Linux framebuffer (`fbdev` + `evdev`) with no window manager or desktop environment, and exposes buttons as a generic USB HID joystick over `/dev/hidg0`.

## Features

- **Three pages** switched by hardware face buttons or tapping the sidebar:
  - **Dashboard** (GPS arrow icon): top bar with speedometer, RPM bar, and in-game time, plus a map panel and telemetry slot.
  - **Buttons** (2x2 grid icon): edge-to-edge multi-page 3x4 grid of generic USB HID joystick buttons with custom labels and SVG/PNG icons. Navigate pages by swiping horizontally, pressing the physical volume buttons, or tapping the `<` / `>` chevrons in the thin volume-button indicator bar.
  - **Settings** (wrench icon): USB HID status, orientation, live HID button mask, rotate toggle, and exit button.
- **Landscape-only auto-rotation**: reads the IIO accelerometer (`/sys/bus/iio/devices/iio:device0`) to flip between `270°` and `90°`, keeping the sidebar aligned with the physical face buttons.
- **Generic USB HID joystick**: uses HID `Usage (Joystick)` (`0x04`) so Linux/ETS2 maps all 16 buttons sequentially (`BTN_JOYSTICK`) rather than to an Xbox gamepad layout. Falls back to dry-run mode when `/dev/hidg0` is unavailable.

## Dependencies

On Alpine / Nura:

```sh
sudo apk add gcc musl-dev make pkgconf sdl3 sdl3-dev
```

## Build

```sh
make
```

## Running

On the phone (direct `/dev/fb0` + auto-detected touch, pauses/restores `buffyboard`):

```sh
./scripts/run_wave2.sh
```

Or detached over SSH:

```sh
setsid ./scripts/run_wave2.sh </dev/null >/tmp/eurotruck-dash.log 2>&1 &
```

From a development PC (syncs files, builds on the device, and runs over SSH):

```sh
make dev
```

For desktop testing (windowed, dry-run HID unless `--hid` is provided):

```sh
./eurotruck-dash
```

Keyboard shortcuts on desktop: `1` / `2` / `3` switch pages, `Left` / `Right` scroll button pages, `R` rotates between `270°` and `90°`, `Esc` / `Q` quits.

## Companion App

Configure button pages, labels, HID button assignments, colors, and SVG/PNG icons from your PC (requires `PySide6` with `QtSvg`):

```sh
make companion
```

Clicking **Push to Phone** saves `config/buttons.conf`, rasterizes icons to lightweight `64x64` `ETDI` RGBA files in `config/icons/`, copies them to `wave2:~/EuroTruckDash/config/`, and sends `SIGUSR1` for live hot-reload.

### Options

```text
--hid <path>              HID gadget device (default: /dev/hidg0)
--config <dir>            Button config directory (default: config)
--fbdev <path>            Direct Linux framebuffer mode (e.g. /dev/fb0)
--touch <path|auto>       Evdev touchscreen for --fbdev (default: auto)
--rotate <0|90|180|270>   Force screen rotation (default: auto)
--dump-descriptor <path>  Write raw HID report descriptor and exit
--help                    Show help
```

## USB HID Gadget Setup

To expose both USB Ethernet (`usb0`) and the HID joystick (`/dev/hidg0`) via configfs (requires `CONFIG_USB_CONFIGFS=y`, `CONFIG_USB_CONFIGFS_ECM=y`, and `CONFIG_USB_CONFIGFS_F_HID=y`):

```sh
sudo ./scripts/setup_usb_gadget.sh
```
