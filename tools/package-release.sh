#!/bin/bash
# Packs the built title into dist/Timeshock-PS5-v<version>.zip: the title only, with none of the game's files.
#   tools/package-release.sh 1.0.0
# Run ./build.sh title first. Needs Docker: licence texts are copied from the build volume (BUILD_VOLUME).
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
source "$HERE/tools/pins.env"
VERSION=${1:?usage: tools/package-release.sh <version>}
SRC=$HERE/dist/$TITLE_ID
[ -f "$SRC/eboot.bin" ] || { echo "error: no title: run ./build.sh title first" >&2; exit 1; }
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
T=$STAGE/$TITLE_ID
L=$T/licenses
mkdir -p "$T/TS" "$T/data" "$L"
cp "$SRC/eboot.bin" "$T/"
cp -R "$SRC/sce_sys" "$SRC/sce_module" "$T/"
cp "$HERE/tools/CONTROLS.txt" "$T/"
cp "$HERE/LICENSING.md" "$HERE/NOTICE.md" "$L/"
cp "$HERE/LICENSE" "$L/MIT.txt"
cp "$HERE/third_party/fonts/LICENSE-Liberation-OFL" "$L/LiberationSans-OFL.txt"
cp "$HERE/third_party/minimp3/LICENSE" "$L/minimp3-CC0.txt"
cat > "$T/TS/PUT_THE_GAME_FILES_HERE.txt" <<'TXT'
Copy from your own Pro Pinball: Timeshock! Windows CD (English) into this folder:

  DAT/PC, DAT/GEN    from the CD
  WINBALL.EXE        from the CD
  PICN1113.DLL       from the CD
  winst.cfg          a text file containing: Eng
  music/2.mp3 ...    optional: the CD's audio tracks, one MP3 per track number

The first start prepares what it needs in data/. If it closes at once, read data/ts.log.
TXT
docker run --rm -v "${BUILD_VOLUME:-gt4ps5-build-data}":/build:ro -v "$L":/out "${BUILD_IMAGE:-gt4ps5-build}" sh -c 'set -e
    cp /build/PS5_Vulkan/.deps/work/radv-src/licenses/MIT /out/Mesa-MIT.txt
    cp /build/PS5_Vulkan/.deps/work/radv-src/docs/license.rst /out/Mesa-license.rst
    cp /build/PS5_PayloadSDK/LICENSE /out/PS5_PayloadSDK-GPL-3.0.txt'
find "$STAGE" -name .DS_Store -delete
# nothing of the game's files or from a run may ship
bad=$(cd "$T" && find . -type f \( -iname '*.exe' -o -iname '*.dll' -o -iname '*.cfg' -o -iname '*.bit' -o -iname '*.log' \
    -o -path './data/*' -o -path './pe/*' \))
[ -z "$bad" ] || { echo "error: files that must not ship:" >&2; echo "$bad" >&2; exit 1; }
OUT=$HERE/dist/Timeshock-PS5-v$VERSION.zip
rm -f "$OUT"
(cd "$STAGE" && zip -qr "$OUT" "$TITLE_ID")
echo "wrote $OUT ($(du -h "$OUT" | cut -f1))"
unzip -l "$OUT" | tail -n +4
