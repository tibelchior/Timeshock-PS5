// Indirect control flow: guest address -> generated function or import shim.
// Unknown targets are appended to recomp_discovered.txt so the next lift can
// include them as extra entry points.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <memory>
#include <pthread.h>
#include <string>
#include <unordered_map>

#include "recomp/host.h"
#include "recomp/seh.h"
#include "recomp/modules.h"

namespace rt {

namespace {

std::mutex g_mu;
std::unordered_map<uint32_t, recomp_fn> g_thunks;
std::unordered_map<uint32_t, recomp_fn> g_extra;  // functions registered at run time

std::string g_discovery_log = "recomp_discovered.txt";

void record_unknown(uint32_t addr) {
    if (FILE* f = std::fopen(g_discovery_log.c_str(), "a")) {
        std::fprintf(f, "%08X\n", addr);
        std::fclose(f);
    }
}

}  // namespace

namespace {
void invalidate_cached();
}  // namespace

void set_discovery_log(const std::string& path) { g_discovery_log = path; }

uint32_t alloc_thunk(recomp_fn fn) {
    static std::atomic<uint32_t> next{kThunkBase + 0xC0000};
    const uint32_t a = next.fetch_add(16);
    register_thunk(a, fn);
    return a;
}

void register_thunk(uint32_t addr, recomp_fn fn) {
    std::lock_guard lk(g_mu);
    g_thunks[addr] = fn;
    invalidate_cached();  // retire cached mappings on every guest thread
}

namespace {

// A lookup cache must have one writer. Publishing address/function separately
// in shared slots allows colliding writers to publish A's address with B's
// function, even when readers recheck the address. Per-thread slots also avoid
// cache-line contention between the engine's workers.
// 15 bits: a direct-mapped cache of 4096 slots lost a good part of the game's indirect call
// targets to collisions, and each miss takes a lock and two searches.
constexpr uint32_t kCacheBits = 15;
struct CacheSlot { uint32_t addr = 0; recomp_fn fn = nullptr; };
struct LookupCache {
    uint64_t generation = 0;
    CacheSlot slots[1u << kCacheBits]{};
};
std::atomic<uint64_t> g_cache_generation{1};
// Keep only the owner pointer in static TLS. libnx reserves TLS inside supplied
// thread stacks, including the64KiB native watchdog/profiler stacks.
// A plain pointer, freed by release_lookup_cache when a guest thread ends, and not a
// unique_ptr: its destructor would run from a thread-exit hook, and on the PS5 that hook can
// run after the thread's thread-local storage is freed (it then freed whatever the freed
// storage held, and crashed in the allocator when the game's first worker thread ended).
#if defined(__PROSPERO__)
// Emulated thread-local storage costs a call to __emutls_get_address on the console (7 ns);
// pthread_getspecific is 2 ns, and this runs for every indirect call.
pthread_key_t g_cache_key;
const int g_cache_key_ready = pthread_key_create(&g_cache_key, nullptr);
inline LookupCache* cache_get() { return static_cast<LookupCache*>(pthread_getspecific(g_cache_key)); }
inline void cache_set(LookupCache* c) { pthread_setspecific(g_cache_key, c); }
#else
thread_local LookupCache* g_cache = nullptr;
inline LookupCache* cache_get() { return g_cache; }
inline void cache_set(LookupCache* c) { g_cache = c; }
#endif
std::atomic<uint64_t> g_slow_lookups{0};

CacheSlot& slot_for(LookupCache& cache, uint32_t addr) {
    return cache.slots[(addr * 0x9E3779B1u) >> (32 - kCacheBits)];
}

void invalidate_cached() { g_cache_generation.fetch_add(1, std::memory_order_release); }

recomp_fn lookup_slow(uint32_t addr) {
    g_slow_lookups.fetch_add(1, std::memory_order_relaxed);    for (int i = 0; i < g_module_count; ++i) {
        const Module& m = g_modules[i];
        const RecompFnEntry* b = m.fns;
        const RecompFnEntry* e = m.fns + *m.nfn;
        const RecompFnEntry* it = std::lower_bound(b, e, addr, [](const RecompFnEntry& x, uint32_t a) { return x.addr < a; });
        if (it != e && it->addr == addr) return it->fn;
    }
    std::lock_guard lk(g_mu);
    if (auto t = g_thunks.find(addr); t != g_thunks.end()) return t->second;
    if (auto t = g_extra.find(addr); t != g_extra.end()) return t->second;
    return nullptr;
}

}  // namespace

recomp_fn lookup(uint32_t addr) {
    const uint64_t generation = g_cache_generation.load(std::memory_order_acquire);
    LookupCache* owned = cache_get();
    if (!owned) {
        owned = new LookupCache();
        owned->generation = generation;
        cache_set(owned);
    }
    LookupCache& cache = *owned;
    if (cache.generation != generation) {
        for (auto& slot : cache.slots) slot = {};
        cache.generation = generation;
    }
    CacheSlot& c = slot_for(cache, addr);
    if (c.addr == addr && c.fn) return c.fn;
    recomp_fn fn = lookup_slow(addr);
    if (fn && addr) c = {addr, fn};
    return fn;
}

void release_lookup_cache() {
    delete cache_get();
    cache_set(nullptr);
}

uint64_t slow_lookup_count() { return g_slow_lookups.load(std::memory_order_relaxed); }

uint32_t invoke(X86* c, uint32_t addr, std::initializer_list<uint32_t> args, bool callee_pops) {
    recomp_fn fn = lookup(addr);
    if (!fn) {
        record_unknown(addr);
        fatal("invoke: no function at 0x%08X", addr);
    }
    const uint32_t esp0 = c->esp;
    // The Windows ABI keeps ebx/esi/edi/ebp across a call; restore them so a callback that leaves them wrong
    // (see the imbalance log) cannot corrupt the calling guest code.
    const uint32_t ebx0 = c->ebx, esi0 = c->esi, edi0 = c->edi, ebp0 = c->ebp;
    for (auto it = std::rbegin(args); it != std::rend(args); ++it) push32(c, *it);
    push32(c, kReturnSentinel);
    fn(c);
    if (!callee_pops) c->esp += uint32_t(args.size()) * 4;
    if (c->esp != esp0) {
        static int n = 0;
        if (n++ < 20) log("invoke 0x%08X: stack imbalance %d bytes (args %08X %08X %08X %08X; ebx %08X->%08X esi %08X->%08X edi %08X->%08X ebp %08X->%08X)", addr, int(c->esp - esp0),
                          args.size() > 0 ? *args.begin() : 0, args.size() > 1 ? *(args.begin() + 1) : 0, args.size() > 2 ? *(args.begin() + 2) : 0, args.size() > 3 ? *(args.begin() + 3) : 0,
                          ebx0, c->ebx, esi0, c->esi, edi0, c->edi, ebp0, c->ebp);
    }
    c->esp = esp0;
    c->ebx = ebx0; c->esi = esi0; c->edi = edi0; c->ebp = ebp0;
    return c->eax;
}

}  // namespace rt

extern "C" void recomp_call(X86* c, uint32_t target) {
    if (recomp_fn fn = rt::lookup(target)) {
#if defined(__SWITCH__)
        if (rt::profile_indirect_enabled.load(std::memory_order_relaxed)) {
            struct ContextScope {
                uint64_t previous;
                ~ContextScope() { rt::profile_indirect_context.store(previous, std::memory_order_relaxed); }
            } scope{rt::profile_indirect_context.load(std::memory_order_relaxed)};
            rt::profile_indirect_context.store((uint64_t(target) << 32) | rd32(c->esp), std::memory_order_relaxed);
            fn(c);
            return;
        }
#endif
        fn(c);
        return;
    }
    // A jump into the middle of an active function (catch continuation, __except block).
    recomp_resume_at(target);
    rt::record_unknown(target);
    rt::fatal("call to unknown target 0x%08X (return address 0x%08X)", target, rd32(c->esp));
}
