#!/bin/bash
# Builds Pro Pinball: Timeshock! for the PS5 from the lifted C in generated/ (tools/lift-all.sh) and your own game files (the game folder with WINBALL.EXE).
#   ./build.sh compile   cross-compile objects (needs the shared PS5 toolchain volume from the other ports)
#   ./build.sh title     compile + link + sign into dist/<TITLE_ID>
#   ./build.sh package   copy the game folder (GAME_DIR) and the PE images into dist/<TITLE_ID>
# Options: BUILD_VOLUME=<name> (default gt4ps5-build-data), GAME_DIR=<folder with WINBALL.EXE, default game/TS>
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
source "$HERE/tools/pins.env"
STEP=${1:-title}
IMAGE=${BUILD_IMAGE:-gt4ps5-build} VOLUME=${BUILD_VOLUME:-gt4ps5-build-data} NAME=tsps5
die() { echo "error: $*" >&2; exit 1; }
docker info > /dev/null 2>&1 || die "Docker is not running."
docker image inspect "$IMAGE" > /dev/null 2>&1 || docker build -q -t "$IMAGE" "$HERE/docker" > /dev/null
docker rm -f "$NAME" > /dev/null 2>&1 || true
mkdir -p "$HERE/dist"
docker run -d --name "$NAME" -v "$VOLUME":/build -v "$HERE":/work "$IMAGE" sleep infinity > /dev/null
trap 'docker rm -f "$NAME" > /dev/null 2>&1 || true' EXIT
run() { docker exec -e VOL=/build "$NAME" bash "/work/tools/container/$1.sh"; }
case $STEP in
    compile) run compile ;;
    title) run compile || true; run title ;;
    package)
        OUT=$HERE/dist/$TITLE_ID; GAME=${GAME_DIR:-$HERE/game/TS}
        [ -f "$OUT/eboot.bin" ] || die "no title yet: run ./build.sh title first"
        [ -f "$GAME/WINBALL.EXE" ] || die "no $GAME/WINBALL.EXE (set GAME_DIR)"
        mkdir -p "$OUT/TS" "$OUT/pe" "$OUT/data"
        rsync -a --exclude '.DS_Store' "$GAME/" "$OUT/TS/"
        cp "$HERE/generated/pe/"* "$OUT/pe/"
        echo "Done: $OUT  ->  copy to /data/homebrew/$TITLE_ID on the console"
        du -sh "$OUT" ;;
    *) die "unknown step '$STEP'" ;;
esac
