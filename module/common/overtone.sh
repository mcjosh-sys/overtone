#!/system/bin/sh
# Overtone CLI. Contract: docs/config-format.md. Run as root: overtone help
#
# Environment overrides (tests): OVERTONE_MODDIR, OVERTONE_DATA, OVERTONE_CTL,
# OVERTONE_HAL_PID (skip HAL lookup; "none" = not running), OVERTONE_TEST=1
# (no chown/chcon/restart/mount).

MODDIR=${OVERTONE_MODDIR:-/data/adb/modules/overtone}
DATA=${OVERTONE_DATA:-/data/adb/overtone}
CTL=${OVERTONE_CTL:-/data/vendor/audio/overtone}
PROFILES_USER=$DATA/profiles
PROFILES_BUILTIN=$MODDIR/profiles
ASSIGN=$DATA/assign.conf
SAFE_FLAG=$DATA/safe_boot
CLASSES="speaker headphone bluetooth sco other"
BUILTIN_ORDER="flat balanced bass immersive vocal gaming night loud"
UUID=dbe90e6c-a170-46a5-9ab5-b9531166827e
MAX_PROFILE=8192
CR=$(printf '\r')
# Shell functions share one variable scope: helpers use names starting with _.

die() { echo "overtone: $*" >&2; exit 1; }
is_test() { [ "${OVERTONE_TEST:-0}" = 1 ]; }

valid_id() {
    case "$1" in
    '' | *[!a-z0-9_-]*) return 1 ;;
    esac
    [ ${#1} -le 32 ]
}

valid_class() {
    case " $CLASSES " in *" $1 "*) return 0 ;; esac
    return 1
}

# ---- files ----

# Atomic replace: write stdin to a temp file next to $1, then rename.
# $2 = mode, $3 = owner (optional, uid:gid), $4 = SELinux context (optional).
put() {
    _dst=$1 _tmp="$(dirname "$1")/.$(basename "$1").$$"
    cat > "$_tmp" || { rm -f "$_tmp"; return 1; }
    chmod "$2" "$_tmp"
    if ! is_test; then
        [ -n "$3" ] && chown "$3" "$_tmp"
        [ -n "$4" ] && chcon "$4" "$_tmp" 2>/dev/null
    fi
    mv -f "$_tmp" "$_dst"
}

ensure_dirs() {
    mkdir -p "$PROFILES_USER" || die "cannot create $PROFILES_USER"
    chmod 0700 "$DATA"
    if [ ! -d "$CTL" ]; then
        mkdir -p "$CTL" || die "cannot create $CTL"
        if ! is_test; then
            chown 1041:1005 "$CTL"
            chcon u:object_r:vendor_audio_data_file:s0 "$CTL" 2>/dev/null
        fi
        chmod 0770 "$CTL"
    fi
}

# Prints the effective file for a profile id, or nothing.
profile_file() {
    if [ -f "$PROFILES_USER/$1.conf" ]; then
        echo "$PROFILES_USER/$1.conf"
    elif [ -f "$PROFILES_BUILTIN/$1.conf" ]; then
        echo "$PROFILES_BUILTIN/$1.conf"
    fi
}

profile_exists() { [ "$1" = off ] || [ -n "$(profile_file "$1")" ]; }

# Reads assign.conf with defaults into a_enabled, a_speaker, ...
read_assign() {
    a_enabled=1 a_speaker=balanced a_headphone=balanced a_bluetooth=balanced a_sco=off a_other=off
    [ -f "$ASSIGN" ] || return 0
    while IFS='=' read -r _k _v; do
        _v=${_v%"$CR"}
        case "$_k" in
        enabled) [ "$_v" = 0 ] && a_enabled=0 || a_enabled=1 ;;
        speaker | headphone | bluetooth | sco | other) valid_id "$_v" && eval "a_$_k=\$_v" ;;
        esac
    done < "$ASSIGN"
}

write_assign() {
    {
        echo "enabled=$a_enabled"
        for _wc in $CLASSES; do eval "echo \"$_wc=\$a_$_wc\""; done
    } | put "$ASSIGN" 0600 || die "cannot write $ASSIGN"
}

# Every profile id: built-ins in their curated order, then the rest sorted.
all_ids() {
    for _id in $BUILTIN_ORDER; do [ -f "$PROFILES_BUILTIN/$_id.conf" ] && echo "$_id"; done
    for _f in "$PROFILES_BUILTIN"/*.conf "$PROFILES_USER"/*.conf; do
        [ -f "$_f" ] || continue
        _id=$(basename "$_f" .conf)
        valid_id "$_id" && [ "$_id" != off ] || continue
        case " $BUILTIN_ORDER " in *" $_id "*) [ -f "$PROFILES_BUILTIN/$_id.conf" ] && continue ;; esac
        echo "$_id"
    done | sort -u
}

# ---- compile ----

# One class section of state.conf: the profile's base keys, then its [class] section.
compile_class() {
    _c=$1 _id=$2
    echo "[$_c]"
    _f=$(profile_file "$_id")
    if [ "$_id" = off ] || [ -z "$_f" ]; then
        echo "profile=off"
        echo "bypass=1"
        return
    fi
    echo "profile=$_id"
    awk -v cls="$_c" '
        { sub(/\r$/, "") }
        /^[ \t]*(#|$)/ { next }
        /^[ \t]*\[/ { s = $0; sub(/^[ \t]*\[/, "", s); sub(/\].*$/, "", s); gsub(/[ \t]/, "", s); sec = s; next }
        /^[ \t]*(profile|description)[ \t]*=/ { next }
        sec == "" || sec == cls { print }
    ' "$_f"
}

cmd_apply() {
    ensure_dirs
    read_assign
    {
        echo "version=1"
        echo "enabled=$a_enabled"
        for _ac in $CLASSES; do
            eval "_aid=\$a_$_ac"
            compile_class "$_ac" "$_aid"
        done
    } | put "$CTL/state.conf" 0640 1041:1005 u:object_r:vendor_audio_data_file:s0 ||
        die "cannot write $CTL/state.conf"
}

# ---- engine ----

hal_pid() {
    if [ -n "${OVERTONE_HAL_PID:-}" ]; then
        [ "$OVERTONE_HAL_PID" = none ] || echo "$OVERTONE_HAL_PID"
        return
    fi
    for n in android.hardware.audio.service android.hardware.audio.service_64 \
        android.hardware.audio.service.mediatek vendor.audio-hal; do
        p=$(pidof "$n" 2>/dev/null)
        [ -n "$p" ] && { echo "${p%% *}"; return; }
    done
}

engine_loaded() {
    [ -n "$1" ] || return 1
    if [ -n "${OVERTONE_HAL_PID:-}" ]; then
        [ "${OVERTONE_LOADED:-1}" = 1 ]
        return
    fi
    grep -q libovertone.so "/proc/$1/maps" 2>/dev/null
}

status_pid() { sed -n 's/^pid=//p' "$CTL/status" 2>/dev/null; }
mtime() { stat -c %y "$1" 2>/dev/null; }

# Asks the engine for a fresh status file when its control thread runs in the
# current HAL (status pid = HAL pid); waits up to 1.5 s. Sets st_fresh=1/0.
refresh_status() {
    st_fresh=0
    [ -n "$1" ] || return
    [ "$(status_pid)" = "$1" ] || return
    before=$(mtime "$CTL/status")
    : > "$CTL/ping" 2>/dev/null || touch "$CTL/ping" 2>/dev/null
    i=0
    while [ $i -lt 15 ]; do
        if [ "$(mtime "$CTL/status")" != "$before" ]; then st_fresh=1; return; fi
        sleep 0.1
        i=$((i + 1))
    done
    st_fresh=1 # same pid: still this engine's numbers, just not refreshed
}

safe_active() {
    [ -f "$SAFE_FLAG" ] && [ "$(cat "$SAFE_FLAG" 2>/dev/null)" = "$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)" ]
}

module_version() { sed -n 's/^version=//p' "$MODDIR/module.prop" 2>/dev/null | head -n 1; }

# Conflicting modules (enabled ones): prints "id: reason" lines.
conflicts() {
    for _d in /data/adb/modules/*/; do
        [ -d "$_d" ] || continue
        _m=$(basename "$_d")
        [ "$_m" = overtone ] && continue
        [ -f "$_d/disable" ] || [ -f "$_d/remove" ] && continue
        _hit=$(find "$_d" \( -name libjamesdsp.so -o -name 'libv4a*.so' -o -name libswdap.so \
            -o -name libdlbdsservice.so -o -name libmisoundfx.so -o -name libarkamys.so \
            -o -name 'audio_effects*.xml' \) 2>/dev/null | head -n 1)
        [ -n "$_hit" ] || continue
        case "$_hit" in
        *.xml) echo "$_m: replaces $(basename "$_hit")" ;;
        *) echo "$_m: ships $(basename "$_hit")" ;;
        esac
    done
}

# Refreshed at boot and by doctor; status reads the cache (it is polled).
update_conflicts() { conflicts > "$DATA/conflicts" 2>/dev/null; }

# ---- status ----

cmd_status() {
    json=0
    [ "$1" = --json ] && json=1
    read_assign
    hp=$(hal_pid)
    loaded=0
    engine_loaded "$hp" && loaded=1
    st_fresh=0
    [ $loaded = 1 ] && refresh_status "$hp"
    safe=0
    safe_active && safe=1
    warn=""
    [ $safe = 1 ] && warn="${warn}Safe mode: the stock effects config is active until reboot
"
    [ -f "$MODDIR/disable" ] && warn="${warn}The module is disabled in the root manager
"
    [ -n "$hp" ] && [ $loaded = 0 ] && [ $safe = 0 ] && warn="${warn}The engine is not loaded: reboot after installing, or run overtone doctor
"
    [ -z "$hp" ] && warn="${warn}The audio HAL is not running
"
    cf=$(cat "$DATA/conflicts" 2>/dev/null)
    [ -n "$cf" ] && warn="${warn}$(printf '%s\n' "$cf" | sed 's/^/Possible conflict: /')
"
    statusf=/dev/null
    [ $st_fresh = 1 ] && statusf=$CTL/status
    printf '%s' "$warn" | awk -v json=$json -v mver="$(module_version)" -v safe=$safe -v loaded=$loaded \
        -v hp="$hp" -v en=$a_enabled -v as_speaker="$a_speaker" -v as_headphone="$a_headphone" \
        -v as_bluetooth="$a_bluetooth" -v as_sco="$a_sco" -v as_other="$a_other" -v statusf="$statusf" '
    function js(s) {
        gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s); gsub(/\t/, "\\t", s); gsub(/\r/, "\\r", s)
        gsub(/[\001-\037]/, "", s)
        return "\"" s "\""
    }
    function num(s) { return (s ~ /^-?[0-9]+(\.[0-9]+)?$/) ? s + 0 : "null" }
    function field(line, k,    i, n, a) {
        n = split(line, a, " ")
        for (i = 1; i <= n; i++) if (index(a[i], k "=") == 1) return substr(a[i], length(k) + 2)
        return ""
    }
    { if ($0 != "") warns[++nw] = $0 }
    END {
        ni = 0
        while ((getline l < statusf) > 0) {
            if (l ~ /^inst[0-9]+=/) { sub(/^inst[0-9]+=/, "", l); inst[++ni] = l }
            else if (index(l, "=")) { k = substr(l, 1, index(l, "=") - 1); st[k] = substr(l, index(l, "=") + 1) }
        }
        if (st["config_error"] != "") warns[++nw] = "Engine rejected state.conf: " st["config_error"]
        active = ""
        for (i = 1; i <= ni; i++) if (field(inst[i], "state") == "active") { active = field(inst[i], "class"); break }
        split("speaker headphone bluetooth sco other", cls, " ")
        as["speaker"] = as_speaker; as["headphone"] = as_headphone; as["bluetooth"] = as_bluetooth
        as["sco"] = as_sco; as["other"] = as_other
        if (active == "sco") warns[++nw] = "Media is going over Bluetooth hands-free (SCO): an app is holding call mode"
        if (json) {
            printf "{\"module\":{\"version\":%s,\"safe_mode\":%s},", js(mver), (safe ? "true" : "false")
            if (loaded)
                printf "\"engine\":{\"loaded\":true,\"version\":%s,\"pid\":%s,\"uptime_s\":%s,\"config_error\":%s},", \
                    (("engine" in st) ? js(st["engine"]) : "null"), hp + 0, \
                    (("uptime_s" in st) ? num(st["uptime_s"]) : "null"), js(st["config_error"])
            else
                printf "\"engine\":{\"loaded\":false,\"version\":null,\"pid\":null,\"uptime_s\":null,\"config_error\":null},"
            printf "\"enabled\":%s,\"assign\":{", (en == 1 ? "true" : "false")
            for (i = 1; i <= 5; i++) printf "%s%s:%s", ((i > 1) ? "," : ""), js(cls[i]), js(as[cls[i]])
            printf "},\"active_class\":%s,\"instances\":[", (active == "" ? "null" : js(active))
            for (i = 1; i <= ni; i++) {
                l = inst[i]
                printf "%s{\"session\":%s,\"state\":%s,\"class\":%s,\"profile\":%s,\"device\":%s,\"rate\":%s,", \
                    ((i > 1) ? "," : ""), num(field(l, "session")), js(field(l, "state")), js(field(l, "class")), \
                    js(field(l, "profile")), js(field(l, "dev")), num(field(l, "rate"))
                printf "\"volume\":%s,\"peak_in_db\":%s,\"peak_out_db\":%s,\"gr_db\":%s,\"clips\":%s,\"cpu_pct\":%s,", \
                    num(field(l, "vol")), num(field(l, "peak_in_db")), num(field(l, "peak_out_db")), \
                    num(field(l, "gr_db")), num(field(l, "clips")), num(field(l, "cpu_pct"))
                printf "\"virtualizer\":%s}", ((field(l, "vz") == "") ? "null" : js(field(l, "vz")))
            }
            printf "],\"warnings\":["
            for (i = 1; i <= nw; i++) printf "%s%s", ((i > 1) ? "," : ""), js(warns[i])
            printf "]}\n"
        } else {
            printf "Overtone %s, %s\n", (mver == "" ? "(module not found)" : mver), (en == 1 ? "on" : "off")
            if (loaded) printf "Engine: %s, HAL pid %s%s\n", (("engine" in st) ? st["engine"] : "loaded, idle"), hp, \
                (("uptime_s" in st) ? ", up " st["uptime_s"] " s" : "")
            else printf "Engine: not loaded\n"
            printf "Profiles:"
            for (i = 1; i <= 5; i++) printf " %s=%s", cls[i], as[cls[i]]
            printf "\n"
            for (i = 1; i <= ni; i++) {
                l = inst[i]
                vz = field(l, "vz")
                printf "Session %s (%s): %s, profile %s, dev %s, in %s dB, out %s dB, limiter %s dB, cpu %s%%%s\n", \
                    field(l, "session"), field(l, "state"), field(l, "class"), field(l, "profile"), field(l, "dev"), \
                    field(l, "peak_in_db"), field(l, "peak_out_db"), field(l, "gr_db"), field(l, "cpu_pct"), \
                    ((vz != "" && vz != "off") ? ", virtualizer " vz : "")
            }
            if (loaded && ni == 0) printf "Nothing playing through the engine\n"
            for (i = 1; i <= nw; i++) printf "! %s\n", warns[i]
        }
    }'
}

# ---- profiles ----

meta() {
    awk -v k="$1" '{ sub(/\r$/, "") }
        /^[ \t]*\[/ { exit }
        { i = index($0, "="); if (!i) next; key = substr($0, 1, i - 1); gsub(/[ \t]/, "", key)
          if (key == k) { v = substr($0, i + 1); sub(/^[ \t]+/, "", v); sub(/[ \t]+$/, "", v); print v; exit } }' "$2" 2>/dev/null
}

# JSON string of a whole file (newlines kept as \n).
json_file() {
    awk 'BEGIN { printf "\"" }
        { gsub(/\\/, "\\\\"); gsub(/"/, "\\\""); gsub(/\t/, "\\t"); gsub(/\r/, "\\r"); gsub(/[\001-\037]/, "")
          printf "%s\\n", $0 }
        END { printf "\"" }' "$1"
}

json_str() { printf '%s' "$1" | awk 'BEGIN { ORS = ""; printf "\"" } { gsub(/\\/, "\\\\"); gsub(/"/, "\\\""); gsub(/[\001-\037]/, ""); if (NR > 1) printf "\\n"; print } END { printf "\"" }'; }

cmd_profiles() {
    first=1
    [ "$1" = --json ] && printf '{"profiles":['
    for id in $(all_ids); do
        f=$(profile_file "$id")
        name=$(meta name "$f")
        [ -n "$name" ] || name=$id
        desc=$(meta description "$f")
        builtin=false overridden=false
        [ -f "$PROFILES_BUILTIN/$id.conf" ] && builtin=true
        [ $builtin = true ] && [ -f "$PROFILES_USER/$id.conf" ] && overridden=true
        if [ "$1" = --json ]; then
            [ $first = 1 ] || printf ','
            printf '{"id":"%s","name":%s,"description":%s,"builtin":%s,"overridden":%s}' \
                "$id" "$(json_str "$name")" "$(json_str "$desc")" $builtin $overridden
        else
            tag=""
            [ $builtin = false ] && tag=" (user)"
            [ $overridden = true ] && tag=" (edited)"
            printf '%-12s %s%s\n' "$id" "$name" "$tag"
        fi
        first=0
    done
    [ "$1" = --json ] && printf ']}\n'
    return 0
}

cmd_show() {
    id=$1
    valid_id "$id" || die "bad profile id: $id"
    f=$(profile_file "$id")
    [ -n "$f" ] || die "no such profile: $id"
    if [ "$2" = --json ]; then
        builtin=false overridden=false
        [ -f "$PROFILES_BUILTIN/$id.conf" ] && builtin=true
        [ $builtin = true ] && [ -f "$PROFILES_USER/$id.conf" ] && overridden=true
        printf '{"id":"%s","builtin":%s,"overridden":%s,"content":%s}\n' "$id" $builtin $overridden "$(json_file "$f")"
    else
        cat "$f"
    fi
}

cmd_save() {
    id=$1 b64=$2
    valid_id "$id" || die "bad profile id (use a-z, 0-9, _ and -, up to 32): $id"
    [ "$id" = off ] && die "the id 'off' is reserved"
    [ -n "$b64" ] || die "usage: overtone save <id> <base64>"
    case "$b64" in *[!A-Za-z0-9+/=]*) die "content is not valid base64" ;; esac
    [ ${#b64} -le $(((MAX_PROFILE + 2) / 3 * 4 + 4)) ] || die "profile too large (max $MAX_PROFILE bytes)"
    ensure_dirs
    tmp=$PROFILES_USER/.save.$$
    printf '%s' "$b64" | base64 -d > "$tmp" 2>/dev/null || { rm -f "$tmp"; die "content is not valid base64"; }
    size=$(wc -c < "$tmp")
    [ "$size" -le $MAX_PROFILE ] || { rm -f "$tmp"; die "profile too large (max $MAX_PROFILE bytes)"; }
    # Text lines only: key=value, [section], # comment or blank.
    bad=$(tr -d '\r' < "$tmp" | awk '
        /[\001-\010\013\014\016-\037\177]/ { print NR; exit }
        /^[ \t]*$/ || /^[ \t]*#/ { next }
        /^[ \t]*\[[a-z]+\][ \t]*$/ { next }
        /^[ \t]*[a-z0-9_]+[ \t]*=/ { next }
        { print NR; exit }')
    # (awk can't see NUL bytes; tr can.)
    if [ -n "$bad" ] || [ "$(tr -d '\000' < "$tmp" | wc -c)" -ne "$size" ]; then
        rm -f "$tmp"
        die "not a profile file (line ${bad:-?}: expected key=value, [section] or # comment)"
    fi
    chmod 0644 "$tmp"
    mv -f "$tmp" "$PROFILES_USER/$id.conf" || die "cannot write the profile"
    echo "saved $id"
    cmd_apply
}

cmd_delete() {
    id=$1
    valid_id "$id" || die "bad profile id: $id"
    [ -f "$PROFILES_USER/$id.conf" ] || die "no user profile named $id"
    rm -f "$PROFILES_USER/$id.conf"
    if [ ! -f "$PROFILES_BUILTIN/$id.conf" ]; then
        read_assign
        changed=0
        for c in $CLASSES; do
            eval "cur=\$a_$c"
            if [ "$cur" = "$id" ]; then eval "a_$c=balanced"; changed=1; fi
        done
        [ $changed = 1 ] && write_assign
    fi
    echo "deleted $id"
    cmd_apply
}

# Class of the output playing now (from the engine), else speaker.
active_class() {
    hp=$(hal_pid)
    c=""
    if engine_loaded "$hp"; then
        refresh_status "$hp"
        [ $st_fresh = 1 ] && c=$(awk '/^inst[0-9]+=/ && / state=active / {
            for (i = 1; i <= NF; i++) if ($i ~ /^class=/) { sub(/^class=/, "", $i); print $i; exit } }' "$CTL/status")
    fi
    echo "${c:-speaker}"
}

cmd_use() {
    id=$1 target=$2
    valid_id "$id" || die "bad profile id: $id"
    profile_exists "$id" || die "no such profile: $id"
    [ -n "$target" ] || target=$(active_class)
    [ "$target" = all ] || valid_class "$target" || die "bad output class: $target (speaker, headphone, bluetooth, sco, other or all)"
    ensure_dirs
    read_assign
    if [ "$target" = all ]; then
        for c in $CLASSES; do eval "a_$c=\$id"; done
    else
        eval "a_$target=\$id"
    fi
    write_assign
    echo "$target: $id"
    cmd_apply
}

cmd_switch() {
    ensure_dirs
    read_assign
    a_enabled=$1
    write_assign
    cmd_apply
    [ "$1" = 1 ] && echo "on" || echo "off"
}

cmd_cycle() {
    c=$(active_class)
    read_assign
    eval "cur=\$a_$c"
    ids="$(all_ids) off"
    next="" take=0 first=""
    for id in $ids; do
        [ -z "$first" ] && first=$id
        if [ $take = 1 ]; then next=$id; break; fi
        [ "$id" = "$cur" ] && take=1
    done
    [ -n "$next" ] || next=$first
    eval "a_$c=\$next"
    write_assign
    name=Off
    [ "$next" != off ] && name=$(meta name "$(profile_file "$next")")
    echo "$c: ${name:-$next}"
    cmd_apply
}

# ---- doctor ----

cmd_doctor() {
    json=0
    [ "$1" = --json ] && json=1
    out=""
    check() { out="$out$1	$2	$3
"; }
    sku=$(getprop ro.boot.product.vendor.sku 2>/dev/null)
    hp=$(hal_pid)

    if [ -f "$MODDIR/module.prop" ]; then
        if [ -f "$MODDIR/disable" ]; then check "Module enabled" 0 "disabled in the root manager"
        else check "Module enabled" 1 "$(module_version)"; fi
    else
        check "Module enabled" 0 "$MODDIR not found"
    fi
    if [ -f /vendor/lib/soundfx/libovertone.so ]; then check "Engine file in place" 1 "/vendor/lib/soundfx/libovertone.so"
    else check "Engine file in place" 0 "/vendor/lib/soundfx/libovertone.so missing (module not mounted? reboot)"; fi

    xml=""
    for f in /odm/etc/audio_effects.xml "/vendor/etc/audio/sku_$sku/audio_effects.xml" /vendor/etc/audio_effects.xml; do
        [ -f "$f" ] && { xml=$f; break; }
    done
    if [ -z "$xml" ]; then check "Effects config patched" 0 "no audio_effects.xml found"
    elif grep -q 'name="overtone"' "$xml"; then check "Effects config patched" 1 "$xml"
    else check "Effects config patched" 0 "$xml has no overtone entry"; fi

    if [ -z "$hp" ]; then check "Engine loaded" 0 "audio HAL not running"
    elif engine_loaded "$hp"; then check "Engine loaded" 1 "mapped by the audio HAL (pid $hp)"
    else check "Engine loaded" 0 "the audio HAL (pid $hp) has not loaded it"; fi

    if [ -d "$CTL" ]; then
        own=$(stat -c %u "$CTL" 2>/dev/null)
        ctx=$(ls -Zd "$CTL" 2>/dev/null | awk '{ print $1 }')
        if [ "$own" = 1041 ] && [ "${ctx#*vendor_audio_data_file}" != "$ctx" ]; then
            check "Control directory" 1 "$CTL"
        else
            check "Control directory" 0 "$CTL owner $own, label $ctx (want 1041, vendor_audio_data_file)"
        fi
    else
        check "Control directory" 0 "$CTL missing"
    fi
    if [ -f "$CTL/state.conf" ]; then check "Settings compiled" 1 "$CTL/state.conf"
    else check "Settings compiled" 0 "no state.conf (run overtone apply)"; fi

    st_fresh=0
    engine_loaded "$hp" && refresh_status "$hp"
    if [ $st_fresh = 1 ]; then
        err=$(sed -n 's/^config_error=//p' "$CTL/status")
        if [ -z "$err" ]; then check "Engine accepted settings" 1 "$(sed -n 's/^config_loads=//p' "$CTL/status") loads"
        else check "Engine accepted settings" 0 "$err"; fi
    else
        check "Engine accepted settings" 1 "engine idle (starts with the first music playback)"
    fi
    if safe_active; then check "Safe mode off" 0 "stock effects config active until reboot"
    else check "Safe mode off" 1 ""; fi
    update_conflicts
    cf=$(tr '\n' ';' < "$DATA/conflicts" 2>/dev/null | sed 's/;$//; s/;/; /g')
    if [ -n "$cf" ]; then check "No conflicting modules" 0 "$cf"
    else check "No conflicting modules" 1 ""; fi

    printf '%s' "$out" | awk -F '\t' -v json=$json '
        function js(s) { gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s); gsub(/[\001-\037]/, "", s); return "\"" s "\"" }
        { n++; name[n] = $1; ok[n] = $2; det[n] = $3 }
        END {
            if (json) {
                printf "{\"checks\":["
                for (i = 1; i <= n; i++)
                    printf "%s{\"name\":%s,\"ok\":%s,\"detail\":%s}", ((i > 1) ? "," : ""), js(name[i]), (ok[i] ? "true" : "false"), js(det[i])
                printf "]}\n"
            } else {
                for (i = 1; i <= n; i++) printf "[%s] %s%s\n", (ok[i] ? " ok " : "FAIL"), name[i], (det[i] != "" ? ": " det[i] : "")
            }
        }'
}

# ---- recovery ----

restart_audio() {
    is_test && { echo "(test) restart audio"; return; }
    stop audioserver
    sleep 1
    start audioserver
    i=0
    while [ "$(getprop init.svc.audioserver)" != running ] && [ $i -lt 20 ]; do sleep 0.5; i=$((i + 1)); done
    sleep 1
}

# Puts the stock effects configs back over the patched ones until reboot.
cmd_safe() {
    [ -d "$MODDIR/stock" ] || die "no stock configs saved in $MODDIR/stock"
    n=0
    for f in $(cd "$MODDIR/stock" && find . -name '*.xml' | sed 's|^\./||'); do
        target=/$f
        [ -f "$target" ] || continue
        if is_test; then echo "(test) bind $MODDIR/stock/$f -> $target"
        else nsenter -t 1 -m mount -o bind "$MODDIR/stock/$f" "$target" || die "bind mount failed: $target"; fi
        n=$((n + 1))
    done
    [ $n -gt 0 ] || die "no stock config matches a live path"
    mkdir -p "$DATA"
    cat /proc/sys/kernel/random/boot_id > "$SAFE_FLAG" 2>/dev/null
    restart_audio
    echo "safe mode: stock effects config active until reboot ($n file(s))"
}

# Boot: called from service.sh. Compiles settings, then watches the HAL for a crash
# loop during the first 3 minutes; on one, disables the module and enters safe mode.
cmd_boot() {
    ensure_dirs
    cmd_apply
    update_conflicts
    [ -f "$MODDIR/disable" ] && return 0
    last=$(hal_pid) changes=0 t=0
    while [ $t -lt 180 ]; do
        sleep 5
        t=$((t + 5))
        p=$(hal_pid)
        if [ -n "$p" ] && [ "$p" != "$last" ]; then
            changes=$((changes + 1))
            last=$p
        fi
        if [ $changes -ge 3 ]; then
            echo "$(date '+%F %T') audio HAL restarted $changes times in ${t}s after boot: module disabled, safe mode" >> "$DATA/watchdog.log"
            touch "$MODDIR/disable"
            cmd_safe > /dev/null 2>&1
            return 1
        fi
    done
}

usage() {
    cat << 'EOF'
usage: overtone <command>
  status [--json]          engine, outputs and live meters
  profiles [--json]        list profiles
  show <id> [--json]       print a profile
  save <id> <base64>       save a user profile, then apply
  delete <id>              delete a user profile, then apply
  use <id> [CLASS|all]     assign a profile (default: the output playing now)
  on | off                 global switch
  apply                    recompile the engine settings
  cycle                    next profile for the output playing now
  doctor [--json]          diagnostics
  safe                     stock effects config until reboot, restart audio
  restart-audio            restart the audio services (about 3 s of silence)
CLASS: speaker, headphone, bluetooth, sco, other
EOF
}

[ "$(id -u)" = 0 ] || is_test || die "run as root (su -c overtone ...)"

cmd=$1
[ $# -gt 0 ] && shift
case "$cmd" in
status) cmd_status "$@" ;;
profiles) cmd_profiles "$@" ;;
show) cmd_show "$@" ;;
save) cmd_save "$@" ;;
delete) cmd_delete "$@" ;;
use) cmd_use "$@" ;;
on) cmd_switch 1 ;;
off) cmd_switch 0 ;;
apply) cmd_apply && echo "applied" ;;
cycle) cmd_cycle ;;
doctor) cmd_doctor "$@" ;;
safe) cmd_safe ;;
restart-audio) restart_audio && echo "audio restarted" ;;
boot) cmd_boot ;;
conflicts) ensure_dirs; update_conflicts; cat "$DATA/conflicts" ;;
help | -h | --help | '') usage ;;
*) usage >&2; exit 1 ;;
esac
