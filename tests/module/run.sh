#!/data/data/com.termux/files/usr/bin/bash
# Module tests, run on the host without root: the effects-config patcher, the CLI
# (through its OVERTONE_* overrides) and the built-in profiles (compiled by the CLI,
# parsed by the engine's parser). Each runs under dash and the phone's /system/bin/sh
# with /system/bin/awk, the shell and awk the module gets on the device.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
M=$ROOT/module
VERSION=$(sed -n 's/^version=//p' "$M/module.prop")
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
pass() { :; }
fail() { echo "FAIL: $*"; fails=$((fails + 1)); }
check() { if eval "$2"; then pass; else fail "$1"; fi; }
json_ok() { python3 -c 'import json,sys; json.load(sys.stdin)' 2>/dev/null; }
UUID=dbe90e6c-a170-46a5-9ab5-b9531166827e

clang -std=c11 -O1 -Wall -Werror -I"$ROOT/engine/include" -I"$ROOT/engine/src" \
    "$ROOT/engine/src/config.c" "$ROOT/engine/tests/parse_check.c" -o "$T/parse_check"

# ---------- patcher ----------
cat > "$T/plain.xml" <<'X'
<?xml version="1.0" encoding="UTF-8"?>
<!-- Example in a comment, must be ignored:
    <libraries>
        <library name="overtone" path="libovertone.so"/>
    </libraries>
-->
<audio_effects_conf version="2.0" xmlns="http://schemas.android.com/audio/audio_effects_conf/v2_0">
    <libraries>
        <library name="bundle" path="libbundlewrapper.so"/>
    </libraries>
    <effects>
        <effect name="bassboost" library="bundle" uuid="8631f300-72e2-11df-b57e-0002a5d5c51b"/>
    </effects>
    <postprocess>
        <stream type="voice_call">
            <apply effect="voice_helper"/>
        </stream>
    </postprocess>
    <preprocess>
        <stream type="voice_communication">
            <apply effect="aec"/>
        </stream>
    </preprocess>
</audio_effects_conf>
X
# existing music stream; no trailing newline; CRLF
printf '<audio_effects_conf version="2.0">\r\n    <libraries>\r\n    </libraries>\r\n    <effects>\r\n    </effects>\r\n    <postprocess>\r\n        <stream type="music">\r\n            <apply effect="music_helper"/>\r\n        </stream>\r\n    </postprocess>\r\n</audio_effects_conf>' > "$T/music.xml"
# no postprocess section
cat > "$T/nopost.xml" <<'X'
<audio_effects_conf version="2.0">
    <libraries>
    </libraries>
    <effects>
    </effects>
</audio_effects_conf>
X
# the Phase 0 harness output (unmarked lines and a whole music block, outside comments)
python3 - "$T/plain.xml" "$T/spike.xml" "$UUID" <<'PY'
import sys
src, dst, uuid = sys.argv[1:]
t = open(src).read()
body = t.index("<audio_effects_conf")
head, rest = t[:body], t[body:]
rest = rest.replace("    </libraries>", '        <library name="overtone" path="libovertone.so"/>\n    </libraries>', 1)
rest = rest.replace("    </effects>", '        <effect name="overtone" library="overtone" uuid="%s"/>\n    </effects>' % uuid, 1)
rest = rest.replace("    </postprocess>", '        <stream type="music">\n            <apply effect="overtone"/>\n        </stream>\n    </postprocess>', 1)
open(dst, "w").write(head + rest)
PY
printf '<not_effects/>\n' > "$T/other.xml"

for SH in dash /system/bin/sh; do
for AWK in awk /system/bin/awk; do
    tag="[$SH $AWK]"
    P() { env -u LD_PRELOAD "$AWK" -v mode="$1" -v uuid=$UUID -f "$M/common/patch_xml.awk" "$2"; }
    for x in plain music nopost spike; do
        P patch "$T/$x.xml" > "$T/$x.p" || fail "$tag patch $x"
        check "$tag $x: well-formed" "python3 -c 'import xml.dom.minidom,sys; xml.dom.minidom.parse(sys.argv[1])' '$T/$x.p'"
        check "$tag $x: one library" "[ \$(grep -c '<library name=\"overtone\".*<!-- overtone -->' '$T/$x.p') = 1 ]"
        check "$tag $x: one effect" "[ \$(grep -c '<effect name=\"overtone\".*<!-- overtone -->' '$T/$x.p') = 1 ]"
        check "$tag $x: one apply" "[ \$(grep -c '<apply effect=\"overtone\"/>.*<!-- overtone -->' '$T/$x.p') = 1 ]"
        P patch "$T/$x.p" > "$T/$x.pp"
        check "$tag $x: idempotent" "cmp -s '$T/$x.p' '$T/$x.pp'"
        P strip "$T/$x.p" > "$T/$x.s"
        tr -d '\r' < "$T/$x.xml" | sed -e '$a\' > "$T/$x.norm"
        [ $x = spike ] && tr -d '\r' < "$T/plain.xml" > "$T/$x.norm"
        check "$tag $x: strip restores the original" "cmp -s '$T/$x.s' '$T/$x.norm'"
    done
    python3 - "$T/plain.p" <<'PY' || fail "$tag plain: apply is inside a music postprocess stream"
import sys, xml.etree.ElementTree as E
r = E.parse(sys.argv[1]).getroot(); ns = {"n": r.tag[1:].split("}")[0]} if r.tag.startswith("{") else None
q = lambda p: r.findall(p.replace("n:", "{%s}" % ns["n"]) if ns else p.replace("n:", ""))
assert [a.get("effect") for a in q("./n:postprocess/n:stream[@type='music']/n:apply")] == ["overtone"]
assert not q("./n:preprocess/n:stream[@type='music']")
PY
    check "$tag music: apply joins the existing stream" "grep -A2 'stream type=\"music\"' '$T/music.p' | grep -q music_helper && [ \$(grep -c 'stream type=\"music\"' '$T/music.p') = 1 ]"
    check "$tag nopost: new postprocess section" "[ \$(grep -c '<postprocess>' '$T/nopost.p') = 1 ]"
    check "$tag comment example untouched" "grep -q '^        <library name=\"overtone\" path=\"libovertone.so\"/>\$' '$T/plain.p'"
    if P patch "$T/other.xml" > /dev/null 2>&1; then fail "$tag non-config should be refused"; fi
done
done

# ---------- CLI ----------
run_cli_tests() {
    SH=$1 AWKDIR=$2
    tag="[$SH]"
    export OVERTONE_TEST=1 OVERTONE_MODDIR=$T/mod OVERTONE_DATA=$T/data OVERTONE_CTL=$T/ctl OVERTONE_HAL_PID=none
    rm -rf "$T/mod" "$T/data" "$T/ctl"
    mkdir -p "$T/mod"
    cp -r "$M/profiles" "$M/module.prop" "$T/mod/"
    O() { env -u LD_PRELOAD PATH="$AWKDIR:$PATH" $SH "$M/common/overtone.sh" "$@"; }

    O apply > /dev/null || fail "$tag apply"
    check "$tag state.conf written" "[ -f '$T/ctl/state.conf' ]"
    check "$tag state.conf mode" "[ \$(stat -c %a '$T/ctl/state.conf') = 640 ]"
    "$T/parse_check" "$T/ctl/state.conf" > "$T/parsed" || fail "$tag engine rejects the compiled defaults: $(cat "$T/parsed")"
    check "$tag defaults: balanced on speaker" "grep -q '  speaker profile=balanced bypass=0' '$T/parsed'"
    check "$tag defaults: sco off" "grep -q '  sco profile=off bypass=1' '$T/parsed'"
    check "$tag balanced speaker: virtual bass + hpf" "grep '  speaker ' '$T/parsed' | grep -q 'hpf=130 bands=4 bass=2'"
    check "$tag balanced headphone: no hpf" "grep '  headphone ' '$T/parsed' | grep -q 'hpf=0 bands=4 bass=0'"

    # every built-in, every class: engine parse succeeds, keys known, values in range
    for f in "$M"/profiles/*.conf; do
        id=$(basename "$f" .conf)
        O use "$id" all > /dev/null || fail "$tag use $id all"
        "$T/parse_check" "$T/ctl/state.conf" > "$T/parsed" || fail "$tag $id: engine rejects: $(cat "$T/parsed")"
        [ "$(grep -c "profile=$id bypass=0" "$T/parsed")" = 5 ] || fail "$tag $id: not on all 5 classes"
        unknown=$(awk -F= '/^[ \t]*(#|\[|$)/ { next } { k = $1; gsub(/[ \t]/, "", k)
            if (k !~ /^(name|description|bypass|preamp|auto_preamp|hpf|eq([1-9]|10)|bass|bass_freq|bass_gain|vb_cutoff|vb_amount|width|crossfeed|virtualizer|loudness|limiter)$/) print k }' "$f")
        [ -z "$unknown" ] || fail "$tag $id: unknown keys: $unknown"
        sections=$(grep -o '^\[[a-z]*\]' "$f" | tr -d '[]' | grep -v -x -E 'speaker|headphone|bluetooth|sco|other' || true)
        [ -z "$sections" ] || fail "$tag $id: unknown sections: $sections"
        grep -q '^name=' "$f" && grep -q '^description=' "$f" || fail "$tag $id: needs name and description"
    done
    check "$tag immersive: virtualizer on headphones and bluetooth only" "O use immersive all > /dev/null && $T/parse_check $T/ctl/state.conf > $T/parsed && grep '  headphone ' $T/parsed | grep -q 'xfeed=1 vz=2' && grep '  bluetooth ' $T/parsed | grep -q 'vz=2' && grep '  speaker ' $T/parsed | grep -q 'vz=0'"
    check "$tag bass speaker: eq1 off in section" "O use bass all > /dev/null && $T/parse_check $T/ctl/state.conf | grep '  speaker ' | grep -q 'bands=2 bass=2'"

    out=$(O profiles --json)
    check "$tag profiles --json parses" "printf '%s' '$out' | json_ok"
    check "$tag profiles order" "printf '%s' '$out' | python3 -c 'import json,sys; ids=[p[\"id\"] for p in json.load(sys.stdin)[\"profiles\"]]; assert ids[:8]==\"flat balanced bass immersive vocal gaming night loud\".split(), ids'"

    # save: user profile with UTF-8 name, then it is listed, shown, used, cycled, deleted
    b64=$(printf 'name=Café mix\ndescription=Mine "quoted"\neq1=peak 1000 3 1\n[speaker]\nhpf=150\n' | base64 -w0)
    O save mine "$b64" > /dev/null || fail "$tag save mine"
    check "$tag saved file" "grep -q 'Café' '$T/data/profiles/mine.conf'"
    out=$(O profiles --json)
    check "$tag user profile listed" "printf '%s' '$out' | python3 -c 'import json,sys; p={x[\"id\"]:x for x in json.load(sys.stdin)[\"profiles\"]}; assert p[\"mine\"][\"name\"]==\"Café mix\" and p[\"mine\"][\"description\"]==\"Mine \\\"quoted\\\"\" and not p[\"mine\"][\"builtin\"]'"
    out=$(O show mine --json)
    check "$tag show --json" "printf '%s' '$out' | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d[\"content\"].startswith(\"name=Café mix\\n\") and d[\"content\"].endswith(\"hpf=150\\n\") and d[\"builtin\"] is False'"
    O use mine bluetooth > /dev/null
    check "$tag use mine bluetooth" "grep -q '^bluetooth=mine\$' '$T/data/assign.conf' && sed -n '/^\[bluetooth\]/,/^\[/p' '$T/ctl/state.conf' | grep -q '^profile=mine\$'"
    check "$tag section filtered per class" "! sed -n '/^\[bluetooth\]/,/^\[sco\]/p' '$T/ctl/state.conf' | grep -q hpf=150"
    check "$tag description not compiled" "! grep -q '^description=' '$T/ctl/state.conf'"
    O delete mine > /dev/null || fail "$tag delete mine"
    check "$tag delete falls back to balanced" "grep -q '^bluetooth=balanced\$' '$T/data/assign.conf'"

    # override a built-in, then delete brings it back without reassigning
    O use bass speaker > /dev/null
    O save bass "$(printf 'name=My Bass\nbass=shelf\nbass_gain=9\n' | base64 -w0)" > /dev/null
    out=$(O profiles --json)
    check "$tag overridden flag" "printf '%s' '$out' | python3 -c 'import json,sys; p={x[\"id\"]:x for x in json.load(sys.stdin)[\"profiles\"]}; assert p[\"bass\"][\"overridden\"] and p[\"bass\"][\"builtin\"] and p[\"bass\"][\"name\"]==\"My Bass\"'"
    O delete bass > /dev/null
    check "$tag built-in back, still assigned" "grep -q '^speaker=bass\$' '$T/data/assign.conf' && O show bass | grep -q '^name=Bass\$'"

    # refusals
    if O save off "$b64" 2>/dev/null; then fail "$tag save off accepted"; fi
    if O save 'Bad Id' "$b64" 2>/dev/null; then fail "$tag bad id accepted"; fi
    if O save x '!!notbase64' 2>/dev/null; then fail "$tag bad base64 accepted"; fi
    if O save x "$(printf 'just some words\n' | base64 -w0)" 2>/dev/null; then fail "$tag non-profile accepted"; fi
    if O save x "$(printf 'name=a\001b\n' | base64 -w0)" 2>/dev/null; then fail "$tag control character accepted"; fi
    if O save x "$(printf 'name=a\000b\n' | base64 -w0)" 2>/dev/null; then fail "$tag NUL accepted"; fi
    if O save x "$(head -c 9000 /dev/zero | tr '\0' 'a' | sed 's/^/a=/' | base64 -w0)" 2>/dev/null; then fail "$tag oversize accepted"; fi
    if O use nosuch speaker 2>/dev/null; then fail "$tag use of missing profile accepted"; fi
    if O use bass kitchen 2>/dev/null; then fail "$tag bad class accepted"; fi
    if O delete balanced 2>/dev/null; then fail "$tag deleting a built-in accepted"; fi
    if O show nosuch 2>/dev/null; then fail "$tag show of missing profile accepted"; fi
    check "$tag no temp files left" "[ -z \"\$(ls -A '$T/data/profiles' | grep '^\.' || true)\" ] && [ -z \"\$(ls -A '$T/ctl' | grep '^\.' || true)\" ]"

    # on/off, use off, cycle (no engine: speaker)
    O off > /dev/null
    check "$tag off" "grep -q '^enabled=0\$' '$T/ctl/state.conf'"
    O on > /dev/null
    O use off headphone > /dev/null
    check "$tag use off" "sed -n '/^\[headphone\]/,/^\[/p' '$T/ctl/state.conf' | grep -q '^bypass=1\$'"
    O use loud speaker > /dev/null
    out=$(O cycle)
    check "$tag cycle wraps to off" "[ '$out' = 'speaker: Off' ]"
    out=$(O cycle)
    check "$tag cycle from off to first" "[ '$out' = 'speaker: Flat' ]"

    # status: no HAL, then a running engine with a status file from this HAL pid
    out=$(O status --json)
    check "$tag status (no HAL) parses" "printf '%s' '$out' | json_ok"
    check "$tag status (no HAL) fields" "printf '%s' '$out' | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d[\"engine\"][\"loaded\"] is False and d[\"engine\"][\"pid\"] is None and d[\"active_class\"] is None and d[\"instances\"]==[] and d[\"module\"][\"version\"]==\"$VERSION\" and d[\"assign\"][\"speaker\"]==\"flat\" and d[\"enabled\"] is True'"
    cat > "$T/ctl/status" <<'S'
engine=0.1.0
pid=4242
uptime_s=310
config_loads=4
config_seq=8
config_error=line 3: bad value for "x"
enabled=1
inst0=session=12321 io=77 state=ready class=speaker profile=flat rate=48000 fmt=float dev=0x2 vol=0.435 peak_in_db=-60.0 peak_out_db=-61.0 gr_db=0.0 clips=0 cpu_pct=0.10 blocks=5 seq=8
inst1=session=999 io=77 state=active class=bluetooth profile=bass rate=48000 fmt=float dev=0x80 vol=1.000 peak_in_db=-6.1 peak_out_db=-3.2 gr_db=1.5 clips=2 cpu_pct=0.60 blocks=50 seq=8 vz=room
instances=2
S
    out=$(OVERTONE_HAL_PID=4242 O status --json)
    check "$tag status parses" "printf '%s' '$out' | json_ok"
    check "$tag status fields" "printf '%s' '$out' | python3 -c '
import json,sys; d=json.load(sys.stdin); e=d[\"engine\"]; i=d[\"instances\"]
assert e==dict(loaded=True,version=\"0.1.0\",pid=4242,uptime_s=310,config_error=\"line 3: bad value for \\\"x\\\"\"), e
assert d[\"active_class\"]==\"bluetooth\" and len(i)==2
assert i[1]==dict(session=999,state=\"active\",**{\"class\":\"bluetooth\"},profile=\"bass\",device=\"0x80\",rate=48000,volume=1.0,peak_in_db=-6.1,peak_out_db=-3.2,gr_db=1.5,clips=2,cpu_pct=0.6,virtualizer=\"room\"), i[1]
assert i[0][\"virtualizer\"] is None, i[0]
assert any(\"rejected\" in w for w in d[\"warnings\"])'"
    check "$tag status text" "OVERTONE_HAL_PID=4242 O status | grep -q 'Session 999 (active): bluetooth, profile bass'"
    check "$tag status text: virtualizer" "OVERTONE_HAL_PID=4242 O status | grep 'Session 999' | grep -q 'cpu 0.60%, virtualizer room\$'"
    check "$tag status text: no virtualizer" "OVERTONE_HAL_PID=4242 O status | grep 'Session 12321' | grep -q 'cpu 0.10%\$'"
    OVERTONE_HAL_PID=4242 O use vocal > /dev/null
    check "$tag use defaults to the active class" "grep -q '^bluetooth=vocal\$' '$T/data/assign.conf'"
    out=$(OVERTONE_HAL_PID=4242 OVERTONE_LOADED=0 O status --json)
    check "$tag loaded=false hides engine fields" "printf '%s' '$out' | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d[\"engine\"][\"loaded\"] is False and d[\"engine\"][\"version\"] is None and d[\"instances\"]==[] and d[\"warnings\"]'"
    rm -f "$T/ctl/status"

    out=$(O doctor --json)
    check "$tag doctor --json parses" "printf '%s' '$out' | python3 -c 'import json,sys; c=json.load(sys.stdin)[\"checks\"]; assert len(c)>=8 and all(set(x)=={\"name\",\"ok\",\"detail\"} for x in c)'"
    mkdir -p "$T/mod/stock/vendor/etc"
    check "$tag safe refuses without live targets" "! O safe 2>/dev/null"
    unset OVERTONE_TEST OVERTONE_MODDIR OVERTONE_DATA OVERTONE_CTL OVERTONE_HAL_PID
}
run_cli_tests dash /data/data/com.termux/files/usr/bin
run_cli_tests /system/bin/sh /system/bin

# ---------- release metadata ----------
python3 - "$M/module.prop" "$ROOT/update.json" "$ROOT/CHANGELOG.md" <<'PY' || fail "release metadata out of step (run tools/build-module.sh, add a CHANGELOG entry)"
import json, re, sys
props = dict(l.rstrip("\n").split("=", 1) for l in open(sys.argv[1]) if "=" in l)
u = json.load(open(sys.argv[2]))
v, code = props["version"], int(props["versionCode"])
assert re.fullmatch(r"v\d+\.\d+\.\d+", v), v
assert props["updateJson"] == "https://raw.githubusercontent.com/mcjosh-sys/overtone/main/update.json"
assert u["version"] == v and u["versionCode"] == code, (u, v, code)
assert u["zipUrl"] == "https://github.com/mcjosh-sys/overtone/releases/download/%s/Overtone-%s.zip" % (v, v), u["zipUrl"]
assert u["changelog"] == "https://raw.githubusercontent.com/mcjosh-sys/overtone/main/CHANGELOG.md"
assert ("### %s " % v) in open(sys.argv[3]).read(), "no CHANGELOG entry for " + v
PY

for f in "$M"/*.sh "$M"/common/*.sh "$M"/system/bin/overtone; do
    /system/bin/sh -n "$f" || fail "syntax: $f"
done

if [ $fails = 0 ]; then echo "module: all passed"; else echo "module: $fails FAILED"; exit 1; fi
