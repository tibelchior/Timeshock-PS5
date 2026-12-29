// Imports beyond the shared shim set, most of them carried over from earlier ports of the same runtime:
// the C runtime pieces, .ini profiles, GlobalAlloc, winmm mmio (wav loading), winsock (no network), and window/GDI no-ops.
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "shim.h"
#include "vfs.h"

using namespace shim;

#define STUB(dll, name, nargs, val) STDCALL(dll, name, nargs) { return (val); }

namespace {
double darg(X86* c, int slot) { double d; std::memcpy(&d, rt::host_ptr(c->esp + 4 + 8 * slot), 8); return d; }
uint32_t retd(X86* c, double v) { fpush(c, v); return c->eax; }
std::string host_of(const char* p) { return vfs::host_path(vfs::full_path(p)); }
}  // namespace

// ---- C runtime ----
CDECL(msvcrt, memcpy) { std::memcpy(rt::host_ptr(a[0]), rt::host_ptr(a[1]), a[2]); return a[0]; }
CDECL(msvcrt, memset) { std::memset(rt::host_ptr(a[0]), int(a[1]), a[2]); return a[0]; }
CDECL(msvcrt, strlen) { return uint32_t(std::strlen(a.str(0))); }
CDECL(msvcrt, strcmp) { return uint32_t(std::strcmp(a.str(0), a.str(1))); }
CDECL(msvcrt, strcpy) { std::strcpy((char*)rt::host_ptr(a[0]), a.str(1)); return a[0]; }
CDECL(msvcrt, strcat) { std::strcat((char*)rt::host_ptr(a[0]), a.str(1)); return a[0]; }
CDECL(msvcrt, _strupr) { for (char* p = (char*)rt::host_ptr(a[0]); *p; ++p) *p = char(std::toupper((unsigned char)*p)); return a[0]; }
CDECL(msvcrt, _strrev) { char* s = (char*)rt::host_ptr(a[0]); std::reverse(s, s + std::strlen(s)); return a[0]; }
CDECL(msvcrt, abs) { const int32_t v = int32_t(a[0]); return uint32_t(v < 0 ? -v : v); }
CDECL(msvcrt, fabs) { return retd(c, std::fabs(darg(c, 0))); }
CDECL(msvcrt, sqrt) { return retd(c, std::sqrt(darg(c, 0))); }
CDECL(msvcrt, sin) { return retd(c, std::sin(darg(c, 0))); }
CDECL(msvcrt, cos) { return retd(c, std::cos(darg(c, 0))); }
CDECL(msvcrt, tan) { return retd(c, std::tan(darg(c, 0))); }
CDECL(msvcrt, asin) { return retd(c, std::asin(darg(c, 0))); }
CDECL(msvcrt, acos) { return retd(c, std::acos(darg(c, 0))); }
CDECL(msvcrt, atan) { return retd(c, std::atan(darg(c, 0))); }
CDECL(msvcrt, atan2) { return retd(c, std::atan2(darg(c, 0), darg(c, 1))); }
CDECL(msvcrt, fmod) { return retd(c, std::fmod(darg(c, 0), darg(c, 1))); }
CDECL(msvcrt, atof) { return retd(c, std::atof(a.str(0))); }
CDECL(msvcrt, strtod) {
    char* e; const double v = std::strtod(a.str(0), &e);
    if (a[1]) wr32(a[1], a[0] + uint32_t(e - a.str(0)));
    return retd(c, v);
}
CDECL(msvcrt, strtol) {
    char* e; const long v = std::strtol(a.str(0), &e, int(a[2]));
    if (a[1]) wr32(a[1], a[0] + uint32_t(e - a.str(0)));
    return uint32_t(int32_t(v));
}
CDECL(msvcrt, strtoul) {
    char* e; const unsigned long v = std::strtoul(a.str(0), &e, int(a[2]));
    if (a[1]) wr32(a[1], a[0] + uint32_t(e - a.str(0)));
    return uint32_t(v);
}
CDECL(msvcrt, __p__acmdln) { static uint32_t p = 0; if (!p) { p = rt::heap_alloc(4, true); wr32(p, rt::guest_strdup(shim::command_line())); } return p; }
CDECL(msvcrt, __dllonexit) { return a[0]; }
CDECL(msvcrt, _onexit) { return a[0]; }
CDECL(msvcrt, _purecall) { rt::fatal("pure virtual function called from %08X", rd32(c->esp)); }
CDECL(msvcrt, _filelength) {
    struct stat st;
    return ::fstat(int(a[0]), &st) == 0 ? uint32_t(st.st_size) : uint32_t(-1);
}
CDECL(msvcrt, _sopen) {
    int fl = 0; const uint32_t of = a[1];
    fl |= (of & 3) == 0 ? O_RDONLY : (of & 3) == 1 ? O_WRONLY : O_RDWR;
    if (of & 0x100) fl |= O_CREAT;
    if (of & 0x200) fl |= O_TRUNC;
    const std::string host = (of & 0x303) ? vfs::writable_path(vfs::full_path(a.str(0))) : host_of(a.str(0));
    return uint32_t(::open(host.c_str(), fl, 0644));
}
// struct tm (9 ints) in guest memory, one static buffer as the CRT has.
static void tm_to_guest(uint32_t g, const struct tm& t) {
    const int v[9] = {t.tm_sec, t.tm_min, t.tm_hour, t.tm_mday, t.tm_mon, t.tm_year, t.tm_wday, t.tm_yday, t.tm_isdst};
    for (int i = 0; i < 9; ++i) wr32(g + 4 * i, uint32_t(v[i]));
}
static struct tm tm_from_guest(uint32_t g) {
    struct tm t{};
    t.tm_sec = int(rd32(g)); t.tm_min = int(rd32(g + 4)); t.tm_hour = int(rd32(g + 8)); t.tm_mday = int(rd32(g + 12));
    t.tm_mon = int(rd32(g + 16)); t.tm_year = int(rd32(g + 20)); t.tm_wday = int(rd32(g + 24)); t.tm_yday = int(rd32(g + 28)); t.tm_isdst = int(rd32(g + 32));
    return t;
}
CDECL(msvcrt, localtime) {
    static uint32_t buf = 0; if (!buf) buf = rt::heap_alloc(40, true);
    if (!a[0]) return 0;
    const time_t t = time_t(rd32(a[0])); struct tm r; localtime_r(&t, &r);
    tm_to_guest(buf, r); return buf;
}
CDECL(msvcrt, mktime) { struct tm t = tm_from_guest(a[0]); const time_t r = mktime(&t); tm_to_guest(a[0], t); return uint32_t(r); }
CDECL(msvcrt, strftime) {
    struct tm t = tm_from_guest(a[3]);
    return uint32_t(std::strftime((char*)rt::host_ptr(a[0]), a[1], a.str(2), &t));
}
// MSVC __thiscall/C++ runtime helpers
CDECL(msvcrt, _EH_prolog) {
    // push -1; push eax; push fs:[0]; fs:[0] = esp; xchg [esp+0xc] <-> ebp (see MSVCRT.DLL _EH_prolog); returns to the caller
    const uint32_t esp0 = c->esp, teb = rt::current_teb(), ret = rd32(esp0);
    wr32(esp0 - 4, 0xFFFFFFFFu); wr32(esp0 - 8, c->eax); wr32(esp0 - 12, rd32(teb));
    wr32(teb, esp0 - 12);
    wr32(esp0, c->ebp); c->ebp = esp0;
    c->esp = esp0 - 16;  // the wrapper adds 4 for the return address: net esp = esp0 - 12
    return ret;
}
// MSVC 5/6 RTTI (32-bit): vftable[-1] -> CompleteObjectLocator {sig, offset, cdOffset, pTypeDescriptor, pClassHierarchy};
// ClassHierarchy {sig, attrs, nBases, pBaseArray}; BaseClassDescriptor {pTypeDescriptor, nContained, PMD{mdisp, pdisp, vdisp}, attrs}.
// TypeDescriptor {pVFTable, spare, decorated name}. Types are compared by decorated name (descriptors can be duplicated across DLLs).
namespace {
bool same_type(uint32_t a, uint32_t b) { return a == b || (a && b && std::strcmp(rt::host_str(a + 8), rt::host_str(b + 8)) == 0); }
}
// void* __RTDynamicCast(void* inptr, long VfDelta, void* SrcType, void* TargetType, int isReference)
CDECL(msvcrt, __RTDynamicCast) {
    const uint32_t in = a[0];
    if (!in) return 0;
    const int32_t vfdelta = int32_t(a[1]);
    const uint32_t target = a[3];
    const uint32_t vft = rd32(in + vfdelta);
    const uint32_t col = rd32(vft - 4);
    const int32_t offset = int32_t(rd32(col + 4)), cdoff = int32_t(rd32(col + 8));
    uint32_t complete = in - uint32_t(offset);
    if (cdoff) complete -= rd32(in - uint32_t(cdoff));
    const uint32_t hier = rd32(col + 16), nbases = rd32(hier + 8), arr = rd32(hier + 12);
    for (uint32_t i = 0; i < nbases; ++i) {
        const uint32_t bcd = rd32(arr + 4 * i);
        if (!same_type(rd32(bcd), target)) continue;
        int32_t mdisp = int32_t(rd32(bcd + 8)), pdisp = int32_t(rd32(bcd + 12)), vdisp = int32_t(rd32(bcd + 16));
        uint32_t p = complete + uint32_t(mdisp);
        if (pdisp >= 0) p += uint32_t(pdisp) + rd32(rd32(complete + uint32_t(pdisp)) + uint32_t(vdisp));
        return p;
    }
    if (a[4]) rt::log("__RTDynamicCast: reference cast failed (bad_cast) from %08X", rd32(c->esp));
    return 0;
}
CDECL(msvcrt, __RTtypeid) {
    if (!a[0]) rt::fatal("typeid(NULL) (bad_typeid) from %08X", rd32(c->esp));
    return rd32(rd32(rd32(a[0]) - 4) + 12);
}
SHIM_DEFINE(imp_msvcrt___1type_info__UAE_XZ, msvcrt, "??1type_info@@UAE@XZ", 0, 0) { return 0; }
// type_info::name(): the undecorated name ("class BB::String"), cached in the type_info's m_data pointer (+4) as MSVC does.
SHIM_DEFINE(imp_msvcrt__name_type_info__QBEPBDXZ, msvcrt, "?name@type_info@@QBEPBDXZ", 0, 0) {
    const uint32_t ti = c->ecx;
    if (uint32_t cached = rd32(ti + 4)) return cached;
    std::string d = rt::host_str(ti + 8), kind = "class ";  // ".?AVName@Scope@@"
    size_t pos = 4;
    if (d.compare(0, 4, ".?AU") == 0) kind = "struct ";
    else if (d.compare(0, 4, ".?AT") == 0) kind = "union ";
    else if (d.compare(0, 5, ".?AW4") == 0) { kind = "enum "; pos = 5; }
    else if (d.compare(0, 4, ".?AV") != 0) { kind = ""; pos = 0; }
    std::string body = d.substr(pos);
    if (size_t e = body.find("@@"); e != std::string::npos) body.resize(e);
    std::vector<std::string> parts; size_t st = 0;
    for (size_t i = 0; i <= body.size(); ++i) if (i == body.size() || body[i] == '@') { parts.push_back(body.substr(st, i - st)); st = i + 1; }
    std::string out = kind;
    for (size_t i = parts.size(); i-- > 0;) out += parts[i] + (i ? "::" : "");
    const uint32_t g = rt::guest_strdup(out);
    wr32(ti + 4, g);
    return g;
}
SHIM_DEFINE(imp_msvcrt__terminate__YAXXZ, msvcrt, "?terminate@@YAXXZ", 0, 0) { rt::fatal("terminate() called from %08X", rd32(c->esp)); }
CDECL(msvcrt, _CxxThrowException) { rt::fatal("C++ throw at %08X (obj %08X, type %08X)", rd32(c->esp), a[0], a[1]); }

// iostream (NewTools debug output only): swallow it.
SHIM_DEFINE(imp_msvcirt___6ostream__QAEAAV0_PBD_Z, msvcirt, "??6ostream@@QAEAAV0@PBD@Z", 0, 4) { return c->ecx; }
SHIM_DEFINE(imp_msvcirt__endl__YAAAVostream__AAV1__Z, msvcirt, "?endl@@YAAAVostream@@AAV1@@Z", 0, 4) { return a[0]; }

// ---- kernel32 ----
STDCALL(kernel32, GlobalAlloc, 2) { return rt::heap_alloc(a[1] ? a[1] : 1, (a[0] & 0x40) != 0); }
STDCALL(kernel32, GlobalFree, 1) { if (a[0]) rt::heap_free(a[0]); return 0; }
STDCALL(kernel32, GlobalLock, 1) { return a[0]; }
STDCALL(kernel32, GlobalUnlock, 1) { return 0; }
STDCALL(kernel32, GlobalHandle, 1) { return a[0]; }
STDCALL(kernel32, GetFileSize, 2) {
    const std::string p = file_host_path(a[0]);
    struct stat st;
    if (p.empty() || ::stat(p.c_str(), &st) != 0) return 0xFFFFFFFFu;
    if (a[1]) wr32(a[1], uint32_t(uint64_t(st.st_size) >> 32));
    return uint32_t(st.st_size);
}
STDCALL(kernel32, OpenFile, 3) {  // OFSTRUCT: cBytes, fFixedDisk, nErrCode(2), reserved(4), szPathName
    const uint32_t style = a[2];
    const uint32_t access = (style & 3) == 0 ? 0x80000000u : (style & 3) == 1 ? 0x40000000u : 0xC0000000u;
    const uint32_t disp = (style & 0x1000) ? 2 : 3;  // OF_CREATE : OPEN_EXISTING
    const uint32_t h = open_file(a.str(0), access, disp);
    if (static const bool t = std::getenv("TS_TRACE_FILES") != nullptr; t) rt::log("OpenFile(%s, style %X) = %X", a.str(0), style, h);
    return h;
}

// .ini profiles (relative names live in the Windows directory on a PC; here the game folder, as a game's own .ini).
namespace {
using Ini = std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>>;
std::mutex g_ini_mu;
std::string lc(std::string s) { for (auto& ch : s) ch = char(std::tolower((unsigned char)ch)); return s; }
Ini ini_read(const std::string& host) {
    Ini r; std::ifstream in(host); std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') { r.push_back({line.substr(1, line.find(']') - 1), {}}); continue; }
        const size_t eq = line.find('='); if (eq == std::string::npos || r.empty()) continue;
        r.back().second.push_back({line.substr(0, eq), line.substr(eq + 1)});
    }
    return r;
}
std::string ini_path(const char* name, bool write) {
    std::string n = name ? name : "win.ini";
    if (n.find('\\') == std::string::npos && n.find('/') == std::string::npos) n = std::string(vfs::kInstallDir) + "\\" + n;
    return write ? vfs::writable_path(vfs::full_path(n)) : vfs::host_path(vfs::full_path(n));
}
const std::string* ini_find(const Ini& ini, const char* sec, const char* key) {
    for (auto& s : ini) if (lc(s.first) == lc(sec)) for (auto& kv : s.second) if (lc(kv.first) == lc(key)) return &kv.second;
    return nullptr;
}
}  // namespace
STDCALL(kernel32, GetPrivateProfileIntA, 4) {
    std::lock_guard lk(g_ini_mu);
    const Ini ini = ini_read(ini_path(a.str(3), false));
    if (const std::string* v = a[0] && a[1] ? ini_find(ini, a.str(0), a.str(1)) : nullptr) return uint32_t(std::atoi(v->c_str()));
    return a[2];
}
STDCALL(kernel32, GetPrivateProfileStringA, 6) {
    std::lock_guard lk(g_ini_mu);
    const Ini ini = ini_read(ini_path(a.str(5), false));
    std::string out;
    if (a[0] && a[1]) { const std::string* v = ini_find(ini, a.str(0), a.str(1)); out = v ? *v : (a[2] ? a.str(2) : ""); }
    else if (a[0]) { for (auto& s : ini) if (lc(s.first) == lc(a.str(0))) for (auto& kv : s.second) { out += kv.first; out.push_back('\0'); } }
    if (a[4] == 0) return 0;
    const size_t n = std::min<size_t>(out.size(), a[4] - 1);
    std::memcpy(rt::host_ptr(a[3]), out.data(), n); wr8(a[3] + uint32_t(n), 0);
    return uint32_t(n);
}
STDCALL(kernel32, WritePrivateProfileStringA, 4) {
    std::lock_guard lk(g_ini_mu);
    if (!a[0] || !a[1]) return 1;
    Ini ini = ini_read(ini_path(a.str(3), false));
    bool done = false;
    for (auto& s : ini) if (lc(s.first) == lc(a.str(0))) {
        for (auto& kv : s.second) if (lc(kv.first) == lc(a.str(1))) { kv.second = a[2] ? a.str(2) : ""; done = true; }
        if (!done) { s.second.push_back({a.str(1), a[2] ? a.str(2) : ""}); done = true; }
    }
    if (!done) ini.push_back({a.str(0), {{a.str(1), a[2] ? a.str(2) : ""}}});
    std::ofstream out(ini_path(a.str(3), true));
    for (auto& s : ini) { out << "[" << s.first << "]\r\n"; for (auto& kv : s.second) out << kv.first << "=" << kv.second << "\r\n"; out << "\r\n"; }
    return 1;
}

// ---- winmm: mmio over whole-file buffers (the game reads its .wav files with it) ----
namespace {
struct Mmio { uint32_t buf = 0, size = 0, pos = 0; };
std::map<uint32_t, Mmio> g_mmio;
std::mutex g_mmio_mu;
uint32_t g_mmio_next = 0x6D4D0001;
Mmio* mm(uint32_t h) { auto it = g_mmio.find(h); return it == g_mmio.end() ? nullptr : &it->second; }
}  // namespace
STDCALL(winmm, mmioOpenA, 3) {
    if (!a[0]) return 0;
    std::ifstream in(host_of(a.str(0)), std::ios::binary);
    if (!in) { if (a[1]) wr32(a[1] + 12, 257); return 0; }  // MMIOERR_FILENOTFOUND
    std::vector<char> data((std::istreambuf_iterator<char>(in)), {});
    Mmio m; m.size = uint32_t(data.size()); m.buf = rt::heap_alloc(m.size ? m.size : 1);
    std::memcpy(rt::host_ptr(m.buf), data.data(), data.size());
    std::lock_guard lk(g_mmio_mu);
    const uint32_t h = g_mmio_next++; g_mmio[h] = m; return h;
}
STDCALL(winmm, mmioClose, 2) {
    std::lock_guard lk(g_mmio_mu);
    if (Mmio* m = mm(a[0])) { rt::heap_free(m->buf); g_mmio.erase(a[0]); }
    return 0;
}
STDCALL(winmm, mmioRead, 3) {
    std::lock_guard lk(g_mmio_mu);
    Mmio* m = mm(a[0]); if (!m) return uint32_t(-1);
    const uint32_t n = std::min(a[2], m->size - std::min(m->pos, m->size));
    std::memcpy(rt::host_ptr(a[1]), rt::host_ptr(m->buf + m->pos), n); m->pos += n; return n;
}
STDCALL(winmm, mmioSeek, 3) {
    std::lock_guard lk(g_mmio_mu);
    Mmio* m = mm(a[0]); if (!m) return uint32_t(-1);
    const int32_t off = int32_t(a[1]);
    const int64_t np = a[2] == 0 ? off : a[2] == 1 ? int64_t(m->pos) + off : int64_t(m->size) + off;
    if (np < 0 || np > m->size) return uint32_t(-1);
    m->pos = uint32_t(np); return m->pos;
}
// MMCKINFO: ckid(0) cksize(4) fccType(8) dwDataOffset(12) dwFlags(16)
STDCALL(winmm, mmioDescend, 4) {
    std::lock_guard lk(g_mmio_mu);
    Mmio* m = mm(a[0]); if (!m) return 1;
    const uint32_t ck = a[1], parent = a[2], flags = a[3];
    uint32_t end = parent ? rd32(parent + 12) + rd32(parent + 4) : m->size;
    for (;;) {
        if (m->pos + 8 > end || m->pos + 8 > m->size) return 265;  // MMIOERR_CHUNKNOTFOUND
        const uint32_t id = rd32(m->buf + m->pos), sz = rd32(m->buf + m->pos + 4);
        const bool is_list = id == 0x46464952u || id == 0x5453494Cu;  // 'RIFF', 'LIST'
        uint32_t type = is_list && m->pos + 12 <= m->size ? rd32(m->buf + m->pos + 8) : 0;
        bool match = true;
        if (flags & 0x10) match = id == rd32(ck);                                   // MMIO_FINDCHUNK
        else if (flags & 0x20) match = id == 0x46464952u && type == rd32(ck + 8);  // MMIO_FINDRIFF
        else if (flags & 0x40) match = id == 0x5453494Cu && type == rd32(ck + 8);  // MMIO_FINDLIST
        if (match) {
            wr32(ck, id); wr32(ck + 4, sz); wr32(ck + 8, type); wr32(ck + 12, m->pos + 8); wr32(ck + 16, 0);
            m->pos += 8 + (is_list ? 4 : 0);
            return 0;
        }
        m->pos += 8 + sz + (sz & 1);
    }
}
STDCALL(winmm, mmioAscend, 3) {
    std::lock_guard lk(g_mmio_mu);
    Mmio* m = mm(a[0]); if (!m) return 1;
    const uint32_t sz = rd32(a[1] + 4);
    m->pos = rd32(a[1] + 12) + sz + (sz & 1);
    return 0;
}
// MMIOINFO buffer view: the whole file is the buffer, so reading through pchNext works and Advance has nothing more to add.
STDCALL(winmm, mmioGetInfo, 3) {
    std::lock_guard lk(g_mmio_mu);
    Mmio* m = mm(a[0]); if (!m || !a[1]) return 1;
    for (uint32_t o = 0; o < 72; o += 4) wr32(a[1] + o, 0);
    wr32(a[1] + 20, m->size); wr32(a[1] + 24, m->buf); wr32(a[1] + 28, m->buf + m->pos); wr32(a[1] + 32, m->buf + m->size);
    wr32(a[1] + 36, m->buf + m->size); wr32(a[1] + 68, a[0]);
    return 0;
}
STDCALL(winmm, mmioSetInfo, 3) {
    std::lock_guard lk(g_mmio_mu);
    Mmio* m = mm(a[0]); if (!m || !a[1]) return 1;
    const uint32_t nx = rd32(a[1] + 28); if (nx >= m->buf && nx <= m->buf + m->size) m->pos = nx - m->buf;
    return 0;
}
STDCALL(winmm, mmioAdvance, 3) {
    std::lock_guard lk(g_mmio_mu);
    Mmio* m = mm(a[0]); if (!m) return 1;
    if (a[1]) { const uint32_t nx = rd32(a[1] + 28); if (nx >= m->buf && nx <= m->buf + m->size) m->pos = nx - m->buf; wr32(a[1] + 28, m->buf + m->pos); }
    return 0;
}

// ---- winsock: no network. Ordinal imports (wsock32): 2 bind 3 closesocket 9 htons 10 ioctlsocket 11 inet_addr 17 recvfrom
//      18 select 20 sendto 21 setsockopt 23 socket 51 gethostbyaddr 52 gethostbyname 57 gethostname 115 WSAStartup 116 WSACleanup
STDCALL_ORD(wsock32, 2, 3) { return uint32_t(-1); }
STDCALL_ORD(wsock32, 3, 1) { return 0; }
STDCALL_ORD(wsock32, 9, 1) { return ((a[0] & 0xFF) << 8 | (a[0] >> 8 & 0xFF)); }
STDCALL_ORD(wsock32, 10, 3) { return uint32_t(-1); }
STDCALL_ORD(wsock32, 11, 1) { return 0xFFFFFFFFu; }
STDCALL_ORD(wsock32, 17, 6) { return uint32_t(-1); }
STDCALL_ORD(wsock32, 18, 5) { return 0; }
STDCALL_ORD(wsock32, 20, 6) { return uint32_t(-1); }
STDCALL_ORD(wsock32, 21, 5) { return uint32_t(-1); }
STDCALL_ORD(wsock32, 23, 3) { return uint32_t(-1); }
STDCALL_ORD(wsock32, 51, 3) { return 0; }
STDCALL_ORD(wsock32, 52, 1) { return 0; }
STDCALL_ORD(wsock32, 57, 2) { if (a[1] > 4) std::strcpy((char*)rt::host_ptr(a[0]), "TS"); return 0; }
STDCALL_ORD(wsock32, 115, 2) { return 0; }  // WSAStartup: report success; the game finds no usable sockets and drops multiplayer
STDCALL_ORD(wsock32, 116, 0) { return 0; }

// ---- gdi32 / user32 that only the BGL window code (dialogs, palettes, menus) calls ----
STUB(gdi32, SaveDC, 1, 1)
STUB(gdi32, RestoreDC, 2, 1)
STUB(gdi32, SetMapMode, 2, 1)
STUB(gdi32, SetGraphicsMode, 2, 1)
STUB(gdi32, ModifyWorldTransform, 3, 1)
STUB(gdi32, SetViewportOrgEx, 4, 1)
STUB(gdi32, SetWindowOrgEx, 4, 1)
STUB(gdi32, DPtoLP, 3, 1)
STDCALL(gdi32, GetTextMetricsA, 2) { if (a[1]) for (uint32_t o = 0; o < 56; o += 4) wr32(a[1] + o, 0); if (a[1]) { wr32(a[1], 16); wr32(a[1] + 20, 8); } return 1; }
STUB(user32, GetDesktopWindow, 0, 0x10001)
STUB(user32, IsIconic, 1, 0)
STUB(user32, MessageBeep, 1, 1)
STUB(user32, IsDialogMessageA, 2, 0)
STUB(user32, CreateDialogParamA, 5, 0)
STUB(user32, DrawTextA, 5, 0)
STUB(user32, GetMenu, 1, 0)
STUB(user32, LoadMenuA, 2, 0)
STUB(user32, LoadImageA, 6, 0)
STUB(user32, MoveWindow, 6, 1)
STUB(user32, SetWindowTextA, 2, 1)
STUB(user32, keybd_event, 4, 0)

// Calls the game makes that need no effect here
STDCALL(user32, CloseWindow, 1) { return 1; }
// No Windows mixer: the game then leaves master/CD levels alone and uses DirectSound volumes.
STDCALL(winmm, mixerGetNumDevs, 0) { return 0; }
STDCALL(winmm, mixerOpen, 5) { return 2; }                  // MMSYSERR_BADDEVICEID
STDCALL(winmm, mixerClose, 1) { return 0; }
STDCALL(winmm, mixerGetDevCapsA, 3) { return 2; }
STDCALL(winmm, mixerGetLineInfoA, 3) { return 2; }
STDCALL(winmm, mixerGetLineControlsA, 3) { return 2; }
STDCALL(winmm, mixerGetControlDetailsA, 3) { return 2; }
STDCALL(winmm, mixerSetControlDetails, 3) { return 2; }
STDCALL(winmm, auxGetVolume, 2) { if (a[1]) wr32(a[1], 0xFFFFFFFFu); return 0; }
STDCALL(kernel32, GetPriorityClass, 1) { return 0x20; }
STDCALL(kernel32, SetConsoleMode, 2) { return 1; }
STDCALL(kernel32, ReadConsoleInputA, 4) { if (a[3]) wr32(a[3], 0); return 0; }
STDCALL(user32, OemToCharA, 2) { std::strcpy((char*)rt::host_ptr(a[1]), a.str(0)); return 1; }
