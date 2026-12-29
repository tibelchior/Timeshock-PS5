// Sound: DirectSound (the game's effects, engine and voices), the CD soundtrack (the game's MCI "cdaudio" calls through GOG's
// win32.dll, played from GOG's music\N.mp3 as i76-everywhere's music proxy does), and waveOut (Smacker movie audio), mixed by
// one thread at 48 kHz stereo into platform::audio_write (sceAudioOut on the PS5).
//
// DirectSound buffers live in guest memory, so the game Locks and writes them directly; the mixer reads them in place.
// CD audio (i76-everywhere music-fix/README.md): track 1 is the data track, tracks 2..33 are music\2.mp3 .. 33.mp3. The exe
// always plays MCI_FROM|MCI_TO in TMSF, and dwTo is the START of the track after the run (exclusive): "12 to 15" = 12..14.
// The in-game music slider goes through auxSetVolume on the CD aux device.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#include "minimp3/minimp3.h"

#include "platform.h"
#include "shim.h"
#include "vfs.h"

using namespace shim;

namespace {
constexpr int kRate = 48000, kBlock = 256;
std::mutex g_mu;  // every voice and the music state

float db_gain(int32_t v) { return v <= -10000 ? 0.0f : std::pow(10.0f, float(v) / 2000.0f); }

// ---------------------------------------------------------------- DirectSound
struct Buffer {
    uint32_t guest = 0;            // COM object
    uint32_t mem = 0, bytes = 0;   // PCM in guest memory (shared by duplicates)
    int ch = 1, bits = 16, rate = 22050, align = 2;
    bool primary = false, playing = false, looping = false;
    double pos = 0;                // play position in frames
    uint32_t freq = 0;             // 0 = the format's rate
    int32_t volume = 0, pan = 0;
    uint32_t notify_hwnd = 0, notify_dev = 0;  // MCI waveaudio: MM_MCINOTIFY(SUCCESSFUL) when playback ends
};
std::map<uint32_t, std::shared_ptr<Buffer>> g_buffers;
uint32_t g_vt_ds, g_vt_buf, g_ds_obj;
std::atomic<bool> g_mixer_started{false};
void start_mixer();

std::shared_ptr<Buffer> buf(uint32_t g) { auto it = g_buffers.find(g); return it == g_buffers.end() ? nullptr : it->second; }

#define M(name, n) \
    static uint32_t name##_impl(X86* c, const shim::Args& a); \
    static void name(X86* c) { const shim::Args a{c}; const uint32_t r = name##_impl(c, a); c->eax = r; c->esp += 4 + 4 * (n); } \
    static uint32_t name##_impl([[maybe_unused]] X86* c, [[maybe_unused]] const shim::Args& a)
constexpr uint32_t DS_OK = 0, DSERR_INVALIDPARAM = 0x80070057, DSERR_UNSUPPORTED = 0x80004001, E_NOINTERFACE = 0x80004002;

uint32_t new_obj(uint32_t vt) { const uint32_t o = rt::heap_alloc(8, true); wr32(o, vt); return o; }
void read_format(Buffer& b, uint32_t wfx) {
    if (!wfx) return;
    b.ch = std::clamp<int>(rd16(wfx + 2), 1, 2);
    b.rate = int(rd32(wfx + 4));
    b.bits = rd16(wfx + 14) == 8 ? 8 : 16;
    b.align = b.ch * b.bits / 8;
}

// IDirectSound
M(ds_QI, 3) { wr32(a[2], a[0]); return DS_OK; }
M(ds_AddRef, 1) { return 1; }
M(ds_Release, 1) { return 0; }
M(ds_CreateSoundBuffer, 4) {
    const uint32_t desc = a[1];
    auto b = std::make_shared<Buffer>();
    const uint32_t flags = rd32(desc + 4);
    b->primary = (flags & 1) != 0;
    if (!b->primary) {
        read_format(*b, rd32(desc + 16));
        b->bytes = rd32(desc + 8);
        if (!b->bytes) return DSERR_INVALIDPARAM;
        b->mem = rt::heap_alloc(b->bytes + 16, true);
        if (b->bits == 8) std::memset(rt::host_ptr(b->mem), 0x80, b->bytes + 16);  // 8-bit silence is 0x80, not 0
    }
    b->guest = new_obj(g_vt_buf);
    { std::lock_guard lk(g_mu); g_buffers[b->guest] = b; }
    wr32(a[2], b->guest);
    static const bool trace = std::getenv("I76_TRACE_SOUND") != nullptr;
    if (trace) rt::log("DS buffer %08X: %s %u bytes, %d ch %d bit %d Hz, flags %X", b->guest, b->primary ? "primary" : "secondary", b->bytes, b->ch, b->bits, b->rate, flags);
    start_mixer();
    return DS_OK;
}
M(ds_GetCaps, 2) {
    const uint32_t p = a[1];
    for (uint32_t i = 4; i < 96; i += 4) wr32(p + i, 0);
    wr32(p + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x100 | 0x200 | 0x400 | 0x800);  // primary/secondary mono, stereo, 8/16 bit
    wr32(p + 8, 100); wr32(p + 12, 100000);                                 // secondary sample rate range
    return DS_OK;
}
M(ds_DuplicateSoundBuffer, 3) {
    std::lock_guard lk(g_mu);
    auto o = buf(a[1]);
    if (!o) return DSERR_INVALIDPARAM;
    auto b = std::make_shared<Buffer>(*o);
    b->playing = false; b->pos = 0;
    b->guest = new_obj(g_vt_buf);
    g_buffers[b->guest] = b;
    wr32(a[2], b->guest);
    return DS_OK;
}
M(ds_SetCooperativeLevel, 3) { return DS_OK; }
M(ds_Compact, 1) { return DS_OK; }
M(ds_GetSpeakerConfig, 2) { wr32(a[1], 4); return DS_OK; }  // DSSPEAKER_STEREO
M(ds_SetSpeakerConfig, 2) { return DS_OK; }
M(ds_Initialize, 2) { return DS_OK; }

// IDirectSoundBuffer
M(b_QI, 3) { return E_NOINTERFACE; }  // no IDirectSound3DBuffer: the game pans and attenuates itself
M(b_AddRef, 1) { return 1; }
M(b_Release, 1) { std::lock_guard lk(g_mu); g_buffers.erase(a[0]); return 0; }
M(b_GetCaps, 2) {
    std::lock_guard lk(g_mu);
    auto b = buf(a[0]); if (!b) return DSERR_INVALIDPARAM;
    wr32(a[1] + 4, b->primary ? 1 : 0x80 | 0x20 | 0x40 | 0x10);  // LOCSOFTWARE | CTRLVOLUME | CTRLPAN | CTRLFREQUENCY
    wr32(a[1] + 8, b->bytes); wr32(a[1] + 12, 0); wr32(a[1] + 16, 0);
    return DS_OK;
}
M(b_GetCurrentPosition, 3) {
    std::lock_guard lk(g_mu);
    auto b = buf(a[0]); if (!b) return DSERR_INVALIDPARAM;
    const uint32_t play = b->bytes ? (uint32_t(b->pos) * uint32_t(b->align)) % b->bytes : 0;
    const uint32_t ahead = uint32_t((b->freq ? b->freq : uint32_t(b->rate)) / 100) * uint32_t(b->align);  // ~10 ms
    if (a[1]) wr32(a[1], play);
    if (a[2]) wr32(a[2], b->bytes ? (play + ahead) % b->bytes : 0);
    return DS_OK;
}
M(b_GetFormat, 4) {
    std::lock_guard lk(g_mu);
    auto b = buf(a[0]); if (!b) return DSERR_INVALIDPARAM;
    if (a[1] && a[2] >= 16) {
        wr16(a[1], 1); wr16(a[1] + 2, uint16_t(b->ch)); wr32(a[1] + 4, uint32_t(b->rate)); wr32(a[1] + 8, uint32_t(b->rate * b->align));
        wr16(a[1] + 12, uint16_t(b->align)); wr16(a[1] + 14, uint16_t(b->bits));
        if (a[2] >= 18) wr16(a[1] + 16, 0);
    }
    if (a[3]) wr32(a[3], 18);
    return DS_OK;
}
M(b_GetVolume, 2) { std::lock_guard lk(g_mu); auto b = buf(a[0]); wr32(a[1], uint32_t(b ? b->volume : 0)); return DS_OK; }
M(b_GetPan, 2) { std::lock_guard lk(g_mu); auto b = buf(a[0]); wr32(a[1], uint32_t(b ? b->pan : 0)); return DS_OK; }
M(b_GetFrequency, 2) { std::lock_guard lk(g_mu); auto b = buf(a[0]); wr32(a[1], b ? (b->freq ? b->freq : uint32_t(b->rate)) : 0); return DS_OK; }
M(b_GetStatus, 2) {
    std::lock_guard lk(g_mu);
    auto b = buf(a[0]);
    wr32(a[1], b && b->playing ? (1 | (b->looping ? 4 : 0)) : 0);
    return DS_OK;
}
M(b_Initialize, 3) { return DS_OK; }
M(b_Lock, 8) {
    std::lock_guard lk(g_mu);
    auto b = buf(a[0]); if (!b || b->primary || !b->bytes) return DSERR_INVALIDPARAM;
    uint32_t off = a[1], n = a[2];
    if (a[7] & 1) off = (uint32_t(b->pos) * uint32_t(b->align)) % b->bytes;  // DSBLOCK_FROMWRITECURSOR
    if (a[7] & 2) n = b->bytes;                                              // DSBLOCK_ENTIREBUFFER
    off %= b->bytes; n = std::min(n, b->bytes);
    const uint32_t first = std::min(n, b->bytes - off);
    wr32(a[3], b->mem + off); wr32(a[4], first);
    if (a[5]) wr32(a[5], n > first ? b->mem : 0);
    if (a[6]) wr32(a[6], n - first);
    return DS_OK;
}
M(b_Play, 4) {
    std::lock_guard lk(g_mu);
    auto b = buf(a[0]); if (!b) return DSERR_INVALIDPARAM;
    if (!b->primary) { b->playing = true; b->looping = (a[3] & 1) != 0; }
    return DS_OK;
}
M(b_SetCurrentPosition, 2) {
    std::lock_guard lk(g_mu);
    auto b = buf(a[0]); if (!b) return DSERR_INVALIDPARAM;
    b->pos = b->align ? double(a[1] / uint32_t(b->align)) : 0;
    return DS_OK;
}
M(b_SetFormat, 2) { return DS_OK; }  // primary buffer format: the mixer always outputs 48 kHz stereo
M(b_SetVolume, 2) { std::lock_guard lk(g_mu); if (auto b = buf(a[0])) b->volume = std::clamp(int32_t(a[1]), -10000, 0); return DS_OK; }
M(b_SetPan, 2) { std::lock_guard lk(g_mu); if (auto b = buf(a[0])) b->pan = std::clamp(int32_t(a[1]), -10000, 10000); return DS_OK; }
M(b_SetFrequency, 2) { std::lock_guard lk(g_mu); if (auto b = buf(a[0])) b->freq = a[1]; return DS_OK; }
M(b_Stop, 1) { std::lock_guard lk(g_mu); if (auto b = buf(a[0])) b->playing = false; return DS_OK; }
M(b_Unlock, 5) { return DS_OK; }
M(b_Restore, 1) { return DS_OK; }

uint32_t make_vtable(std::initializer_list<recomp_fn> fns) {
    const uint32_t vt = rt::heap_alloc(uint32_t(fns.size()) * 4, true);
    uint32_t i = 0;
    for (recomp_fn f : fns) wr32(vt + 4 * i++, rt::alloc_thunk(f));
    return vt;
}
void ensure_ds() {
    if (g_ds_obj) return;
    g_vt_ds = make_vtable({ds_QI, ds_AddRef, ds_Release, ds_CreateSoundBuffer, ds_GetCaps, ds_DuplicateSoundBuffer, ds_SetCooperativeLevel,
                           ds_Compact, ds_GetSpeakerConfig, ds_SetSpeakerConfig, ds_Initialize});
    g_vt_buf = make_vtable({b_QI, b_AddRef, b_Release, b_GetCaps, b_GetCurrentPosition, b_GetFormat, b_GetVolume, b_GetPan, b_GetFrequency,
                            b_GetStatus, b_Initialize, b_Lock, b_Play, b_SetCurrentPosition, b_SetFormat, b_SetVolume, b_SetPan,
                            b_SetFrequency, b_Stop, b_Unlock, b_Restore});
    g_ds_obj = new_obj(g_vt_ds);
}

// ---------------------------------------------------------------- CD audio from music\N.mp3
struct Music {
    int track = 0, last = 0;       // playing track, last track of the run (inclusive)
    bool playing = false, paused = false;
    uint32_t notify_hwnd = 0;      // MCI_NOTIFY target, posted MM_MCINOTIFY when the run ends
    std::vector<uint8_t> file;     // the current track's mp3
    size_t file_pos = 0;
    mp3dec_t dec;
    std::vector<float> pcm;        // decoded, interleaved stereo at src_rate
    size_t pcm_pos = 0;
    double frac = 0;
    int src_rate = 44100;
    float gain = 0.7f;             // auxSetVolume (the in-game music slider)
    uint32_t pos_ms = 0;           // played in this track
} g_music;
constexpr uint32_t kCdDevice = 0x4C44;  // the MCI device id handed to the game
uint32_t g_time_format = 10;            // MCI_FORMAT_TMSF

constexpr int kLastTrack = 33;
std::string track_path(int n) { return vfs::host_path(std::string(vfs::kInstallDir) + "\\music\\" + std::to_string(n) + ".mp3"); }
// Track length from the file size and the first frame's bitrate (GOG's files are CBR).
uint32_t track_ms(int n) {
    static std::map<int, uint32_t> cache;
    if (auto it = cache.find(n); it != cache.end()) return it->second;
    uint32_t ms = 120000;   // nominal, for a disc image without its audio tracks
    if (FILE* f = std::fopen(track_path(n).c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> head(16384);
        const size_t got = std::fread(head.data(), 1, head.size(), f);
        std::fclose(f);
        mp3dec_t d; mp3dec_init(&d);
        mp3dec_frame_info_t info{};
        mp3dec_decode_frame(&d, head.data(), int(got), nullptr, &info);
        if (info.bitrate_kbps > 0) ms = uint32_t(double(size) * 8.0 / info.bitrate_kbps);
    }
    return cache[n] = ms;
}
bool music_open_track(int n) {  // caller holds g_mu
    g_music.file.clear(); g_music.pcm.clear(); g_music.file_pos = g_music.pcm_pos = 0; g_music.frac = 0; g_music.pos_ms = 0;
    FILE* f = std::fopen(track_path(n).c_str(), "rb");
    if (!f) { rt::log("cd audio: no %s", track_path(n).c_str()); return false; }
    std::fseek(f, 0, SEEK_END);
    g_music.file.resize(size_t(std::ftell(f)));
    std::fseek(f, 0, SEEK_SET);
    g_music.file.resize(std::fread(g_music.file.data(), 1, g_music.file.size(), f));
    std::fclose(f);
    mp3dec_init(&g_music.dec);
    g_music.track = n;
    rt::log("cd audio: track %d (music\\%d.mp3), run to %d", n, n, g_music.last);
    return true;
}
// Decodes until at least `need` stereo frames are buffered; false at the end of the run.
bool music_fill(size_t need) {
    while (g_music.pcm.size() / 2 - g_music.pcm_pos < need) {
        if (g_music.pcm_pos > 1 << 16) {  // drop what was played
            g_music.pcm.erase(g_music.pcm.begin(), g_music.pcm.begin() + ptrdiff_t(g_music.pcm_pos * 2));
            g_music.pcm_pos = 0;
        }
        if (g_music.file_pos >= g_music.file.size()) {
            if (g_music.track >= g_music.last || !music_open_track(g_music.track + 1)) return false;
            continue;
        }
        mp3d_sample_t s[MINIMP3_MAX_SAMPLES_PER_FRAME];
        mp3dec_frame_info_t info{};
        const int n = mp3dec_decode_frame(&g_music.dec, g_music.file.data() + g_music.file_pos, int(g_music.file.size() - g_music.file_pos), s, &info);
        if (!info.frame_bytes) { g_music.file_pos = g_music.file.size(); continue; }
        g_music.file_pos += size_t(info.frame_bytes);
        if (n <= 0) continue;
        g_music.src_rate = info.hz;
        for (int i = 0; i < n; ++i) {
            const float l = s[i * info.channels] / 32768.0f, r = s[i * info.channels + (info.channels > 1 ? 1 : 0)] / 32768.0f;
            g_music.pcm.push_back(l); g_music.pcm.push_back(r);
        }
    }
    return true;
}
void music_stop_notify(uint32_t code) {  // caller holds g_mu
    if (g_music.notify_hwnd) post_message(g_music.notify_hwnd, 0x3B9, code, kCdDevice);  // MM_MCINOTIFY
    g_music.notify_hwnd = 0;
}

// ---------------------------------------------------------------- waveOut (Smacker movie audio)
struct WaveOut {
    bool open = false;
    int ch = 1, bits = 8, rate = 22050;
    std::vector<uint32_t> queue;   // WAVEHDR guest addresses, in order
    size_t offset = 0;             // bytes consumed of queue.front()
    double frac = 0;
    float gain = 1.0f;
} g_wave;
constexpr uint32_t kWaveHandle = 0x5701;

// ---------------------------------------------------------------- MCI waveaudio (the game plays menu.wav / menu2.wav this way)
std::map<uint32_t, std::shared_ptr<Buffer>> g_wavemci;
uint32_t g_wavemci_next = 0x300;
}  // namespace
namespace shim {
// Opens a .wav for MCI playback: the PCM goes to guest memory and plays through the DirectSound mixer. Returns a device id or 0.
uint32_t wavemci_open(const std::string& host_path) {
    std::FILE* f = std::fopen(host_path.c_str(), "rb");
    if (!f) return 0;
    std::fseek(f, 0, SEEK_END); std::vector<uint8_t> d(size_t(std::ftell(f))); std::fseek(f, 0, SEEK_SET);
    d.resize(std::fread(d.data(), 1, d.size(), f)); std::fclose(f);
    auto b = std::make_shared<Buffer>();
    bool have_fmt = false;
    uint32_t data_off = 0, data_len = 0;
    for (size_t p = 12; p + 8 <= d.size();) {
        const uint32_t id = d[p] | d[p + 1] << 8 | d[p + 2] << 16 | uint32_t(d[p + 3]) << 24, sz = d[p + 4] | d[p + 5] << 8 | d[p + 6] << 16 | uint32_t(d[p + 7]) << 24;
        if (id == 0x20746D66 && p + 8 + 16 <= d.size()) {  // 'fmt '
            b->ch = std::clamp<int>(d[p + 10] | d[p + 11] << 8, 1, 2);
            b->rate = int(d[p + 12] | d[p + 13] << 8 | d[p + 14] << 16 | uint32_t(d[p + 15]) << 24);
            b->bits = (d[p + 22] | d[p + 23] << 8) == 8 ? 8 : 16;
            b->align = b->ch * b->bits / 8; have_fmt = true;
        } else if (id == 0x61746164) { data_off = uint32_t(p + 8); data_len = std::min<uint32_t>(sz, uint32_t(d.size() - data_off)); break; }  // 'data'
        p += 8 + size_t(sz) + (sz & 1);
    }
    if (!have_fmt || !data_len) return 0;
    b->bytes = data_len; b->mem = rt::heap_alloc(data_len + 16, true);
    std::memcpy(rt::host_ptr(b->mem), d.data() + data_off, data_len);
    b->guest = new_obj(g_vt_buf);
    std::lock_guard lk(g_mu);
    const uint32_t id = g_wavemci_next++;
    g_wavemci[id] = b; g_buffers[b->guest] = b;
    start_mixer();
    return id;
}
void wavemci_play(uint32_t id, uint32_t notify_hwnd, bool notify) {
    std::lock_guard lk(g_mu);
    if (auto it = g_wavemci.find(id); it != g_wavemci.end()) {
        it->second->pos = 0; it->second->playing = true;
        it->second->notify_hwnd = notify_hwnd; it->second->notify_dev = notify ? id : 0;
    }
}
void wavemci_stop(uint32_t id, bool close) {
    std::lock_guard lk(g_mu);
    if (auto it = g_wavemci.find(id); it != g_wavemci.end()) {
        it->second->playing = false; it->second->notify_dev = 0;
        if (close) { rt::heap_free(it->second->mem); g_buffers.erase(it->second->guest); g_wavemci.erase(it); }
    }
}
bool wavemci_is(uint32_t id) { std::lock_guard lk(g_mu); return g_wavemci.count(id) != 0; }
}  // namespace shim
namespace {

// ---------------------------------------------------------------- mixer
void mix(float* out, int frames) {
    std::fill(out, out + frames * 2, 0.0f);
    std::lock_guard lk(g_mu);
    for (auto& [g, b] : g_buffers) {
        if (!b->playing || b->primary || !b->bytes || !b->mem) continue;
        const uint32_t total = b->bytes / uint32_t(b->align);
        if (!total) continue;
        const double step = double(b->freq ? b->freq : uint32_t(b->rate)) / kRate;
        const float gain = db_gain(b->volume);
        const float gl = gain * (b->pan > 0 ? db_gain(-b->pan) : 1.0f), gr = gain * (b->pan < 0 ? db_gain(b->pan) : 1.0f);
        const uint8_t* mem = rt::host_ptr(b->mem);
        auto sample = [&](uint32_t f, int c) -> float {
            const uint8_t* p = mem + size_t(f) * size_t(b->align) + size_t(c) * size_t(b->bits / 8);
            return b->bits == 8 ? (float(*p) - 128.0f) / 128.0f : float(int16_t(p[0] | p[1] << 8)) / 32768.0f;
        };
        for (int i = 0; i < frames; ++i) {
            if (b->pos >= total) {
                if (!b->looping) {
                    b->playing = false; b->pos = 0;
                    if (b->notify_dev) { post_message(b->notify_hwnd, 0x3B9, 1, b->notify_dev); b->notify_dev = 0; }
                    break;
                }
                b->pos = std::fmod(b->pos, double(total));
            }
            const uint32_t f0 = uint32_t(b->pos), f1 = f0 + 1 < total ? f0 + 1 : (b->looping ? 0 : f0);
            const float t = float(b->pos - f0);
            const float l0 = sample(f0, 0), l1 = sample(f1, 0);
            const float r0 = b->ch > 1 ? sample(f0, 1) : l0, r1 = b->ch > 1 ? sample(f1, 1) : l1;
            out[i * 2] += (l0 + (l1 - l0) * t) * gl;
            out[i * 2 + 1] += (r0 + (r1 - r0) * t) * gr;
            b->pos += step;
        }
    }
    // the soundtrack
    if (g_music.playing && !g_music.paused) {
        const double step = double(g_music.src_rate) / kRate;
        if (!music_fill(size_t(frames * step) + 4)) {
            g_music.playing = false;
            rt::log("cd audio: run ended after track %d", g_music.track);
            music_stop_notify(1);  // MCI_NOTIFY_SUCCESSFUL
        } else {
            for (int i = 0; i < frames; ++i) {
                const size_t p = g_music.pcm_pos;
                if ((p + 1) * 2 + 1 >= g_music.pcm.size()) break;
                const float t = float(g_music.frac);
                for (int c = 0; c < 2; ++c) {
                    const float a0 = g_music.pcm[p * 2 + c], a1 = g_music.pcm[(p + 1) * 2 + c];
                    out[i * 2 + c] += (a0 + (a1 - a0) * t) * g_music.gain;
                }
                g_music.frac += step;
                const size_t adv = size_t(g_music.frac);
                g_music.pcm_pos += adv; g_music.frac -= double(adv);
            }
            g_music.pos_ms += uint32_t(frames * 1000 / kRate);
        }
    }
    // movie audio
    if (g_wave.open) {
        const double step = double(g_wave.rate) / kRate;
        const int align = g_wave.ch * g_wave.bits / 8;
        for (int i = 0; i < frames && !g_wave.queue.empty();) {
            const uint32_t hdr = g_wave.queue.front();
            const uint32_t data = rd32(hdr), len = rd32(hdr + 4);
            if (g_wave.offset + size_t(align) > len) {
                wr32(hdr + 16, (rd32(hdr + 16) | 1) & ~0x10u);  // WHDR_DONE, no longer WHDR_INQUEUE
                g_wave.queue.erase(g_wave.queue.begin());
                g_wave.offset = 0;
                continue;
            }
            const uint8_t* p = rt::host_ptr(data + uint32_t(g_wave.offset));
            float l, r;
            if (g_wave.bits == 8) { l = (float(p[0]) - 128.0f) / 128.0f; r = g_wave.ch > 1 ? (float(p[1]) - 128.0f) / 128.0f : l; }
            else { l = float(int16_t(p[0] | p[1] << 8)) / 32768.0f; r = g_wave.ch > 1 ? float(int16_t(p[2] | p[3] << 8)) / 32768.0f : l; }
            out[i * 2] += l * g_wave.gain; out[i * 2 + 1] += r * g_wave.gain;
            ++i;
            g_wave.frac += step;
            const size_t adv = size_t(g_wave.frac);
            g_wave.frac -= double(adv);
            g_wave.offset += adv * size_t(align);
        }
    }
}

void start_mixer() {
    if (g_mixer_started.exchange(true)) return;
    std::thread([] {
        std::vector<float> f(kBlock * 2);
        std::vector<int16_t> s(kBlock * 2);
        auto next = std::chrono::steady_clock::now();
        for (;;) {
            mix(f.data(), kBlock);
            for (int i = 0; i < kBlock * 2; ++i) s[i] = int16_t(std::clamp(f[i], -1.0f, 1.0f) * 32767.0f);
            if (!platform::audio_write(s.data(), kBlock)) {  // no device: keep real time so positions still advance
                next += std::chrono::microseconds(int64_t(kBlock) * 1000000 / kRate);
                std::this_thread::sleep_until(next);
            }
        }
    }).detach();
    rt::log("sound: mixer running (48 kHz stereo)");
}
}  // namespace

// ---------------------------------------------------------------- exports
STDCALL(dsound, DirectSoundCreate, 3) {
    ensure_ds();
    wr32(a[1], g_ds_obj);
    rt::log("DirectSoundCreate -> software mixer");
    return 0;
}

// winmm MCI cdaudio over music\N.mp3 (the disc's audio tracks 2..33; the game still runs without the files)
STDCALL(winmm, mciSendCommandA, 4) {
    const uint32_t dev = a[0], msg = a[1], flags = a[2], p = a[3];
    static const bool trace = std::getenv("I76_TRACE_SOUND") != nullptr;
    if (trace) rt::log("MCI %X flags %X p %08X [%08X %08X %08X %08X] format %u", msg, flags, p, p ? rd32(p) : 0, p ? rd32(p + 4) : 0, p ? rd32(p + 8) : 0,
                       p ? rd32(p + 12) : 0, g_time_format);
    std::lock_guard lk(g_mu);
    switch (msg) {
        case 0x803: {  // MCI_OPEN
            if (p) wr32(p + 4, kCdDevice);
            start_mixer();
            return 0;
        }
        case 0x804: g_music.playing = false; return 0;  // MCI_CLOSE
        case 0x810: {  // MCI_SYSINFO {dwCallback, lpstrReturn, dwRetSize, dwNumber, wDeviceType}
            if (!p) return 0;
            if (flags & 0x100) wr32(rd32(p + 4), 1);                     // MCI_SYSINFO_QUANTITY: one cdaudio device
            if (flags & 0x400) copy_out(rd32(p + 4), rd32(p + 8), "cdaudio");  // MCI_SYSINFO_NAME
            return 0;
        }
        case 0x80D:  // MCI_SET
            if ((flags & 0x400) && p) g_time_format = rd32(p + 4);  // MCI_SET_TIME_FORMAT
            return 0;
        case 0x814: {  // MCI_STATUS
            if (!p || !(flags & 0x100)) return 0;  // MCI_STATUS_ITEM
            const uint32_t item = rd32(p + 8), track = rd32(p + 12);
            uint32_t r = 0;
            switch (item) {
                case 1: {  // MCI_STATUS_LENGTH (of a track with MCI_TRACK, in MSF)
                    uint32_t ms = 0;
                    if (flags & 0x10) ms = track <= 1 ? 2000 : track_ms(int(track));
                    else for (int t = 2; t <= kLastTrack; ++t) ms += track_ms(t);
                    const uint32_t s = ms / 1000;
                    r = (s / 60) | (s % 60) << 8;
                    break;
                }
                case 2: {  // MCI_STATUS_POSITION; with MCI_TRACK it is that track's START (the TOC), not the playhead
                    if (flags & 0x10) {
                        if (g_time_format == 10) { r = track; break; }  // TMSF: T 00:00:00
                        uint32_t ms = 2000;                             // MSF / ms: absolute, after the data track
                        for (int t = 2; t < int(track) && t <= kLastTrack; ++t) ms += track_ms(t);
                        const uint32_t s = ms / 1000, fr = (ms % 1000) * 75 / 1000;
                        r = g_time_format == 0 ? ms : (s / 60) | (s % 60) << 8 | fr << 16;
                        break;
                    }
                    const uint32_t s = g_music.pos_ms / 1000;
                    r = uint32_t(g_music.track ? g_music.track : 1) | (s / 60) << 8 | (s % 60) << 16;
                    break;
                }
                case 3: r = kLastTrack; break;                                                    // MCI_STATUS_NUMBER_OF_TRACKS
                case 4: r = g_music.playing ? (g_music.paused ? 529 : 526) : 525; break;  // MCI_STATUS_MODE: pause / play / stop
                case 5: r = 1; break;                                                     // MCI_STATUS_MEDIA_PRESENT
                case 6: r = g_time_format; break;                                         // MCI_STATUS_TIME_FORMAT
                case 7: r = 1; break;                                                     // MCI_STATUS_READY
                case 8: r = uint32_t(g_music.track ? g_music.track : 1); break;           // MCI_STATUS_CURRENT_TRACK
                case 0x4001: r = (flags & 0x10) && track == 1 ? 0x3C1 : 0x3C0; break;     // MCI_CDA_STATUS_TYPE_TRACK: other / audio
                default: break;
            }
            wr32(p + 4, r);
            return 0;
        }
        case 0x806: {  // MCI_PLAY
            int from = g_music.track ? g_music.track : 2, to = kLastTrack + 1;
            if (p && (flags & 4)) from = int(rd32(p + 4) & 0xFF);  // MCI_FROM (TMSF: track in the low byte)
            if (p && (flags & 8)) to = int(rd32(p + 8) & 0xFF);    // MCI_TO: the start of that track = the end of the run
            from = std::clamp(from, 2, kLastTrack);
            const int last = std::clamp(to > from ? to - 1 : from, from, kLastTrack);
            music_stop_notify(4);  // MCI_NOTIFY_SUPERSEDED
            if (g_music.playing && g_music.track >= from && g_music.track <= last && g_music.last == last && g_music.paused) {
                g_music.paused = false;  // resume the same run
            } else {
                g_music.last = last;
                g_music.playing = music_open_track(from);
                g_music.paused = false;
            }
            g_music.notify_hwnd = (flags & 1) && p ? rd32(p) : 0;  // MCI_NOTIFY: dwCallback is the window
            return 0;
        }
        case 0x808: g_music.playing = false; music_stop_notify(4); return 0;  // MCI_STOP
        case 0x809: g_music.paused = true; return 0;                           // MCI_PAUSE
        case 0x855: g_music.paused = false; return 0;                          // MCI_RESUME
        case 0x807: return 0;                                                  // MCI_SEEK
        default: return 0;
    }
    (void)dev;
}
STDCALL(winmm, mciGetErrorStringA, 3) { copy_out(a[1], a[2], "cd audio error"); return 1; }
STDCALL(winmm, auxGetNumDevs, 0) { return 1; }
STDCALL(winmm, auxGetDevCapsA, 3) {
    const uint32_t p = a[1];
    for (uint32_t i = 0; i < 48 && i < a[2]; i += 4) wr32(p + i, 0);
    copy_out(p + 8, 32, "CD Audio");
    wr16(p + 40, 1);   // AUXCAPS_CDAUDIO
    wr32(p + 44, 1);   // AUXCAPS_VOLUME
    return 0;
}
STDCALL(winmm, auxSetVolume, 2) {
    const uint32_t left = a[1] & 0xFFFF, right = a[1] >> 16;
    std::lock_guard lk(g_mu);
    g_music.gain = float(left + right) / (2.0f * 65535.0f);
    rt::log("cd audio: music volume %.0f%%", g_music.gain * 100);
    return 0;
}

// winmm waveOut (SMACKW32 / viddll movie audio): one device, buffers played in order, WHDR_DONE set when consumed.
STDCALL(winmm, waveOutOpen, 6) {
    const uint32_t wfx = a[2];
    if (a[5] & 1) return 0;  // WAVE_FORMAT_QUERY: supported
    std::lock_guard lk(g_mu);
    g_wave = WaveOut{};
    g_wave.open = true;
    g_wave.ch = std::clamp<int>(rd16(wfx + 2), 1, 2);
    g_wave.rate = int(rd32(wfx + 4));
    g_wave.bits = rd16(wfx + 14) == 16 ? 16 : 8;
    if (a[0]) wr32(a[0], kWaveHandle);
    rt::log("waveOut: %d ch %d bit %d Hz, callback flags %X", g_wave.ch, g_wave.bits, g_wave.rate, a[5]);
    start_mixer();
    return 0;
}
STDCALL(winmm, waveOutClose, 1) { std::lock_guard lk(g_mu); g_wave.open = false; g_wave.queue.clear(); return 0; }
STDCALL(winmm, waveOutGetID, 2) { if (a[1]) wr32(a[1], 0); return 0; }
STDCALL(winmm, waveOutPrepareHeader, 3) { wr32(a[1] + 16, rd32(a[1] + 16) | 2); return 0; }    // WHDR_PREPARED
STDCALL(winmm, waveOutUnprepareHeader, 3) { wr32(a[1] + 16, rd32(a[1] + 16) & ~2u); return 0; }
STDCALL(winmm, waveOutWrite, 3) {
    std::lock_guard lk(g_mu);
    wr32(a[1] + 16, (rd32(a[1] + 16) & ~1u) | 0x10);  // not done, WHDR_INQUEUE
    g_wave.queue.push_back(a[1]);
    return 0;
}
STDCALL(winmm, waveOutReset, 1) {
    std::lock_guard lk(g_mu);
    for (uint32_t h : g_wave.queue) wr32(h + 16, (rd32(h + 16) | 1) & ~0x10u);
    g_wave.queue.clear(); g_wave.offset = 0;
    return 0;
}
STDCALL(winmm, waveOutSetVolume, 2) {
    std::lock_guard lk(g_mu);
    g_wave.gain = float((a[1] & 0xFFFF) + (a[1] >> 16)) / (2.0f * 65535.0f);
    return 0;
}

// winmm multimedia timers (SMACKW32 feeds movie audio from one): each timer is a guest thread whose entry is a host loop that
// sleeps and calls the game's TimeProc(id, 0, dwUser, 0, 0), as Windows runs timer callbacks on a thread of their own.
namespace {
struct MmTimer { uint32_t delay, proc, user; bool periodic; std::atomic<bool> alive{true}; };
std::mutex g_tmu;
std::map<uint32_t, std::shared_ptr<MmTimer>> g_timers;
uint32_t g_next_timer = 1;
void timer_thread(X86* c) {
    const uint32_t id = rd32(c->esp + 4);
    std::shared_ptr<MmTimer> t;
    { std::lock_guard lk(g_tmu); auto it = g_timers.find(id); if (it != g_timers.end()) t = it->second; }
    auto next = std::chrono::steady_clock::now();
    while (t && t->alive) {
        next += std::chrono::milliseconds(std::max<uint32_t>(t->delay, 1));
        std::this_thread::sleep_until(next);
        if (!t->alive) break;
        rt::invoke(c, t->proc, {id, 0, t->user, 0, 0}, true);
        if (!t->periodic) break;
    }
    { std::lock_guard lk(g_tmu); g_timers.erase(id); }
    c->eax = 0;
    c->esp += 8;  // stdcall ThreadProc(param): ret 4
}
}  // namespace
STDCALL(winmm, timeSetEvent, 5) {
    if (a[4] & 0x30) { rt::log("timeSetEvent: event-object timers are not supported (flags %X)", a[4]); return 0; }
    static uint32_t entry = rt::alloc_thunk(timer_thread);
    auto t = std::make_shared<MmTimer>();
    t->delay = a[0]; t->proc = a[2]; t->user = a[3]; t->periodic = (a[4] & 1) != 0;
    uint32_t id;
    { std::lock_guard lk(g_tmu); id = g_next_timer++; g_timers[id] = t; }
    rt::start_thread(entry, id, 0x10000, false, nullptr);
    rt::log("timeSetEvent: %u ms %s, callback 0x%08X -> timer %u", a[0], t->periodic ? "periodic" : "one-shot", a[2], id);
    return id;
}
STDCALL(winmm, timeKillEvent, 1) {
    std::lock_guard lk(g_tmu);
    auto it = g_timers.find(a[0]);
    if (it == g_timers.end()) return 97;  // MMSYSERR_INVALPARAM
    it->second->alive = false;
    return 0;
}
