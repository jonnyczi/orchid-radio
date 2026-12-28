#!/usr/bin/env bash
# Runs the small-screen interface through its tours and fails on a crash or memory error.
# The pictures for the README come from here too: all names in them are made up.
# Usage: tools/lcd_sim/screenshots.sh <build folder> [folder for the PNG files]   (needs Pillow)
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
"$root/tools/lcd_sim/build.sh" "$1"
sim=$(cd "$1" && pwd)/sim
png=${2:+$(realpath -m "$2")}
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
mkdir shots card
for tour in first_start tour manage chinese; do
    rm -rf chats
    "$sim" "$work/chats" < "$root/tools/lcd_sim/$tour.txt" > "$tour.log" 2>&1 || { tail -40 "$tour.log"; echo "The $tour tour failed." >&2; exit 1; }
    echo "$tour: ok"
done
[ "$(find shots -name '*.ppm' | wc -l)" -ge 30 ] || { echo "Screens are missing." >&2; exit 1; }
if [ -n "$png" ]; then
    mkdir -p "$png"
    python3 - "$png" shots/*.ppm <<'PY'
import pathlib, sys
from PIL import Image
for name in sys.argv[2:]:
    image = Image.open(name)
    image.resize((image.width * 2, image.height * 2), Image.NEAREST).quantize(32).save(
        pathlib.Path(sys.argv[1]) / (pathlib.Path(name).stem + ".png"), optimize=True)
PY
fi
