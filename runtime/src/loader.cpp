// Maps the lifted modules into guest memory at their (generated) bases, checks each is
// the exact file the code came from, and wires every IAT slot: to a lifted module's
// export when the DLL is one of ours, else to a dispatchable thunk for its shim.
#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

#include "recomp/host.h"
#include "recomp/modules.h"
#include "recomp/sha256.h"
#include "recomp/startup_trace.h"

namespace rt {

uint32_t (*data_import_resolver)(const char*, const char*) = nullptr;

uint32_t thunk_for_import(uint32_t index) { return kThunkBase + index * 16; }

static std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}
static std::string stem(const std::string& n) {
    std::string s = lower(n);
    if (auto p = s.find_last_of("\\/"); p != std::string::npos) s = s.substr(p + 1);
    if (auto d = s.rfind('.'); d != std::string::npos) s = s.substr(0, d);
    return s;
}

Module* module_by_name(const std::string& file) {
    const std::string k = stem(file);
    for (int i = 0; i < g_module_count; ++i)
        if (stem(g_modules[i].file) == k) return &g_modules[i];
    return nullptr;
}
Module* module_by_base(uint32_t base) {
    for (int i = 0; i < g_module_count; ++i)
        if (g_modules[i].info->image_base == base) return &g_modules[i];
    return nullptr;
}

static bool map_module(Module& m, const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { error = "cannot open " + path; return false; }
    std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string sha = recomp::sha256_hex(file.data(), file.size());
    if (sha != m.info->sha256) { error = path + " does not match the recompiled build (sha256 " + sha + ")"; return false; }
    auto u16 = [&](size_t o) { uint16_t v; std::memcpy(&v, file.data() + o, 2); return v; };
    auto u32 = [&](size_t o) { uint32_t v; std::memcpy(&v, file.data() + o, 4); return v; };
    const uint32_t pe = u32(0x3C);
    const uint16_t nsec = u16(pe + 6), opt_size = u16(pe + 20);
    const size_t opt = pe + 24;
    const uint32_t base = u32(opt + 28), size = u32(opt + 56), hdr_size = u32(opt + 60);
    if (base != m.info->image_base || size != m.info->image_size) { error = path + ": unexpected image layout"; return false; }
    if (vm_alloc(base, size, true) != base) { error = path + ": image range is not available"; return false; }
    std::memcpy(host_ptr(base), file.data(), hdr_size);
    struct Sec { uint32_t rva, vsize; };
    std::vector<Sec> secs;
    for (uint16_t i = 0; i < nsec; ++i) {
        const size_t s = opt + opt_size + i * 40;
        const uint32_t vsize = u32(s + 8), rva = u32(s + 12), raw = u32(s + 16), ptr = u32(s + 20);
        const uint32_t n = std::min(raw, vsize ? vsize : raw);
        if (ptr && ptr + uint64_t(n) <= file.size()) std::memcpy  /* ptr 0 = uninitialised (Watcom .bss): stays zero */(host_ptr(base + rva), file.data() + ptr, n);
        secs.push_back({rva, std::max(vsize, raw)});
    }
    m.is_dll = (u16(pe + 22) & 0x2000) != 0;
    // Export table, read from the mapped image.
    const uint32_t exp_rva = u32(opt + 96), exp_size = u32(opt + 100);
    if (exp_size) {
        const uint32_t e = base + exp_rva;
        const uint32_t ord_base = rd32(e + 16), nfunc = rd32(e + 20), nnames = rd32(e + 24);
        const uint32_t af = base + rd32(e + 28), an = base + rd32(e + 32), ao = base + rd32(e + 36);
        for (uint32_t i = 0; i < nfunc; ++i) {
            const uint32_t f = rd32(af + 4 * i);
            if (f) m.exports_by_ord[ord_base + i] = base + f;
        }
        for (uint32_t i = 0; i < nnames; ++i) {
            const std::string nm = lower(host_str(base + rd32(an + 4 * i)));
            const uint32_t ord = ord_base + rd16(ao + 2 * i);
            if (m.exports_by_ord.count(ord)) m.exports_by_name[nm] = m.exports_by_ord[ord];
        }
    }
    m.loaded = true;
    log("mapped %s at 0x%08X (%u KB, %zu exports)", m.file, base, size >> 10, m.exports_by_ord.size());
    return true;
}

bool load_all(const std::string& pe_dir, std::string& error) {
    for (int i = 0; i < g_module_count; ++i)
        if (!map_module(g_modules[i], pe_dir + "/" + g_modules[i].file, error)) return false;
    uint32_t thunk_index = 0;
    for (int i = 0; i < g_module_count; ++i) {
        Module& m = g_modules[i];
        for (uint32_t k = 0; k < *m.nimp; ++k) {
            const RecompImport& imp = m.imps[k];
            if (Module* t = module_by_name(imp.dll); t && t != &m) {
                uint32_t target = 0;
                if (*imp.name) {
                    if (auto it = t->exports_by_name.find(lower(imp.name)); it != t->exports_by_name.end()) target = it->second;
                } else if (auto it = t->exports_by_ord.find(imp.ordinal); it != t->exports_by_ord.end()) target = it->second;
                if (target) { wr32(imp.iat, target); continue; }
                log("%s: import %s!%s not exported by the lifted module", m.file, imp.dll, imp.name);
            }
            if (data_import_resolver && *imp.name)
                if (uint32_t d = data_import_resolver(imp.dll, imp.name)) { wr32(imp.iat, d); continue; }
            const uint32_t thunk = kThunkBase + (thunk_index++) * 16;
            wr32(imp.iat, thunk);
            register_thunk(thunk, imp.fn);
        }
    }
    return true;
}

bool attach_module(X86* c, Module& m) {
    if (m.attached) return true;
    m.attached = true;
    if (!m.is_dll || !m.info->entry) return true;
    // DllMain(hinst, DLL_PROCESS_ATTACH, 0)
    return invoke(c, m.info->entry, {m.info->image_base, 1, 0}, true) != 0;
}

}  // namespace rt
