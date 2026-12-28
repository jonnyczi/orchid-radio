#!/usr/bin/env bash
# Builds the small-screen interface as a computer program. Needs g++ and a finished `tools/build.sh cardputer`,
# which downloads M5GFX. Usage: tools/lcd_sim/build.sh <output folder>
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
gfx=${M5GFX:-$root/meshtastic/.pio/libdeps/cardputer/M5GFX/src}
out=${1:?output folder}
mkdir -p "$out/gfx" "$out/ui"
flags=(-DLGFX_LINUX_FB -ffunction-sections -fdata-sections)
if [ ! -f "$out/libgfx.a" ]; then
    {
        find "$gfx/lgfx" -name '*.cpp' -not -path '*/platforms/esp*' -not -path '*/platforms/sdl/*' -not -path '*/picture_frame/*'
        find "$gfx/lgfx" -name '*.c' -not -name 'lgfx_efont_*'
        echo "$gfx/lgfx/Fonts/efont/lgfx_efont_tw.c"
    } | xargs -P 8 -I{} sh -c 'o=$(echo "$1" | md5sum | cut -c1-12).o; case "$1" in *.c) cc=gcc;; *) cc="g++ -std=c++17";; esac
        $cc -O1 -w -I"$2" '"${flags[*]}"' -c "$1" -o "$3/gfx/$o"' _ {} "$gfx" "$out"
    ar rcs "$out/libgfx.a" "$out"/gfx/*.o
fi
pids=()
for f in "$root"/src/lcd/*.cpp "$root"/src/ime/*.cpp "$root/src/bridge/settings_files.cpp" "$root/tools/lcd_sim/sim.cpp"; do
    g++ -std=gnu++17 -g -O1 -fsanitize=address,undefined -Wall -Wextra -Wno-unused-parameter "${flags[@]}" \
        -DZHUYIN_BIN="\"$root/src/ime/zhuyin.bin\"" -I"$root/src" -isystem "$gfx" -c "$f" -o "$out/ui/$(basename "$f" .cpp).o" & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p"; done
g++ -fsanitize=address,undefined "$out"/ui/*.o "$out/libgfx.a" -lpthread -Wl,--gc-sections -o "$out/sim"
