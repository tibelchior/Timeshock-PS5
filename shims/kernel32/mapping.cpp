// File mappings: a view is a private copy of the file range read into guest memory. (mmap(MAP_FIXED) straight into the guest window
// works on the host but not on the PS5, where the window is direct memory: MapViewOfFile returned 0 and the game crashed on a null terrain tile.)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <map>
#include <mutex>
#include "../shim.h"
using namespace shim;

namespace {
struct Mapping : KObject {
    Mapping() : KObject(Kind::Other) {}
    ~Mapping() override { if (fd >= 0) ::close(fd); }
    int fd = -1; uint64_t size = 0; std::string path;
};
std::mutex g_mu;
std::map<uint32_t, uint32_t> g_views;  // guest addr -> length
}  // namespace

STDCALL(kernel32, CreateFileMappingA, 6) {
    const int src = file_fd(a[0]);
    if (src < 0) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    struct stat st;
    if (fstat(src, &st)) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    auto m = std::make_shared<Mapping>();
    m->path = file_host_path(a[0]);
    m->fd = m->path.empty() ? ::dup(src) : -1;  // dup/pread are not reliable on the console: views reopen the file by path
    m->size = (uint64_t(a[4]) << 32 | a[3]) ? (uint64_t(a[4]) << 32 | a[3]) : uint64_t(st.st_size);
    return handle_new(m);
}
STDCALL(kernel32, MapViewOfFile, 5) {
    auto m = handle_as<Mapping>(a[0]);
    if (!m) { set_last_error(ERROR_INVALID_HANDLE); return 0; }
    const uint64_t off = uint64_t(a[2]) << 32 | a[3];
    uint64_t len = a[4] ? a[4] : m->size - off;
    const uint32_t map_len = uint32_t((len + 0xFFFF) & ~0xFFFFull);
    const uint32_t addr = rt::vm_alloc(0, map_len, true);
    if (!addr) { rt::log("MapViewOfFile: no guest memory for %u bytes", map_len); set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    int fd = m->path.empty() ? m->fd : ::open(m->path.c_str(), O_RDONLY);
    if (fd < 0) { rt::log("MapViewOfFile: cannot open %s (errno %d)", m->path.c_str(), errno); rt::vm_free(addr, 0, true); set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    uint8_t* dst = rt::host_ptr(addr);
    uint64_t done = 0;
    int first_errno = 0;
    {
        std::lock_guard lk(g_mu);  // lseek+read share the descriptor's offset
        while (done < len) {
            ssize_t n = ::pread(fd, dst + done, size_t(len - done), off_t(off + done));
            if (n <= 0) {  // the console's libc: fall back to lseek + read
                if (!first_errno) first_errno = errno;
                if (::lseek(fd, off_t(off + done), SEEK_SET) < 0) { if (!first_errno) first_errno = errno; break; }
                n = ::read(fd, dst + done, size_t(len - done));
                if (n <= 0) { if (n < 0) first_errno = errno; break; }
            }
            done += uint64_t(n);
        }
    }
    if (done < len) rt::log("MapViewOfFile: read %llu of %llu bytes at %llu (fd %d, first errno %d)", (unsigned long long)done, (unsigned long long)len, (unsigned long long)off, fd, first_errno);
    if (m->path.size()) ::close(fd);
    if (done == 0) { rt::vm_free(addr, 0, true); set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0; }
    std::lock_guard lk(g_mu);
    g_views[addr] = map_len;
    return addr;
}
STDCALL(kernel32, UnmapViewOfFile, 1) {
    uint32_t len;
    { std::lock_guard lk(g_mu); auto it = g_views.find(a[0]); if (it == g_views.end()) return 0; len = it->second; g_views.erase(it); }
    (void)len;
    rt::vm_free(a[0], 0, true);
    return 1;
}
