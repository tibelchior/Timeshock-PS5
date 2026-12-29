// Registry: an in-memory tree (persisted to <data>/registry.txt) with a few seeded values.
#include <fstream>
#include <map>
#include <mutex>
#include "shim.h"
#include "vfs.h"
using namespace shim;

namespace {
struct Value { uint32_t type = 1; std::string data; };
std::mutex g_mu;
std::map<std::string, std::map<std::string, Value>> g_keys;  // lower-case path -> values
std::map<uint32_t, std::string> g_handles;
uint32_t g_next = 0x80001000;
bool g_loaded = false;

std::string lower(std::string s) { for (auto& c : s) c = char(std::tolower((unsigned char)c)); return s; }
std::string root_name(uint32_t h) {
    switch (h) { case 0x80000000: return "hkcr"; case 0x80000001: return "hkcu"; case 0x80000002: return "hklm"; case 0x80000003: return "hku"; }
    auto it = g_handles.find(h); return it == g_handles.end() ? "" : it->second;
}
void load() {
    if (g_loaded) return;
    g_loaded = true;
    // Seeds: the GOG install registers its folder here.
    for (const char* k : {"hklm\\software\\activision\\interstate '76", "hklm\\software\\activision\\interstate 76",
                          "hklm\\software\\gog.com\\games\\1207661003"}) {
        g_keys[k]["path"] = {1, "C:\\TS"};
        g_keys[k]["installpath"] = {1, "C:\\TS"};
    }
    std::ifstream in(vfs::data_dir() + "/registry.txt");
    std::string line;
    while (std::getline(in, line)) {  // key\tname\ttype\tdata
        const size_t a = line.find('\t'), b = line.find('\t', a + 1), d = line.find('\t', b + 1);
        if (d == std::string::npos) continue;
        g_keys[line.substr(0, a)][line.substr(a + 1, b - a - 1)] = {uint32_t(std::stoul(line.substr(b + 1, d - b - 1))), line.substr(d + 1)};
    }
}
void save() {
    std::ofstream out(vfs::data_dir() + "/registry.txt");
    for (auto& [k, vals] : g_keys)
        for (auto& [n, v] : vals) out << k << '\t' << n << '\t' << v.type << '\t' << v.data << '\n';
}
uint32_t open(uint32_t parent, const char* sub, uint32_t out, bool create) {
    std::lock_guard lk(g_mu);
    load();
    std::string p = root_name(parent);
    if (p.empty()) return 6;
    if (sub && *sub) { p += "\\" + lower(sub); }
    for (auto& ch : p) if (ch == '/') ch = '\\';
    const bool exists = g_keys.count(p) || [&] { for (auto& [k, v] : g_keys) if (k.rfind(p + "\\", 0) == 0) return true; return false; }();
    rt::log("registry %s %s -> %s", create ? "create" : "open", p.c_str(), exists || create ? "ok" : "missing");
    if (!exists && !create) return 2;
    if (create) g_keys[p];
    const uint32_t h = g_next++;
    g_handles[h] = p;
    wr32(out, h);
    return 0;
}
}  // namespace

STDCALL(advapi32, RegOpenKeyExA, 5) { return open(a[0], a.str(1), a[4], false); }
STDCALL(advapi32, RegCreateKeyExA, 9) { const uint32_t r = open(a[0], a.str(1), a[7], true); if (!r && a[8]) wr32(a[8], 2); return r; }
STDCALL(advapi32, RegCloseKey, 1) { std::lock_guard lk(g_mu); g_handles.erase(a[0]); return 0; }
STDCALL(advapi32, RegQueryValueExA, 6) {
    std::lock_guard lk(g_mu);
    load();
    auto k = g_keys.find(root_name(a[0]));
    const std::string n = lower(a.str(1) ? a.str(1) : "");
    if (k == g_keys.end() || !k->second.count(n)) { rt::log("registry query %s\\%s -> missing", root_name(a[0]).c_str(), n.c_str()); return 2; }
    const Value& v = k->second[n];
    const uint32_t need = uint32_t(v.data.size()) + (v.type == 1 ? 1 : 0);
    if (a[3]) wr32(a[3], v.type);
    if (a[4]) {
        if (a[5]) {
            if (rd32(a[5]) < need) { wr32(a[5], need); return 234; }
            std::memcpy(rt::host_ptr(a[4]), v.data.data(), v.data.size());
            if (v.type == 1) wr8(a[4] + uint32_t(v.data.size()), 0);
        }
    }
    if (a[5]) wr32(a[5], need);
    return 0;
}
STDCALL(advapi32, RegSetValueExA, 6) {
    std::lock_guard lk(g_mu);
    load();
    const uint32_t type = a[3], len = a[5];
    std::string d((const char*)rt::host_ptr(a[4]), len);
    if (type == 1 && !d.empty() && d.back() == 0) d.pop_back();
    g_keys[root_name(a[0])][lower(a.str(1) ? a.str(1) : "")] = {type, d};
    save();
    return 0;
}
