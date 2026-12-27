#!/bin/sh
# Builds a browser preview of the WebUI backed by a fake overtone.sh (mock-cli.js).
# Usage: tests/webui/preview.sh [outdir], then open <outdir>/index.html in a browser.
# Query parameters drive the preview; see preview-shim.js.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=${1:-${TMPDIR:-/tmp}/overtone-webui-preview}
mkdir -p "$out"
cp "$root"/module/webroot/*.js "$root"/module/webroot/*.css "$out"/
cp "$here/mock-cli.js" "$here/preview-shim.js" "$out"/
sed 's#<script src="format.js"></script>#<script src="mock-cli.js"></script><script src="preview-shim.js"></script><script src="format.js"></script>#' \
  "$root/module/webroot/index.html" > "$out/index.html"
echo "$out/index.html"
