#!/usr/bin/env bash
# Build Orchid Radio on the pinned official Meshtastic core.
# Usage: tools/build.sh [pio environment] [extra pio arguments]
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
core="$root/meshtastic"
env=${1:-papermono-core}
shift || true

[ -f "$core/platformio.ini" ] || { echo "Run: git submodule update --init --recursive" >&2; exit 1; }

# Link our build definitions in, and keep the links out of the submodule's git status.
exclude=$(git -C "$core" rev-parse --absolute-git-dir)/info/exclude
mkdir -p "$(dirname "$exclude")"
link() {
    ln -sfn "$root/variant/$1" "$core/$2"
    grep -qxF "/$2" "$exclude" 2>/dev/null || echo "/$2" >> "$exclude"
}
link m5stack_papermono variants/esp32s3/m5stack_papermono
link m5stack_cardputer variants/esp32s3/m5stack_cardputer
link core_test variants/native/orchid_core_test

shopt -s nullglob
for patch in "$root"/patches/*.patch; do
    if git -C "$core" apply --reverse --check "$patch" 2>/dev/null; then continue; fi
    git -C "$core" apply --check "$patch" || { echo "Patch no longer applies: $patch" >&2; exit 1; }
    git -C "$core" apply "$patch"
done

export PLATFORMIO_CORE_DIR=${PLATFORMIO_CORE_DIR:-$root/.pio-core/core}
exec pio run -d "$core" -e "$env" "$@"
