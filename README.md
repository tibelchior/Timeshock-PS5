# Pro Pinball: Timeshock! on PS5

Static recompilation of the Windows game (`WINBALL.EXE`, 1997) and its image decoder (`PICN1113.DLL`) to C on a small
Win32/DirectX layer. Based on the Fantastic Journey port. No game code or data is part of these sources.
To play: unpack the release zip into `/data/homebrew/` and add your game files to `PPSA99823/TS/`.

## Game files
Put these from your own [Windows CD](https://archive.org/download/propinballtimeshock_201908) in `game/TS/`: `DAT/PC/`, `DAT/GEN/`, `WINBALL.EXE`, `PICN1113.DLL` and a
`winst.cfg` containing `Eng`. The music is on the CD's audio tracks: add them as `game/TS/music/2.mp3` ... `33.mp3`.
The game runs without them, with no music. Only the exact executables the port was made from are accepted.

## Build
```sh
cmake -S tools/lifter-build -B build/host && cmake --build build/host --target recomp
tools/lift-all.sh game/TS
cmake -S . -B build/ts -G Ninja && cmake --build build/ts   # Mac test build; tools/host-run.sh <script> <secs>
./build.sh title && ./build.sh package                      # -> dist/PPSA99823
```
Copy `dist/PPSA99823` to `/data/homebrew/PPSA99823` on the console. The log is `data/ts.log`.

Controls: `tools/CONTROLS.txt`. `art/icon.png` and `art/wallpaper.png` replace the placeholder artwork.

## What differs from Fantastic Journey
- 8-bit and 16-bit screen modes; a flipping mode counts only when its surfaces report video memory.
- `shims/ts_hooks.cpp`: the game is told to test the screen modes at start (its built-in settings hold none that flip).
- Defaults are raised to 1600x1200, high colour and full detail. A saved `data/install/wgame.cfg` takes priority.
- Initials keyboard and immediate high-score saving: `shims/osk.cpp`, `config/hooks_ts.txt`.

## State (2026-12-30)
Version 1.0.0 runs well on a PS5. Not specifically confirmed there: the initials keyboard with score saving, and sound by
ear. Music needs the CD's audio tracks; the image the port was made from had none, so music has not been tried.

## Licence
`LICENSE` (MIT) covers only what was written for these ports. Part of the code comes from a repository with no licence:
read `LICENSING.md` before redistributing. Third-party notices are in `NOTICE.md`.
