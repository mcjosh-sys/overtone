#!/system/bin/sh
# Runs the module installer against the live device without installing: the zip is
# unpacked into a scratch MODPATH, the root manager's helpers are stubbed, and the
# settings paths point into the scratch dir, so the running audio isn't touched.
#   su -M -c "sh tools/install-dryrun.sh dist/Overtone-v0.1.0.zip"
# Leaves the result in /data/local/tmp/overtone-dryrun for inspection.
set -e
ZIP=$(readlink -f "$1")
W=/data/local/tmp/overtone-dryrun
rm -rf "$W"
mkdir -p "$W/mod" "$W/data" "$W/ctl"
cd "$W/mod" && unzip -q "$ZIP" && cd - > /dev/null
export MODPATH=$W/mod OVERTONE_DATA=$W/data OVERTONE_CTL=$W/ctl APATCH=true APATCH_VER=dryrun
ui_print() { echo "$1"; }
abort() { echo "$1"; echo "ABORTED"; exit 1; }
set_perm() { chown "$2:$3" "$1"; chmod "$4" "$1"; [ -n "$5" ] && chcon "$5" "$1"; return 0; }
set_perm_recursive() {
    find "$1" -type d | while read -r d; do set_perm "$d" "$2" "$3" "$4" "$6"; done
    find "$1" -type f | while read -r f; do set_perm "$f" "$2" "$3" "$5" "$6"; done
}
. "$MODPATH/customize.sh"
echo "== result"
cd "$MODPATH" && find system stock -exec ls -Zdn {} + | awk '{ print $1, $3 ":" $4, $5, $NF }'
