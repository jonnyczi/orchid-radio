#!/usr/bin/env bash
# Move Orchid Radio to another official Meshtastic release, then build and test it.
# Usage: tools/update_meshtastic.sh v2.8.x.abcdef
# Nothing is committed. If a patch, a build or a test fails, the previous version is put back.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
core="$root/meshtastic"
tag=${1:?usage: tools/update_meshtastic.sh <official tag>}
old=$(git -C "$core" rev-parse HEAD)

unpatch() {
    for patch in "$root"/patches/*.patch; do
        if git -C "$core" apply --reverse --check "$patch" 2>/dev/null; then git -C "$core" apply --reverse "$patch"; fi
    done
}
select_version() {
    git -C "$core" checkout --quiet --detach "$1"
    git -C "$core" submodule update --init --recursive --depth 1
}
restore() {
    trap - ERR
    echo "Update failed: going back to $old" >&2
    unpatch
    select_version "$old"
    exit 1
}

git -C "$core" fetch --depth 1 origin "refs/tags/$tag:refs/tags/$tag"
unpatch
if ! git -C "$core" diff --quiet; then
    echo "The meshtastic folder has local changes besides our patches. Nothing was changed." >&2
    exit 1
fi
trap restore ERR
select_version "$tag"
for env in cardputer papermono; do "$root/tools/build.sh" "$env"; done
if [ -n "${SKIP_BRIDGE_TEST:-}" ]; then
    echo "Bridge test skipped."
else
    "$root/tools/build.sh" orchid-core-test
    "${PYTHON:-python3}" "$root/tools/tests/core_test.py" "$core/.pio/build/orchid-core-test/meshtasticd"
fi
echo "Now on $tag. Check it on a device, then commit the new meshtastic pointer."
