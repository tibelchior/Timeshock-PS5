#include "vfs.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "recomp/host.h"

namespace vfs {

namespace {

std::mutex g_mu;
std::string g_data;
std::string g_saves;
constexpr const char* kSaveRelative = "/C/save";
std::string g_cwd = kInstallDir;
std::unordered_map<std::string, std::vector<std::string>> g_dirs;  // host dir -> entries
std::unordered_map<std::string, std::string> g_overrides;          // lower-case "dir/file" -> host file

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return std::tolower(ch); });
    return s;
}

bool iequals(const std::string& a, const std::string& b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

std::vector<std::string> split(const std::string& p) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : p) {
        if (ch == '\\' || ch == '/') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

const std::vector<std::string>& listing(const std::string& dir) {
    auto it = g_dirs.find(dir);
    if (it != g_dirs.end()) return it->second;
    std::vector<std::string> names;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) names.emplace_back(e->d_name);
        closedir(d);
    }
    return g_dirs[dir] = std::move(names);
}

std::string default_data_dir() {
    if (const char* e = std::getenv("DIRT3_DATA_DIR")) return e;
    if (const char* h = std::getenv("HOME")) return std::string(h) + "/Library/Application Support/Dirt3Recomp";
    return "./dirt3_data";
}

bool file_exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }
void mkdirs_host(const std::string& dir) {
    for (size_t i = 1; i <= dir.size(); ++i)
        if (i == dir.size() || dir[i] == '/') ::mkdir(dir.substr(0, i).c_str(), 0755);
}
std::string overlay_root() {
    if (g_data.empty()) g_data = default_data_dir();
    return g_data + "/install";
}
// The overlay path of a host path inside the game folder ("" otherwise). Caller holds g_mu.
std::string overlay_of_locked(const std::string& host) {
    const std::string gd = rt::game_dir();
    if (gd.empty() || host.size() <= gd.size() || host.compare(0, gd.size(), gd) != 0 || host[gd.size()] != '/') return "";
    return overlay_root() + lower(host.substr(gd.size()));
}

}  // namespace

void set_data_dir(const std::string& d) {
    std::lock_guard lk(g_mu);
    g_data = d;
}

std::string data_dir() {
    std::lock_guard lk(g_mu);
    if (g_data.empty()) g_data = default_data_dir();
    return g_data;
}

void set_save_dir(const std::string& d) {
    std::lock_guard lk(g_mu);
    g_saves = d;
    while (g_saves.size() > 1 && g_saves.back() == '/') g_saves.pop_back();
    g_dirs.clear();
}

std::string save_dir() {
    std::lock_guard lk(g_mu);
    if (!g_saves.empty()) return g_saves;
    if (g_data.empty()) g_data = default_data_dir();
    return g_data + kSaveRelative;
}

bool is_data_path(const std::string& host) {
    const auto inside = [&](const std::string& root) {
        return host == root || (host.size() > root.size() &&
               host.compare(0, root.size(), root) == 0 && host[root.size()] == '/');
    };
    return inside(data_dir()) || inside(save_dir());
}

std::string full_path(const std::string& in) {
    std::string p = in;
    if (p.rfind("\\\\?\\", 0) == 0) p = p.substr(4);
    std::string base;
    std::string rest;
    if (p.size() >= 2 && p[1] == ':') {
        base = std::string(1, char(std::toupper(static_cast<unsigned char>(p[0])))) + ":";
        rest = p.substr(2);
        if (rest.empty() || (rest[0] != '\\' && rest[0] != '/')) rest = cwd().substr(2) + "\\" + rest;  // drive-relative
    } else if (!p.empty() && (p[0] == '\\' || p[0] == '/')) {
        base = cwd().substr(0, 2);
        rest = p;
    } else {
        base = cwd().substr(0, 2);
        rest = cwd().substr(2) + "\\" + p;
    }
    std::vector<std::string> parts;
    for (const std::string& s : split(rest)) {
        if (s == ".") continue;
        if (s == "..") {
            if (!parts.empty()) parts.pop_back();
            continue;
        }
        parts.push_back(s);
    }
    std::string out = base;
    for (const std::string& s : parts) out += "\\" + s;
    if (parts.empty()) out += "\\";
    return out;
}

std::string host_path(const std::string& win) {
    const std::string full = full_path(win);
    std::vector<std::string> parts = split(full.substr(2));
    std::string root;
    const std::vector<std::string> install = split(std::string(kInstallDir).substr(2));
    size_t skip = 0;
    if (full[0] == 'C' && parts.size() >= install.size() &&
        std::equal(install.begin(), install.end(), parts.begin(), iequals)) {
        root = rt::game_dir();
        skip = install.size();
    } else if (full[0] == 'X') {
        // the CD: X: is the game folder (GetDriveTypeA reports X: as a CD drive with the disc label)
        root = rt::game_dir();
        skip = 0;
    } else {
        root = data_dir() + "/" + full.substr(0, 1);
        std::string save_root;
        { std::lock_guard lk(g_mu); save_root = g_saves; }
        const auto save_parts = split(std::string(kSaveRelative).substr(3));
        if (!save_root.empty() && full[0] == 'C' && parts.size() >= save_parts.size() &&
            std::equal(save_parts.begin(), save_parts.end(), parts.begin(), iequals)) {
            root = save_root;
            skip = save_parts.size();
        }
    }
    std::lock_guard lk(g_mu);
    if (root == rt::game_dir() && !g_overrides.empty()) {
        std::string rel;
        for (size_t i = skip; i < parts.size(); ++i) rel += (rel.empty() ? "" : "/") + lower(parts[i]);
        if (auto it = g_overrides.find(rel); it != g_overrides.end()) return it->second;
    }
    if (root == rt::game_dir()) {
        std::string rel;
        for (size_t i = skip; i < parts.size(); ++i) rel += "/" + lower(parts[i]);
        const std::string ov = overlay_root() + rel;
        if (!rel.empty() && file_exists(ov)) return ov;
    }
    std::string cur = root;
    bool exists = true;
    for (size_t i = skip; i < parts.size(); ++i) {
        std::string name = parts[i];
        if (exists) {
            const auto& entries = listing(cur);
            auto it = std::find(entries.begin(), entries.end(), name);
            if (it == entries.end())
                it = std::find_if(entries.begin(), entries.end(), [&](const std::string& e) { return iequals(e, name); });
            if (it != entries.end()) name = *it;
            else exists = false;
        }
        cur += "/" + name;
    }
    return cur;
}

std::string writable_path(const std::string& win) {
    const std::string host = host_path(win);
    std::string ov;
    { std::lock_guard lk(g_mu); ov = overlay_of_locked(host); }
    if (ov.empty()) return host;  // already outside the game folder (or already the overlay copy)
    const size_t sl = ov.rfind('/');
    mkdirs_host(ov.substr(0, sl));
    struct stat st;
    if (!file_exists(ov) && stat(host.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        if (FILE* in = std::fopen(host.c_str(), "rb")) {
            if (FILE* out = std::fopen(ov.c_str(), "wb")) {
                char buf[65536];
                for (size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;) std::fwrite(buf, 1, n, out);
                std::fclose(out);
            }
            std::fclose(in);
        }
    }
    std::lock_guard lk(g_mu);
    g_dirs.erase(ov.substr(0, sl));
    return ov;
}

std::vector<std::string> list_dir(const std::string& host_dir) {
    std::vector<std::string> names;
    if (DIR* d = opendir(host_dir.c_str())) {
        while (dirent* e = readdir(d)) names.emplace_back(e->d_name);
        closedir(d);
    }
    std::string ov;
    { std::lock_guard lk(g_mu); ov = overlay_of_locked(host_dir); }
    if (!ov.empty())
        if (DIR* d = opendir(ov.c_str())) {
            while (dirent* e = readdir(d)) {
                const std::string n = e->d_name;
                if (std::none_of(names.begin(), names.end(), [&](const std::string& x) { return iequals(x, n); })) names.push_back(n);
            }
            closedir(d);
        }
    return names;
}

std::string entry_path(const std::string& host_dir, const std::string& name) {
    std::string ov;
    { std::lock_guard lk(g_mu); ov = overlay_of_locked(host_dir); }
    if (!ov.empty() && file_exists(ov + "/" + lower(name))) return ov + "/" + lower(name);
    return host_dir + "/" + name;
}

void set_override(const std::string& install_relative, const std::string& host_file) {
    std::lock_guard lk(g_mu);
    g_overrides[lower(install_relative)] = host_file;
}

void invalidate(const std::string& host_dir) {
    std::lock_guard lk(g_mu);
    g_dirs.erase(host_dir);
}

std::string cwd() {
    std::lock_guard lk(g_mu);
    return g_cwd;
}

bool set_cwd(const std::string& win) {
    const std::string f = full_path(win);
    struct stat st;
    if (stat(host_path(f).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    std::lock_guard lk(g_mu);
    g_cwd = f;
    if (g_cwd.size() > 3 && g_cwd.back() == '\\') g_cwd.pop_back();
    return true;
}

}  // namespace vfs
