#!/bin/bash
# Cross-compiles the lifted game (generated/*), runtime, shims and PS5 platform as objects/libs for Prospero.
# The stock exe link is expected to fail; title.sh links.
source "$(dirname "$0")/common.sh"
install_crt
B=$OUT/cmake; mkdir -p "$B"
log "configure"
cmake -S /work -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS5=ON -DCMAKE_TOOLCHAIN_FILE="$PS5_SDK_DIR/toolchain/prospero.cmake" \
    > "$OUT/configure.log" 2>&1 || { tail -40 "$OUT/configure.log"; exit 1; }
log "build"
cmake --build "$B" -- -k 0 > "$OUT/build.log" 2>&1 || { grep -E 'error:|FAILED' "$OUT/build.log" | sort | uniq -c | sort -rn | head -40; echo "see $OUT/build.log (in the volume)"; exit 1; }
find "$B" -name '*.a' | sed "s|$B/||"
