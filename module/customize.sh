#!/system/bin/sh
# Installer (sourced by the root manager; $MODPATH holds the unpacked module).
SKIPUNZIP=0
UUID=dbe90e6c-a170-46a5-9ab5-b9531166827e
DATA=${OVERTONE_DATA:-/data/adb/overtone}

ui_print "- Overtone $(sed -n 's/^version=//p' "$MODPATH/module.prop")"
if [ "$APATCH" = "true" ]; then ui_print "- Root: APatch ${APATCH_VER:-}"
elif [ "$KSU" = "true" ]; then ui_print "- Root: KernelSU ${KSU_VER:-}"
elif [ -n "$MAGISK_VER_CODE" ]; then
  ui_print "- Root: Magisk ${MAGISK_VER:-$MAGISK_VER_CODE}"
  ui_print "  WebUI: open with WebUI X or KsuWebUI (Magisk has no built-in WebUI)"
fi

# The engine is a 32-bit library for an effect HAL that loads from /vendor/lib/soundfx.
[ -d /vendor/lib/soundfx ] || abort "! /vendor/lib/soundfx not found: this device's audio HAL isn't supported yet"
# It uses NEON with fused multiply-add: any ARMv8 CPU ("asimd"), or ARMv7 with VFPv4.
grep -q -w -E 'asimd|vfpv4' /proc/cpuinfo || abort "! This CPU lacks NEON with fused multiply-add (ARMv8 or VFPv4)"
HAL=$(ls /vendor/bin/hw/android.hardware.audio.service* 2>/dev/null | head -n 1)
if [ -n "$HAL" ]; then
  bits=$(dd if="$HAL" bs=1 skip=4 count=1 2>/dev/null | od -An -tu1 | tr -d ' ')
  [ "$bits" = 2 ] && abort "! The audio HAL is 64-bit; this release ships a 32-bit engine only"
  ui_print "- Audio HAL: $(basename "$HAL") (32-bit)"
else
  ui_print "- Audio HAL binary not found; continuing (doctor will tell after reboot)"
fi

# Copies owner, group, mode and SELinux label from a live path to a module path.
mirror() {
  set -- "$1" "$2" "$(stat -c '%u %g %a' "$1" 2>/dev/null)" "$(ls -Zd "$1" 2>/dev/null | awk '{ print $1 }')"
  [ -n "$3" ] || return 0
  chown "$(echo "$3" | cut -d' ' -f1):$(echo "$3" | cut -d' ' -f2)" "$2"
  chmod "$(echo "$3" | cut -d' ' -f3)" "$2"
  case "$4" in u:object_r:*) chcon "$4" "$2" ;; esac
}

# Same, for every directory between /vendor and a live path's parent.
mirror_dirs() {
  d=$(dirname "$1")
  while [ "$d" != / ] && [ "$d" != . ]; do
    mirror "$d" "$MODPATH/system$d"
    d=$(dirname "$d")
  done
}

set_perm_recursive "$MODPATH" 0 0 0755 0644
for f in customize.sh service.sh action.sh uninstall.sh common/overtone.sh system/bin/overtone; do
  set_perm "$MODPATH/$f" 0 0 0755
done

# Engine library
LIB=$MODPATH/system/vendor/lib/soundfx/libovertone.so
[ -f "$LIB" ] || abort "! engine library missing from the zip"
mirror_dirs /vendor/lib/soundfx/libovertone.so
set_perm "$LIB" 0 0 0644 u:object_r:vendor_file:s0

# Effects configs: patch each one the HAL might read. Each patched copy overlays the
# live file; the stripped copy in stock/ is what "overtone safe" puts back.
SKU=$(getprop ro.boot.product.vendor.sku)
n=0
for f in ${SKU:+/vendor/etc/audio/sku_$SKU/audio_effects.xml} /vendor/etc/audio_effects.xml; do
  [ -f "$f" ] || continue
  out=$MODPATH/system$f stock=$MODPATH/stock$f
  mkdir -p "$(dirname "$out")" "$(dirname "$stock")"
  awk -v mode=strip -f "$MODPATH/common/patch_xml.awk" "$f" > "$stock" || abort "! could not read $f"
  awk -v mode=patch -v uuid=$UUID -f "$MODPATH/common/patch_xml.awk" "$f" > "$out" ||
    abort "! $f doesn't look like a standard effects config; not touching it"
  [ "$(grep -c '<!-- overtone -->' "$out")" -ge 3 ] || abort "! patching $f failed"
  mirror_dirs "$f"
  mirror "$f" "$out"
  mirror "$f" "$stock"
  ui_print "- Patched $f"
  n=$((n + 1))
done
[ $n -gt 0 ] || abort "! no audio_effects.xml found (old .conf configs aren't supported)"
[ -f /odm/etc/audio_effects.xml ] && ui_print "! /odm/etc/audio_effects.xml exists and takes priority; it is not patched"

# Settings
mkdir -p "$DATA/profiles"
chmod 0700 "$DATA"
if [ ! -f "$DATA/assign.conf" ]; then
  printf 'enabled=1\nspeaker=balanced\nheadphone=balanced\nbluetooth=balanced\nsco=off\nother=off\n' > "$DATA/assign.conf"
  chmod 0600 "$DATA/assign.conf"
fi
if [ -d /data/vendor/audio ]; then
  OVERTONE_MODDIR=$MODPATH sh "$MODPATH/common/overtone.sh" apply > /dev/null ||
    ui_print "! could not write the engine settings yet; they are written at boot"
fi

c=$(OVERTONE_MODDIR=$MODPATH sh "$MODPATH/common/overtone.sh" conflicts 2>/dev/null)
if [ -n "$c" ]; then
  echo "$c" | while read -r l; do ui_print "! Possible conflict: $l"; done
  ui_print "  Two effect engines on the same audio can clash; consider disabling one"
fi

ui_print "- Profiles: $(ls "$MODPATH/profiles" | sed 's/\.conf$//' | tr '\n' ' ')"
ui_print "- Reboot to start. Then: WebUI, Action button, or su -c overtone status"
ui_print "- If audio ever breaks: su -c overtone safe (stock config until reboot)"
