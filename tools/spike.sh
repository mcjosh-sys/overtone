#!/system/bin/sh
# Phase 0 spike harness. Live bind mounts in the global mount namespace, no
# module: nothing persists, and a reboot undoes everything.
#
#   su -M -c "sh tools/spike.sh up"      stage engine + patched config, mount, restart audio
#   su -M -c "sh tools/spike.sh down"    unmount, restart audio
#   su -M -c "sh tools/spike.sh status"  mounts, factory listing, engine status, logs, denials
#   su -M -c "sh tools/spike.sh set LINE ..."   write state.conf, one argument per line
#                                                  (e.g. enabled=1 [speaker] preamp=-6)
#   su -M -c "sh tools/spike.sh load FILE"      install FILE as state.conf
#   su -M -c "sh tools/spike.sh meters"  one line of live meters per instance
#   su -M -c "sh tools/spike.sh reload"  swap in a rebuilt engine and restart audio
set -e

HERE=$(cd "$(dirname "$0")/.." && pwd)
STAGE=/data/local/tmp/overtone-spike
SFX=/vendor/lib/soundfx
XML=/vendor/etc/audio/sku_lahaina/audio_effects.xml
CTL=/data/vendor/audio/overtone
UUID=dbe90e6c-a170-46a5-9ab5-b9531166827e
LIB=$HERE/engine/build/libovertone.so

die() { echo "spike: $*" >&2; exit 1; }
mounted() { grep -q " $1 " /proc/self/mountinfo; }

restart_audio() {
    # stop+start (not restart): audioserver's "stopped" trigger restarts the
    # HAL cleanly without the audioserver <-> HAL onrestart chain.
    stop audioserver
    sleep 1
    start audioserver
    i=0
    while [ "$(getprop init.svc.audioserver)" != running ] && [ $i -lt 20 ]; do sleep 0.5; i=$((i + 1)); done
    sleep 2
    echo "audioserver: $(getprop init.svc.audioserver), hal: $(getprop init.svc.vendor.audio-hal)"
}

ping_engine() {
    # The engine writes status only when asked (or when instances change).
    touch $CTL/ping 2>/dev/null
    sleep 0.3
}

write_state() {
    tmp=$CTL/.state.tmp
    : > "$tmp"
    for kv in "$@"; do echo "$kv" >> "$tmp"; done
    chown 1041:1005 "$tmp"
    chmod 0640 "$tmp"
    mv -f "$tmp" "$CTL/state.conf"
}

cmd_up() {
    [ "$(id -u)" = 0 ] || die "run as root (su -M -c ...)"
    [ -f "$LIB" ] || die "build the engine first (engine/build.sh)"
    if mounted $SFX || mounted $XML; then die "already up; run down first"; fi

    rm -rf $STAGE
    mkdir -p $STAGE/soundfx
    cp $SFX/* $STAGE/soundfx/
    cp "$LIB" $STAGE/soundfx/libovertone.so
    chown 0:2000 $STAGE/soundfx
    chmod 0755 $STAGE/soundfx
    chown 0:0 $STAGE/soundfx/*
    chmod 0644 $STAGE/soundfx/*
    chcon -R u:object_r:vendor_file:s0 $STAGE/soundfx

    cp $XML $STAGE/audio_effects.xml
    grep -q 'stream type="music"' $STAGE/audio_effects.xml && die "config already has a music postprocess stream; patcher needs merge logic"
    sed -i \
        -e "/<\/libraries>/i\\        <library name=\"overtone\" path=\"libovertone.so\"/>" \
        -e "/<\/effects>/i\\        <effect name=\"overtone\" library=\"overtone\" uuid=\"$UUID\"/>" \
        -e "/<\/postprocess>/i\\        <stream type=\"music\">\\
            <apply effect=\"overtone\"/>\\
        </stream>" \
        $STAGE/audio_effects.xml
    chown 0:0 $STAGE/audio_effects.xml
    chmod 0644 $STAGE/audio_effects.xml
    chcon u:object_r:vendor_configs_file:s0 $STAGE/audio_effects.xml
    echo "patched config:"
    grep -n overtone $STAGE/audio_effects.xml

    mkdir -p $CTL
    chown 1041:1005 $CTL
    chmod 0770 $CTL
    chcon u:object_r:vendor_audio_data_file:s0 $CTL
    write_state enabled=1   # no class sections: every output bypassed

    mount -o bind $STAGE/soundfx $SFX
    mount -o bind $STAGE/audio_effects.xml $XML
    echo "mounted:"
    grep -E " ($SFX|$XML) " /proc/self/mountinfo | cut -d' ' -f4,5
    restart_audio
}

cmd_down() {
    [ "$(id -u)" = 0 ] || die "run as root (su -M -c ...)"
    # Lazy unmount: the running HAL keeps the libraries it has mapped; the
    # restart below reloads everything from the real partition.
    if mounted $XML; then umount -l $XML; fi
    if mounted $SFX; then umount -l $SFX; fi
    restart_audio
    echo "unmounted; staging left in $STAGE, control dir left in $CTL"
}

cmd_status() {
    echo "== mounts"
    grep -E " ($SFX|$XML) " /proc/self/mountinfo | cut -d' ' -f4,5 || echo "(none)"
    echo "== effect factory (lshal debug)"
    lshal debug android.hardware.audio.effect@7.0::IEffectsFactory/default 2>/dev/null |
        grep -i -B1 -A6 overtone || echo "(overtone not listed)"
    echo "== engine status ($CTL/status)"
    ping_engine
    cat $CTL/status 2>/dev/null || echo "(no status file)"
    echo "== audioflinger effect chains mentioning overtone"
    dumpsys media.audio_flinger 2>/dev/null | grep -i -B3 -A3 overtone || echo "(none)"
    echo "== log"
    logcat -d -v time -s overtone 2>/dev/null | tail -n 15
    logcat -d -v time 2>/dev/null | grep -i -E "EffectsFactory|EffectsConfig|AudioPolicyEffects|libovertone" | tail -n 10
    echo "== selinux denials for the audio HAL"
    { dmesg 2>/dev/null; logcat -d -b all 2>/dev/null; } | grep 'avc:' | grep -E 'hal_audio|overtone' | tail -n 10 || true
}

cmd_reload() {
    [ "$(id -u)" = 0 ] || die "run as root (su -M -c ...)"
    mounted $SFX || die "not up"
    cp "$LIB" $STAGE/soundfx/.libovertone.so.new
    chown 0:0 $STAGE/soundfx/.libovertone.so.new
    chmod 0644 $STAGE/soundfx/.libovertone.so.new
    chcon u:object_r:vendor_file:s0 $STAGE/soundfx/.libovertone.so.new
    mv -f $STAGE/soundfx/.libovertone.so.new $STAGE/soundfx/libovertone.so
    restart_audio
}

case "$1" in
up) cmd_up ;;
reload) cmd_reload ;;
down) cmd_down ;;
status) cmd_status ;;
set) shift; write_state "$@"; echo "state.conf:"; cat $CTL/state.conf ;;
load) [ -f "$2" ] || die "load: no file $2"; tmp=$CTL/.state.tmp; cp "$2" "$tmp"; chown 1041:1005 "$tmp"
    chmod 0640 "$tmp"; mv -f "$tmp" "$CTL/state.conf"; echo "loaded $2" ;;
meters) ping_engine; grep -E "^(inst|config_error)" $CTL/status | grep -o -E "^config_error=.*|session=[0-9]+|class=[a-z]+|profile=[^ ]+|dev=0x[0-9a-f]+|vol=[0-9./]+|peak_[a-z]+_db=[-0-9.]+|gr_db=[0-9.]+|cpu_pct=[0-9.]+|seq=[0-9]+" | tr "\n" " "; echo ;;
*) die "usage: spike.sh up|down|reload|status|meters|set LINE...|load FILE" ;;
esac
