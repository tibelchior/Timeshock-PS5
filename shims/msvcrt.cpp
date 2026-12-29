// msvcrt.dll for the 1997-era game binaries (cdecl, 32-bit guest pointers).
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <vector>
#include <mutex>

#include "guest_printf.h"
#include "shim.h"
#include "vfs.h"

using namespace shim;

namespace {

std::mutex g_mu;
uint32_t g_iob = 0, g_pctype_tab = 0, g_pctype_var = 0, g_mbctype = 0, g_mbcur = 0, g_acmdln = 0, g_fdiv = 0,
         g_errno = 0, g_fmode = 0, g_commode = 0;
std::map<uint32_t, FILE*> g_files;  // guest FILE* -> host FILE*
std::map<std::string, uint32_t> g_data;

std::string lower(std::string s) { for (auto& c : s) c = char(std::tolower((unsigned char)c)); return s; }

uint32_t alloc_zero(uint32_t n) { return rt::heap_alloc(n, true); }

uint32_t data_resolver(const char* dll, const char* name) {
    if (lower(dll) != "msvcrt.dll") return 0;
    static const std::map<std::string, uint32_t*> vars = {
        {"_iob", &g_iob}, {"_pctype", &g_pctype_var}, {"_mbctype", &g_mbctype}, {"__mb_cur_max", &g_mbcur},
        {"_acmdln", &g_acmdln}, {"_adjust_fdiv", &g_fdiv}};
    auto it = vars.find(name);
    if (it == vars.end()) return 0;
    if (!*it->second) {
        if (!strcmp(name, "_iob")) {
            g_iob = alloc_zero(96);
            g_files[g_iob] = stdin; g_files[g_iob + 32] = stdout; g_files[g_iob + 64] = stderr;
        } else if (!strcmp(name, "_pctype")) {
            g_pctype_tab = alloc_zero(257 * 2 + 4);
            for (int i = 0; i < 256; ++i) {
                uint16_t f = 0;
                if (isupper(i)) f |= 1; if (islower(i)) f |= 2; if (isdigit(i)) f |= 4; if (isspace(i)) f |= 8;
                if (ispunct(i)) f |= 0x10; if (iscntrl(i)) f |= 0x20; if (i == ' ') f |= 0x40; if (isxdigit(i)) f |= 0x80;
                if (isalpha(i)) f |= 0x100;
                wr16(g_pctype_tab + 2 + 2 * i, f);
            }
            g_pctype_var = alloc_zero(4);
            wr32(g_pctype_var, g_pctype_tab + 2);  // _pctype is a pointer to a table indexed from -1
            return g_pctype_var;
        } else if (!strcmp(name, "_mbctype")) {
            g_mbctype = alloc_zero(257 + 3);
        } else if (!strcmp(name, "__mb_cur_max")) {
            g_mbcur = alloc_zero(4); wr32(g_mbcur, 1);
        } else if (!strcmp(name, "_acmdln")) {
            g_acmdln = alloc_zero(4); wr32(g_acmdln, rt::guest_strdup(shim::command_line().c_str()));
        } else {
            g_fdiv = alloc_zero(4);
        }
    }
    return *it->second;
}
struct Init { Init() { rt::data_import_resolver = data_resolver; } } g_init;

FILE* host_file(uint32_t f) {
    std::lock_guard lk(g_mu);
    auto it = g_files.find(f);
    return it == g_files.end() ? nullptr : it->second;
}
uint32_t new_file(FILE* h) {
    const uint32_t g = alloc_zero(32);
    std::lock_guard lk(g_mu);
    g_files[g] = h;
    return g;
}
std::string hostpath(const char* p) { return vfs::host_path(vfs::full_path(p)); }

void ret_double(X86* c, double v) { fpush(c, v); }

}  // namespace

// ---- startup ----
CDECL(msvcrt, __set_app_type) { return 0; }
CDECL(msvcrt, __p__fmode) { if (!g_fmode) g_fmode = alloc_zero(4); return g_fmode; }
CDECL(msvcrt, __p__commode) { if (!g_commode) g_commode = alloc_zero(4); return g_commode; }
CDECL(msvcrt, _controlfp) { return 0x9001F; }
CDECL(msvcrt, __setusermatherr) { return 0; }
CDECL(msvcrt, _XcptFilter) { return 1; }
CDECL(msvcrt, _except_handler3) { return 1; }  // ExceptionContinueSearch (TODO: real scope-table walk)
CDECL(msvcrt, __CxxFrameHandler) { return 1; }
CDECL(msvcrt, _initterm) {
    for (uint32_t p = a[0]; p < a[1]; p += 4)
        if (uint32_t fn = rd32(p)) rt::invoke(c, fn, {}, false);
    return 0;
}
CDECL(msvcrt, __getmainargs) {
    const uint32_t argv = alloc_zero(16), envp = alloc_zero(8);
    wr32(argv, rt::guest_strdup("C:\\TS\\WINBALL.EXE"));
    wr32(a[0], 1); wr32(a[1], argv); wr32(a[2], envp);
    return 0;
}
CDECL(msvcrt, _errno) { if (!g_errno) g_errno = alloc_zero(4); return g_errno; }
CDECL(msvcrt, exit) { std::fflush(nullptr); rt::log("exit(%d)", int(a[0])); TS_QUIT(int(a[0])); }
CDECL(msvcrt, _exit) { std::fflush(nullptr); rt::log("_exit(%d)", int(a[0])); TS_QUIT(int(a[0])); }
CDECL(msvcrt, abort) { rt::fatal("abort() called from %08X", rd32(c->esp)); }
CDECL(msvcrt, _assert) { rt::fatal("assert failed: %s (%s:%u)", a.str(0), a.str(1), a[2]); }

// ---- memory ----
CDECL(msvcrt, malloc) { return rt::heap_alloc(a[0]); }
CDECL(msvcrt, calloc) { return rt::heap_alloc(a[0] * a[1], true); }
CDECL(msvcrt, realloc) { return rt::heap_realloc(a[0], a[1]); }
CDECL(msvcrt, free) { if (a[0]) rt::heap_free(a[0]); return 0; }
CDECL(msvcrt, _msize) { return rt::heap_size(a[0]); }
SHIM_DEFINE(imp_msvcrt___2_YAPAXI_Z, msvcrt, "??2@YAPAXI@Z", 15, 0) { return rt::heap_alloc(a[0]); }
SHIM_DEFINE(imp_msvcrt___3_YAXPAX_Z, msvcrt, "??3@YAXPAX@Z", 16, 0) { if (a[0]) rt::heap_free(a[0]); return 0; }
CDECL(msvcrt, memmove) { std::memmove(rt::host_ptr(a[0]), rt::host_ptr(a[1]), a[2]); return a[0]; }

// ---- strings / ctype ----
CDECL(msvcrt, strstr) { const char* r = std::strstr(a.str(0), a.str(1)); return r ? a[0] + uint32_t(r - a.str(0)) : 0; }
CDECL(msvcrt, strchr) { const char* r = std::strchr(a.str(0), int(a[1])); return r ? a[0] + uint32_t(r - a.str(0)) : 0; }
CDECL(msvcrt, strrchr) { const char* r = std::strrchr(a.str(0), int(a[1])); return r ? a[0] + uint32_t(r - a.str(0)) : 0; }
CDECL(msvcrt, strpbrk) { const char* r = std::strpbrk(a.str(0), a.str(1)); return r ? a[0] + uint32_t(r - a.str(0)) : 0; }
CDECL(msvcrt, strncpy) { std::strncpy((char*)rt::host_ptr(a[0]), a.str(1), a[2]); return a[0]; }
CDECL(msvcrt, strncmp) { return uint32_t(std::strncmp(a.str(0), a.str(1), a[2])); }
CDECL(msvcrt, _stricmp) { return uint32_t(strcasecmp(a.str(0), a.str(1))); }
CDECL(msvcrt, _strnicmp) { return uint32_t(strncasecmp(a.str(0), a.str(1), a[2])); }
CDECL(msvcrt, _mbsicmp) { return uint32_t(strcasecmp(a.str(0), a.str(1))); }
CDECL(msvcrt, _mbsnbicmp) { return uint32_t(strncasecmp(a.str(0), a.str(1), a[2])); }
CDECL(msvcrt, _mbsnbcpy) { std::strncpy((char*)rt::host_ptr(a[0]), a.str(1), a[2]); return a[0]; }
CDECL(msvcrt, _mbsnbcat) { std::strncat((char*)rt::host_ptr(a[0]), a.str(1), a[2]); return a[0]; }
CDECL(msvcrt, _strlwr) { for (char* p = (char*)rt::host_ptr(a[0]); *p; ++p) *p = char(std::tolower((unsigned char)*p)); return a[0]; }
CDECL(msvcrt, _itoa) {
    char tmp[40]; const int radix = int(a[2]); int v = int(a[0]);
    if (radix == 10) std::snprintf(tmp, sizeof tmp, "%d", v);
    else { unsigned u = unsigned(v); int n = 0; char r[40]; do { r[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[u % radix]; u /= radix; } while (u); for (int i = 0; i < n; ++i) tmp[i] = r[n - 1 - i]; tmp[n] = 0; }
    std::strcpy((char*)rt::host_ptr(a[1]), tmp); return a[1];
}
CDECL(msvcrt, atoi) { return uint32_t(std::atoi(a.str(0))); }
CDECL(msvcrt, atol) { return uint32_t(std::atol(a.str(0))); }
CDECL(msvcrt, toupper) { return uint32_t(std::toupper(int(a[0]))); }
CDECL(msvcrt, tolower) { return uint32_t(std::tolower(int(a[0]))); }
CDECL(msvcrt, isspace) { return std::isspace(int(a[0])) ? 1 : 0; }
CDECL(msvcrt, _isctype) { return (a[0] < 256 && (rd16(g_pctype_tab + 2 + 2 * a[0]) & a[1])) ? 1 : 0; }
CDECL(msvcrt, _ismbcpunct) { return std::ispunct(int(a[0])) ? 1 : 0; }
CDECL(msvcrt, _ismbcalnum) { return std::isalnum(int(a[0])) ? 1 : 0; }
CDECL(msvcrt, _ismbcspace) { return std::isspace(int(a[0])) ? 1 : 0; }
CDECL(msvcrt, setlocale) { return rt::guest_strdup("C"); }
CDECL(msvcrt, strtok) {
    static uint32_t save = 0;
    uint32_t s = a[0] ? a[0] : save;
    if (!s) return 0;
    const char* delim = a.str(1);
    while (rd8(s) && std::strchr(delim, rd8(s))) ++s;
    if (!rd8(s)) { save = 0; return 0; }
    uint32_t e = s;
    while (rd8(e) && !std::strchr(delim, rd8(e))) ++e;
    if (rd8(e)) { wr8(e, 0); save = e + 1; } else save = 0;
    return s;
}
CDECL(msvcrt, _splitpath) {
    const std::string p = a.str(0);
    size_t i = 0;
    std::string drive, dir, fname, ext;
    if (p.size() > 1 && p[1] == ':') { drive = p.substr(0, 2); i = 2; }
    const size_t sl = p.find_last_of("\\/");
    const size_t start = i;
    if (sl != std::string::npos && sl >= i) { dir = p.substr(start, sl + 1 - start); i = sl + 1; }
    const size_t dot = p.rfind('.');
    if (dot != std::string::npos && dot >= i) { fname = p.substr(i, dot - i); ext = p.substr(dot); } else fname = p.substr(i);
    if (a[1]) copy_out(a[1], 3, drive);
    if (a[2]) copy_out(a[2], 256, dir);
    if (a[3]) copy_out(a[3], 256, fname);
    if (a[4]) copy_out(a[4], 256, ext);
    return 0;
}

// ---- math / x87 ----
CDECL(msvcrt, _ftol) { const double v = fpop(c); const int64_t i = int64_t(v); c->edx = uint32_t(uint64_t(i) >> 32); return uint32_t(i); }
CDECL(msvcrt, _CIpow) { const double y = fpop(c); ST(0) = std::pow(ST(0), y); return c->eax; }
CDECL(msvcrt, _CIfmod) { const double y = fpop(c); ST(0) = std::fmod(ST(0), y); return c->eax; }
CDECL(msvcrt, _CIatan2) { const double x = fpop(c); ST(0) = std::atan2(ST(0), x); return c->eax; }
CDECL(msvcrt, _CIasin) { ST(0) = std::asin(ST(0)); return c->eax; }
CDECL(msvcrt, _CIacos) { ST(0) = std::acos(ST(0)); return c->eax; }
CDECL(msvcrt, floor) { double d; std::memcpy(&d, rt::host_ptr(c->esp + 4), 8); ret_double(c, std::floor(d)); return c->eax; }
CDECL(msvcrt, _isnan) { double d; std::memcpy(&d, rt::host_ptr(c->esp + 4), 8); return std::isnan(d) ? 1 : 0; }
CDECL(msvcrt, difftime) { ret_double(c, double(int32_t(a[0]) - int32_t(a[1]))); return c->eax; }
CDECL(msvcrt, div) { const int32_t n = int32_t(a[0]), d = int32_t(a[1]); c->edx = uint32_t(n % d); return uint32_t(n / d); }
CDECL(msvcrt, time) { const uint32_t t = uint32_t(std::time(nullptr)); if (a[0]) wr32(a[0], t); return t; }
CDECL(msvcrt, clock) { return uint32_t(std::clock() * 1000 / CLOCKS_PER_SEC); }
namespace { uint32_t g_seed = 1; }
CDECL(msvcrt, srand) { g_seed = a[0]; return 0; }
CDECL(msvcrt, rand) { g_seed = g_seed * 214013u + 2531011u; return (g_seed >> 16) & 0x7fff; }
CDECL(msvcrt, qsort) {
    const uint32_t base = a[0], n = a[1], sz = a[2], cmp = a[3];
    std::vector<uint8_t> tmp(sz);
    std::vector<uint32_t> idx(n);
    std::vector<uint8_t> copy(rt::host_ptr(base), rt::host_ptr(base) + size_t(n) * sz);
    for (uint32_t i = 0; i < n; ++i) idx[i] = i;
    const uint32_t scratch = rt::heap_alloc(sz * 2);
    std::stable_sort(idx.begin(), idx.end(), [&](uint32_t x, uint32_t y) {
        std::memcpy(rt::host_ptr(scratch), &copy[size_t(x) * sz], sz);
        std::memcpy(rt::host_ptr(scratch + sz), &copy[size_t(y) * sz], sz);
        return int32_t(rt::invoke(c, cmp, {scratch, scratch + sz}, false)) < 0;
    });
    for (uint32_t i = 0; i < n; ++i) std::memcpy(rt::host_ptr(base + i * sz), &copy[size_t(idx[i]) * sz], sz);
    rt::heap_free(scratch);
    return 0;
}
CDECL(msvcrt, bsearch) {
    uint32_t lo = 0, hi = a[2];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2, el = a[1] + mid * a[3];
        const int32_t r = int32_t(rt::invoke(c, a[4], {a[0], el}, false));
        if (r == 0) return el;
        if (r < 0) hi = mid; else lo = mid + 1;
    }
    return 0;
}

// ---- stdio ----
CDECL(msvcrt, fopen) {
    const std::string mode = a.str(1);
    const bool writes = mode.find_first_of("wa+") != std::string::npos;
    FILE* h = std::fopen((writes ? vfs::writable_path(vfs::full_path(a.str(0))) : hostpath(a.str(0))).c_str(), mode.c_str());
    if (!h) { return 0; }
    return new_file(h);
}
CDECL(msvcrt, fclose) { FILE* h = host_file(a[0]); if (!h) return uint32_t(-1); if (h != stdin && h != stdout && h != stderr) { std::fclose(h); std::lock_guard lk(g_mu); g_files.erase(a[0]); rt::heap_free(a[0]); } return 0; }
CDECL(msvcrt, fflush) { if (!a[0]) { std::fflush(nullptr); return 0; } FILE* h = host_file(a[0]); return h ? uint32_t(std::fflush(h)) : uint32_t(-1); }
CDECL(msvcrt, fread) { FILE* h = host_file(a[3]); return h ? uint32_t(std::fread(rt::host_ptr(a[0]), a[1], a[2], h)) : 0; }
CDECL(msvcrt, fwrite) { FILE* h = host_file(a[3]); return h ? uint32_t(std::fwrite(rt::host_ptr(a[0]), a[1], a[2], h)) : 0; }
CDECL(msvcrt, fseek) { FILE* h = host_file(a[0]); return h ? uint32_t(std::fseek(h, int32_t(a[1]), int(a[2]))) : uint32_t(-1); }
CDECL(msvcrt, ftell) { FILE* h = host_file(a[0]); return h ? uint32_t(std::ftell(h)) : uint32_t(-1); }
CDECL(msvcrt, fgetc) { FILE* h = host_file(a[0]); return h ? uint32_t(std::fgetc(h)) : uint32_t(-1); }
CDECL(msvcrt, getc) { FILE* h = host_file(a[0]); return h ? uint32_t(std::fgetc(h)) : uint32_t(-1); }
CDECL(msvcrt, ungetc) { FILE* h = host_file(a[1]); return h ? uint32_t(std::ungetc(int(a[0]), h)) : uint32_t(-1); }
CDECL(msvcrt, fputc) { FILE* h = host_file(a[1]); return h ? uint32_t(std::fputc(int(a[0]), h)) : uint32_t(-1); }
CDECL(msvcrt, fputs) { FILE* h = host_file(a[1]); return h ? uint32_t(std::fputs(a.str(0), h)) : uint32_t(-1); }
CDECL(msvcrt, _putch) { std::putchar(int(a[0])); return a[0]; }
CDECL(msvcrt, setvbuf) { return 0; }
CDECL(msvcrt, fgets) {
    FILE* h = host_file(a[2]);
    if (!h || !std::fgets((char*)rt::host_ptr(a[0]), int(a[1]), h)) return 0;
    return a[0];
}
CDECL(msvcrt, fprintf) {
    FILE* h = host_file(a[0]);
    const std::string s = guest_format(a.str(1), c->esp + 12);
    if (h) std::fwrite(s.data(), 1, s.size(), h);
    return uint32_t(s.size());
}
CDECL(msvcrt, sprintf) {
    const std::string s = guest_format(a.str(1), c->esp + 12);
    std::memcpy(rt::host_ptr(a[0]), s.c_str(), s.size() + 1);
    return uint32_t(s.size());
}
CDECL(msvcrt, _vsnprintf) {
    const std::string s = guest_format(a.str(2), a[3]);
    const uint32_t cap = a[1];
    if (!cap) return uint32_t(-1);
    const uint32_t n = std::min<uint32_t>(uint32_t(s.size()), cap);
    std::memcpy(rt::host_ptr(a[0]), s.data(), n);
    if (n < cap) wr8(a[0] + n, 0);
    return s.size() > cap ? uint32_t(-1) : uint32_t(s.size());
}

namespace {
// Minimal scanf: %d %i %u %x %o %f %lf %e %g %s %c %[...] with optional * and width; args are guest pointers.
int guest_scanf(const char* in, const char* fmt, uint32_t ap) {
    int assigned = 0;
    const char* s = in;
    for (const char* p = fmt; *p;) {
        if (std::isspace((unsigned char)*p)) { while (std::isspace((unsigned char)*s)) ++s; ++p; continue; }
        if (*p != '%') { if (*s != *p) return assigned ? assigned : (*s ? 0 : -1); ++s; ++p; continue; }
        ++p;
        bool skip = false; if (*p == '*') { skip = true; ++p; }
        int width = 0; while (std::isdigit((unsigned char)*p)) width = width * 10 + (*p++ - '0');
        bool lng = false, shrt = false;
        if (*p == 'l') { lng = true; ++p; } else if (*p == 'h') { shrt = true; ++p; }
        const char conv = *p++;
        if (conv != 'c' && conv != '[') while (std::isspace((unsigned char)*s)) ++s;
        if (!*s) return assigned ? assigned : -1;
        char* end = nullptr;
        switch (conv) {
            case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
                const int base = conv == 'x' || conv == 'X' ? 16 : conv == 'o' ? 8 : conv == 'i' ? 0 : 10;
                const long v = std::strtol(s, &end, base);
                if (end == s) return assigned;
                s = end;
                if (!skip) { const uint32_t d = rd32(ap); ap += 4; if (shrt) wr16(d, uint16_t(v)); else wr32(d, uint32_t(v)); ++assigned; }
                break;
            }
            case 'f': case 'e': case 'g': case 'E': case 'G': {
                const double v = std::strtod(s, &end);
                if (end == s) return assigned;
                s = end;
                if (!skip) {
                    const uint32_t d = rd32(ap); ap += 4;
                    if (lng) std::memcpy(rt::host_ptr(d), &v, 8); else { const float f = float(v); std::memcpy(rt::host_ptr(d), &f, 4); }
                    ++assigned;
                }
                break;
            }
            case 's': {
                const uint32_t d = skip ? 0 : rd32(ap); if (!skip) ap += 4;
                int n = 0;
                while (*s && !std::isspace((unsigned char)*s) && (!width || n < width)) { if (!skip) wr8(d + n, uint8_t(*s)); ++s; ++n; }
                if (!skip) { wr8(d + n, 0); ++assigned; }
                break;
            }
            case 'c': {
                const uint32_t d = skip ? 0 : rd32(ap); if (!skip) ap += 4;
                const int n = width ? width : 1;
                for (int i = 0; i < n && *s; ++i, ++s) if (!skip) wr8(d + i, uint8_t(*s));
                if (!skip) ++assigned;
                break;
            }
            case '[': {
                bool neg = false; if (*p == '^') { neg = true; ++p; }
                std::string set; if (*p == ']') set += *p++;
                while (*p && *p != ']') {
                    if (p[1] == '-' && p[2] && p[2] != ']') { for (int ch = (unsigned char)p[0]; ch <= (unsigned char)p[2]; ++ch) set += char(ch); p += 3; }
                    else set += *p++;
                }
                if (*p == ']') ++p;
                const uint32_t d = skip ? 0 : rd32(ap); if (!skip) ap += 4;
                int n = 0;
                while (*s && ((set.find(*s) != std::string::npos) != neg) && (!width || n < width)) { if (!skip) wr8(d + n, uint8_t(*s)); ++s; ++n; }
                if (!n) return assigned;
                if (!skip) { wr8(d + n, 0); ++assigned; }
                break;
            }
            case '%': if (*s != '%') return assigned; ++s; break;
            default: return assigned;
        }
    }
    return assigned;
}
}  // namespace
CDECL(msvcrt, sscanf) { return uint32_t(guest_scanf(a.str(0), a.str(1), c->esp + 12)); }
CDECL(msvcrt, fscanf) {
    FILE* h = host_file(a[0]);
    if (!h) return uint32_t(-1);
    // Read one line and scan it (the game's scanf use is line oriented).
    char line[1024];
    if (!std::fgets(line, sizeof line, h)) return uint32_t(-1);
    return uint32_t(guest_scanf(line, a.str(1), c->esp + 12));
}

// ---- low-level io ----
CDECL(msvcrt, _open) {
    int fl = 0; const uint32_t of = a[1];
    fl |= (of & 3) == 0 ? O_RDONLY : (of & 3) == 1 ? O_WRONLY : O_RDWR;
    if (of & 0x100) fl |= O_CREAT; if (of & 0x200) fl |= O_TRUNC; if (of & 0x400) fl |= O_EXCL; if (of & 8) fl |= O_APPEND;
    const std::string host = (of & 0x303) ? vfs::writable_path(vfs::full_path(a.str(0))) : hostpath(a.str(0));
    return uint32_t(::open(host.c_str(), fl, 0644));
}
CDECL(msvcrt, _read) { return uint32_t(::read(int(a[0]), rt::host_ptr(a[1]), a[2])); }
CDECL(msvcrt, _close) { return uint32_t(::close(int(a[0]))); }
CDECL(msvcrt, _lseek) { return uint32_t(::lseek(int(a[0]), int32_t(a[1]), int(a[2]))); }
CDECL(msvcrt, _unlink) { return uint32_t(::unlink(hostpath(a.str(0)).c_str())); }
CDECL(msvcrt, _mkdir) {
    struct stat st;
    if (::stat(hostpath(a.str(0)).c_str(), &st) == 0) return uint32_t(-1);  // EEXIST
    const std::string host = vfs::writable_path(vfs::full_path(a.str(0)) + "\\.keep");
    const std::string dir = host.substr(0, host.rfind('/'));
    return ::mkdir(dir.c_str(), 0755) == 0 || ::stat(dir.c_str(), &st) == 0 ? 0 : uint32_t(-1);
}
CDECL(msvcrt, _access) { return uint32_t(::access(hostpath(a.str(0)).c_str(), a[1] & 2 ? W_OK : F_OK)); }
CDECL(msvcrt, _stat) {
    struct stat st;
    if (::stat(hostpath(a.str(0)).c_str(), &st)) return uint32_t(-1);
    std::memset(rt::host_ptr(a[1]), 0, 36);
    wr16(a[1] + 6, uint16_t(S_ISDIR(st.st_mode) ? 0x4000 | 0x1ED : 0x8000 | 0x1A4));
    wr32(a[1] + 20, uint32_t(st.st_size));
    wr32(a[1] + 24, uint32_t(st.st_atime)); wr32(a[1] + 28, uint32_t(st.st_mtime)); wr32(a[1] + 32, uint32_t(st.st_ctime));
    return 0;
}

namespace {
struct Find { std::vector<std::string> names; size_t next = 0; std::string dir; };
std::map<uint32_t, Find> g_finds;
uint32_t g_find_id = 1;
bool wild(const char* p, const char* s) {
    if (!*p) return !*s;
    if (*p == '*') return wild(p + 1, s) || (*s && wild(p, s + 1));
    return *s && (*p == '?' || std::tolower((unsigned char)*p) == std::tolower((unsigned char)*s)) && wild(p + 1, s + 1);
}
bool fill(const Find& f, const std::string& name, uint32_t out) {
    struct stat st;
    if (::stat(vfs::entry_path(f.dir, name).c_str(), &st)) return false;
    wr32(out, S_ISDIR(st.st_mode) ? 0x10 : 0x20);
    wr32(out + 4, uint32_t(st.st_ctime)); wr32(out + 8, uint32_t(st.st_atime)); wr32(out + 12, uint32_t(st.st_mtime));
    wr32(out + 16, uint32_t(st.st_size));
    copy_out(out + 20, 260, name);
    return true;
}
}  // namespace
CDECL(msvcrt, _findfirst) {
    std::string pat = a.str(0);
    const size_t sl = pat.find_last_of("\\/");
    const std::string dirw = sl == std::string::npos ? "." : pat.substr(0, sl), mask = sl == std::string::npos ? pat : pat.substr(sl + 1);
    Find f; f.dir = vfs::host_path(vfs::full_path(dirw));
    for (const std::string& n : vfs::list_dir(f.dir)) if (wild(mask.c_str(), n.c_str())) f.names.push_back(n);
    std::sort(f.names.begin(), f.names.end());
    while (f.next < f.names.size()) { if (fill(f, f.names[f.next++], a[1])) { g_finds[g_find_id] = f; return g_find_id++; } }
    return uint32_t(-1);
}
CDECL(msvcrt, _findnext) {
    auto it = g_finds.find(a[0]);
    if (it == g_finds.end()) return uint32_t(-1);
    while (it->second.next < it->second.names.size()) if (fill(it->second, it->second.names[it->second.next++], a[1])) return 0;
    return uint32_t(-1);
}
CDECL(msvcrt, _findclose) { g_finds.erase(a[0]); return 0; }
