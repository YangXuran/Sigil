#!/bin/sh
set -eu
cd "$(dirname "$0")"
if [ -f /sys/class/backlight/backlight/brightness ]; then
    CUR_BL=$(cat /sys/class/backlight/backlight/brightness 2>/dev/null || echo 1)
    if [ "${CUR_BL}" = "0" ]; then
        MAX_BL=$(cat /sys/class/backlight/backlight/max_brightness 2>/dev/null || echo 100)
        echo "${MAX_BL}" | sudo -n tee /sys/class/backlight/backlight/brightness >/dev/null 2>&1 || \
            echo "${MAX_BL}" > /sys/class/backlight/backlight/brightness 2>/dev/null || true
    fi
fi
systemctl --user stop APPLaunch.service
trap 'systemctl --user start APPLaunch.service' EXIT
./sigil_ui
