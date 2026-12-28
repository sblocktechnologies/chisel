#!/bin/sh
# render.sh: recorded output (tests/data/*.bin) must draw without crashing. The
# pictures land in build/render/: look at them after a change to the drawing.
mkdir -p build/render
for f in tests/data/*.bin; do
    png=build/render/$(basename "$f" .bin).png
    rm -f "$png"
    "${CHISEL:-./bin/chisel}" render build/surface.dylib "$f" "$png" 100 30 || exit 1
    [ "$(wc -c < "$png")" -gt 5000 ] || { echo "$png is nearly empty"; exit 1; }
done
