#!/usr/bin/env bash
# All groups of core_test.py at once, each in a network of its own so that they do not hear each other.
# Usage: tools/tests/core_test.sh <meshtasticd> [group...]   (PYTHON: one that has the meshtastic package)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
binary=$(realpath "$1")
shift
[ $# -gt 0 ] || set -- messages nodes remote app
logs=$(mktemp -d)
pids=()
for group in "$@"; do
    timeout 600 unshare -Urn sh -c 'ip link set lo up; ip link set lo multicast on; ip route add 224.0.0.0/4 dev lo
        exec "$@"' _ "${PYTHON:-python3}" "$here/core_test.py" "$binary" "$group" > "$logs/$group" 2>&1 & pids+=($!)
done
failed=0
for group in "$@"; do
    wait "${pids[0]}" || failed=1
    pids=("${pids[@]:1}")
    echo "== $group"
    grep -E '^(PASS|FAIL)|passed$' "$logs/$group" || tail -30 "$logs/$group"
done
rm -rf -- "$logs"
exit $failed
