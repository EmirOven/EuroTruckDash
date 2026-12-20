#!/bin/sh
set -eu

DIR="$(cd "$(dirname "$0")/.." && pwd)"
CURSOR_BLINK="/sys/class/graphics/fbcon/cursor_blink"

BUFFY_WAS_RUNNING=0
OLD_CURSOR_BLINK=""
CLEANED_UP=0
APP_PID=""

cleanup() {
    if [ "$CLEANED_UP" -eq 1 ]; then
        return
    fi
    CLEANED_UP=1

    if [ -n "$APP_PID" ]; then
        kill -TERM "$APP_PID" 2>/dev/null || true
        wait "$APP_PID" 2>/dev/null || true
        APP_PID=""
    fi

    if [ -n "$OLD_CURSOR_BLINK" ] && [ -e "$CURSOR_BLINK" ]; then
        echo "$OLD_CURSOR_BLINK" | sudo -n tee "$CURSOR_BLINK" >/dev/null 2>&1 || true
    fi
    if [ -w /dev/tty1 ]; then
        printf '\033[?25h' > /dev/tty1 2>/dev/null || true
    fi
    if [ "$BUFFY_WAS_RUNNING" -eq 1 ]; then
        sudo -n rc-service buffyboard start >/dev/null 2>&1 || true
    fi
}

trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

if pidof buffyboard >/dev/null 2>&1 || (command -v rc-service >/dev/null 2>&1 && rc-service buffyboard status >/dev/null 2>&1); then
    BUFFY_WAS_RUNNING=1
    sudo -n rc-service buffyboard stop >/dev/null 2>&1 || true
    if pidof buffyboard >/dev/null 2>&1; then
        sudo -n pkill -9 -x buffyboard >/dev/null 2>&1 || true
    fi
fi

if [ -e "$CURSOR_BLINK" ]; then
    OLD_CURSOR_BLINK="$(cat "$CURSOR_BLINK" 2>/dev/null || true)"
    echo 0 | sudo -n tee "$CURSOR_BLINK" >/dev/null 2>&1 || true
fi

if command -v rc-service >/dev/null 2>&1 && ! pidof bluetoothd >/dev/null 2>&1; then
    sudo -n rc-service bluetooth restart >/dev/null 2>&1 || true
fi

if [ -w /dev/tty1 ]; then
    printf '\033[?25l' > /dev/tty1 2>/dev/null || true
fi

# Render with SDL3 software renderer directly to /dev/fb0 + auto-detected touch
# (bypasses Mesa/llvmpipe which segfaults on Wave II's ARMv7 Cortex-A8).
# Run in background + wait so INT/TERM traps fire immediately and restore state.
"$DIR/eurotruck-dash" --fbdev /dev/fb0 --touch auto "$@" &
APP_PID=$!
STATUS=0
wait "$APP_PID" || STATUS=$?
APP_PID=""
exit "$STATUS"
