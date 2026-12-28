#!/system/bin/sh
# Compiles the settings, then watches the audio HAL for a crash loop for 3 minutes.
MODDIR="${0%/*}"
sh "$MODDIR/common/overtone.sh" boot > /dev/null 2>&1 &
