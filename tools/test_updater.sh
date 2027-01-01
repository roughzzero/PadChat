#!/usr/bin/env bash
# Tests the updater on a PC. Needs clang++-18, libcurl and minizip development files, and a free port 9021.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
python3 "$root/tools/test/run.py" "$root" "$out"
echo "-- the update check"
for pre in "" -DUPDATE_PRERELEASE; do
	cc -std=gnu11 $pre -I"$root/src" "$root/tools/test/check.c" -lpthread -o "$out/check" && "$out/check"
done
