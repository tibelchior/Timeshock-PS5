#!/bin/bash
# Headless host run with a scripted keyboard, keeping chosen frames.
# usage: tools/host-run.sh <input script> <seconds> [dump times, e.g. 55,61]
# Script lines: "<ms> key|hold|release <virtual key>". Log: work/run.log, frames: work/frames/*.bmp
set -u
cd "$(dirname "$0")/.."
mkdir -p work/frames data
script=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
SDL_VIDEO_DRIVER=dummy TS_DATA_DIR=$PWD/data TS_HEADLESS=1 TS_INPUT_SCRIPT=$script I76_DUMP_FRAMES=$PWD/work/frames \
    I76_DUMP_EVERY=100000000 TS_DUMP_AT=${3:-} perl -e 'alarm shift; exec @ARGV' "$2" build/ts/ts game/TS generated/pe > work/run.log 2>&1
grep -E 'CRASH|FATAL|missing|MessageBox' work/run.log | head
