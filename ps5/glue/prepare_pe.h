// Makes the two program images the recompiled code maps, from the player's own game folder: WINBALL.EXE as it is, and the
// image decoder PICN1113.DLL rebased to 0x10000000 under the name the game imports (what tools/rebase.py does at build time).
// Only the exact files the code was translated from are accepted. Returns an empty string, or what is wrong.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "recomp/sha256.h"

inline bool pe_read(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    uint8_t buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return true;
}

inline bool pe_write(const std::string& path, const std::vector<uint8_t>& data) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    return std::fclose(f) == 0 && ok;
}

// PE32 base relocation; the input is one of the two hash-checked files, so its offsets are trusted.
inline void pe_rebase(std::vector<uint8_t>& d, uint32_t base) {
    auto u16 = [&](size_t o) { uint16_t v; std::memcpy(&v, &d[o], 2); return v; };
    auto u32 = [&](size_t o) { uint32_t v; std::memcpy(&v, &d[o], 4); return v; };
    auto put = [&](size_t o, uint32_t v) { std::memcpy(&d[o], &v, 4); };
    const size_t pe = u32(0x3c), opt = pe + 24, secs = opt + u16(pe + 20);
    const unsigned count = u16(pe + 6);
    const uint32_t delta = base - u32(opt + 28), rva = u32(opt + 96 + 40), size = u32(opt + 100 + 40);
    auto offset = [&](uint32_t r) -> size_t {
        for (unsigned i = 0; i < count; ++i) {
            const size_t s = secs + 40 * i;
            const uint32_t vsize = u32(s + 8), va = u32(s + 12), rsize = u32(s + 16), raw = u32(s + 20);
            if (va <= r && r < va + (vsize > rsize ? vsize : rsize)) return raw + (r - va);
        }
        return 0;
    };
    for (size_t o = offset(rva), end = o + size; size && o < end;) {
        const uint32_t page = u32(o), block = u32(o + 4);
        if (block < 8) break;
        for (uint32_t i = 0; i < (block - 8) / 2; ++i) {
            const uint16_t e = u16(o + 8 + 2 * i);
            if (e >> 12 == 3) { const size_t at = offset(page + (e & 0xfff)); put(at, u32(at) + delta); }
        }
        o += block;
    }
    put(opt + 28, base);
}

inline std::string prepare_pe(const std::string& game, const std::string& out) {
    struct File { const char* in; const char* out; const char* sha; uint32_t base; };
    const File files[] = {
        {"WINBALL.EXE", "WINBALL.EXE", "2fe649e6acb0298e5171d06593522a48ba562594013fd0704a7c577913a42b9b", 0},
        {"PICN1113.DLL", "PICN13.DLL", "af975d9d3443ad43aaeb3cd13601f054429e49299bb10d4f431b59882640b755", 0x10000000},
    };
    for (const File& f : files) {
        std::vector<uint8_t> data;
        if (!pe_read(game + "/" + f.in, data)) return std::string(f.in) + " is missing from the game folder";
        if (recomp::sha256_hex(data.data(), data.size()) != f.sha) return std::string(f.in) + " is not the version this port was made for";
        if (f.base) pe_rebase(data, f.base);
        if (!pe_write(out + "/" + f.out, data)) return std::string("cannot write ") + out + "/" + f.out;
    }
    return {};
}
