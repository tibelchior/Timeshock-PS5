# Notices

## Performance panel (outrun2-decomp)

The performance panel (L3+R3), in `ps5/glue/perf_panel.h`, takes its look and its 10-second history from the performance overlay of
[r4dius/outrun2-decomp](https://github.com/r4dius/outrun2-decomp) (commit 260995b) by r4dius and contributors. Its
README releases it under the MIT License and asks that reuse keeps a reference to the project and its contributors.
The `LICENSE` file that README mentions was not in the repository at that commit, so the standard MIT text follows.

Copyright (c) r4dius and contributors (outrun2-decomp)

> Permission is hereby granted, free of charge, to any person obtaining a copy of this
> software and associated documentation files (the "Software"), to deal in the Software
> without restriction, including without limitation the rights to use, copy, modify,
> merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
> permit persons to whom the Software is furnished to do so, subject to the following
> conditions:
>
> The above copyright notice and this permission notice shall be included in all copies
> or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
> INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
> PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
> HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
> CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE
> OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Third-party files in this repository

- `third_party/minimp3` - [minimp3](https://github.com/lieff/minimp3), CC0 (`third_party/minimp3/LICENSE`).
- `third_party/stb/stb_truetype.h` - [stb](https://github.com/nothings/stb), public domain or MIT (text at the end of the file).
- `third_party/fonts` - Liberation Sans Bold, SIL Open Font License 1.1 (`third_party/fonts/LICENSE-Liberation-OFL`).

## Fetched at build time

- [Zydis](https://github.com/zyantific/zydis) (MIT) decodes x86 in the recompiler.
- [mihawk-99/PS5_Vulkan](https://github.com/mihawk-99/PS5_Vulkan) provides the PS5 title link and signing and RADV (commit in `tools/pins.env`).
