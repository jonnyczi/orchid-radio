#!/usr/bin/env bash
# Names the finished builds the way they are published.
# Usage: tools/package.sh <cardputer|papermono> <label, such as v0.1.0> [output folder]
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
env=$1 label=$2 out=${3:-$root/dist}
build=${BUILD_DIR:-$root/meshtastic/.pio/build/$env}
mkdir -p "$out"
case $env in
    cardputer)
        name=orchid-radio-cardputer-adv-$label
        full=("$build"/firmware-cardputer-*.factory.bin)
        [ -f "${full[0]}" ] || { echo "Build it first: tools/build.sh cardputer" >&2; exit 1; }
        cp "${full[0]}" "$out/$name-usb.bin"
        cp "${full[0]}" "$out/$name-launcher.bin" ;; # with the partition table, see make_factory_bin.py
    papermono)
        name=orchid-radio-papermono-UNTESTED-$label
        work=$(mktemp -d)
        trap 'rm -rf -- "$work"' EXIT
        python3 "$root/tools/make_factory_bin.py" --build-dir "$build" -o "$work/full.bin"
        cp "$work/full.bin" "$out/$name-usb.bin"
        cp "$work/orchid-radio-papermono.launcher.bin" "$out/$name-launcher.bin" ;;
    *) echo "Unknown device: $env" >&2; exit 1 ;;
esac
ls -l "$out/$name"-*.bin
