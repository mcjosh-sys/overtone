#!/data/data/com.termux/files/usr/bin/bash
# Refreshes update.json for root managers' update checks, builds the engine, runs every
# test suite and packs the flashable module:
#   dist/Overtone-<version>.zip
# Usage: tools/build-module.sh [--no-test]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# update.json first: the tests check it against module.prop. Root managers read it through
# module.prop's updateJson; it points at this version's release asset, so publish the zip
# as a GitHub release with this tag.
python3 - "$ROOT" <<'PY'
import json, os, sys
root = sys.argv[1]
props = dict(l.rstrip("\n").split("=", 1) for l in open(os.path.join(root, "module", "module.prop")) if "=" in l)
repo = "mcjosh-sys/overtone"
name = "Overtone-%s.zip" % props["version"]
update = {
    "version": props["version"],
    "versionCode": int(props["versionCode"]),
    "zipUrl": "https://github.com/%s/releases/download/%s/%s" % (repo, props["version"], name),
    "changelog": "https://raw.githubusercontent.com/%s/main/CHANGELOG.md" % repo,
}
with open(os.path.join(root, "update.json"), "w") as f:
    json.dump(update, f, indent=2)
    f.write("\n")
print("update.json ->", props["version"], "(%s)" % props["versionCode"])
PY

bash engine/build.sh
if [ "${1:-}" != --no-test ]; then
    bash engine/tests/run.sh
    bash tests/module/run.sh
    if [ -f tests/webui/run.js ]; then node tests/webui/run.js; fi
fi

python3 - "$ROOT" <<'PY'
import os, sys, zipfile
root = sys.argv[1]
mod = os.path.join(root, "module")
props = dict(l.rstrip("\n").split("=", 1) for l in open(os.path.join(mod, "module.prop")) if "=" in l)
os.makedirs(os.path.join(root, "dist"), exist_ok=True)
out = os.path.join(root, "dist", "Overtone-%s.zip" % props["version"])
EXEC = {"update-binary", "overtone"}

def add(z, src, arc):
    info = zipfile.ZipInfo(arc, date_time=(2026, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.external_attr = (0o755 if arc.endswith(".sh") or os.path.basename(arc) in EXEC else 0o644) << 16
    with open(src, "rb") as f:
        z.writestr(info, f.read())

with zipfile.ZipFile(out, "w") as z:
    for dirpath, dirs, files in os.walk(mod):
        dirs[:] = sorted(d for d in dirs if not d.startswith("."))
        for fn in sorted(files):
            if fn.startswith("."):
                continue
            full = os.path.join(dirpath, fn)
            add(z, full, os.path.relpath(full, mod))
    add(z, os.path.join(root, "engine", "build", "libovertone.so"), "system/vendor/lib/soundfx/libovertone.so")
    add(z, os.path.join(root, "LICENSE"), "LICENSE")
    add(z, os.path.join(root, "NOTICE"), "NOTICE")
    add(z, os.path.join(root, "LICENSES", "Apache-2.0.txt"), "LICENSES/Apache-2.0.txt")
print("built", os.path.relpath(out, root), os.path.getsize(out), "bytes")
PY
