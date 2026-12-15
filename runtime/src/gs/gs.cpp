#include "gs.hpp"
#include "../aging_map.hpp"

#include "gif.hpp"
#include "queue.hpp"
#include "raster.hpp"
#include "../hw.hpp"
#include "../kernel.hpp"
#ifdef PS2_GPU
#include "gpu/gpu.hpp"
#endif

#include "ps2/hitch.hpp"
#include "ps2/memory.hpp"
#include "ps2/os.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <functional>
#include <fstream>
#include <mutex>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef _WIN32
extern "C" __declspec(dllimport) void *__stdcall GetCurrentThread();
extern "C" __declspec(dllimport) int __stdcall SetThreadPriority(void *hThread, int nPriority);
#endif

namespace ps2::vu { extern std::uint32_t g_trace_vu1_pc; void trace_dump(const char *path); }

namespace ps2::gs {

inline void lower_bg_thread_priority() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), -1);  // THREAD_PRIORITY_BELOW_NORMAL: never preempt EE/GS/Audio threads
#endif
}

namespace trace {  // defined further down (PS2_TRACE_DRAWS)
extern std::uint64_t g_frame, g_number;
bool traced(std::uint64_t frame);
extern const bool g_any;  // PS2_TRACE_DRAWS is set: kick() looks at this flag instead of calling into the trace code for every shape
}

State g_state;
std::uint32_t g_setup_generation = 0;

void serve_state(const void *payload);

namespace {

alignas(64) std::uint8_t g_memory[kMemorySize];

std::uint64_t g_pmode, g_smode1, g_smode2, g_srfsh, g_synch1, g_synch2, g_syncv;
std::uint64_t g_dispfb[2], g_display[2], g_extbuf, g_extdata, g_extwrite, g_bgcolor;
std::uint64_t g_csr = 0x551B4000ull, g_imr = 0x7F00ull, g_busdir, g_siglblid;
std::uint32_t g_finish_pending = 0;  // FINISH events that arrived while CSR.FINISH was still set; raised as the game clears the bit
std::uint32_t g_finish_queued = 0;   // FINISH writes that came while an earlier one was still on its way; each gets its own event (not in a state)
std::uint64_t g_primitives = 0;
constexpr std::uint64_t kFinishDelay = 1000; // EE cycles from the FINISH write to CSR.FINISH

#ifdef PS2_GPU
bool gpu_on() { return gpu::mode() != gpu::Mode::off; }
bool cpu_raster() { return gpu::mode() != gpu::Mode::primary; }
#else
constexpr bool gpu_on() { return false; }
constexpr bool cpu_raster() { return true; }
#endif

bool trace_display() {
    static const bool enabled = std::getenv("PS2_TRACE_DISPLAY") != nullptr;
    return enabled;
}
// The lines of the picture the video mode displays: DH+1 lines at most, no more than the mode has (PAL 288 a field, NTSC 240; twice
// that interlaced), and fewer when the game moves the display rectangle down. DY counts lines from the top of the frame and the mode's
// first line is `top` (36 PAL, 25 NTSC; doubled interlaced): a rectangle that starts `below` lines under it loses that many lines at
// the bottom of the TV picture. Follows upstream a75fcdd and fe11596 (snuri00/ps2-web-recomp).
// Only the TV modes have those limits: NTSC (2) and PAL (3) of SetGsCrt, and 0 when it was never called. Progressive scan (480p 0x50),
// 1080i, 720p and VGA (the mode values of ps2sdk's graph library) show DH+1 lines whatever DY says, so a game moved to 480p by a
// no-interlacing patch is not cut to half of its height (upstream has this fault).
std::uint32_t shown_lines(std::uint32_t dh, std::uint32_t dy, std::uint64_t smode2) {
    const std::uint32_t mode = hw::crt_mode();
    if (mode != 0u && mode != 2u && mode != 3u) return dh;
    const std::uint32_t scale = (smode2 & 1u) ? 2u : 1u;
    const std::uint32_t lines = (ps2::g_options.pal ? 288u : 240u) * scale;
    const std::uint32_t top = (ps2::g_options.pal ? 36u : 25u) * scale, span = (ps2::g_options.pal ? 256u : 224u) * scale;
    const std::uint32_t below = dy > top ? std::min(dy - top, span) : 0u;
    return std::min({dh, lines, below ? span - below : lines});
}
// Height of the displayed picture in lines. The display rectangle's height DH+1 counts lines of the video frame, and a TV picture
// cannot have more than 576 of them (PAL; NTSC has 480). A game in interlaced field mode (SMODE2 INT=1, FFMD=0) that still asks for
// more (Silent Hill 2 sets 896 for a 448 line picture) counts the lines of both fields: the picture is half of it.
// `crop` is false for circuit 1 of the merged display: its rectangle sits where it sits to land in the picture, so its DY says nothing
// about lines lost at the bottom (Devil May Cry's message strip).
std::uint32_t display_height(std::uint64_t disp, std::uint64_t smode2, bool crop = true) {
    const std::uint32_t magv = (static_cast<std::uint32_t>(disp >> 27) & 3u) + 1;
    std::uint32_t dh = (static_cast<std::uint32_t>(disp >> 44) & 0x7FFu) + 1;
    if ((smode2 & 3u) == 1u && dh / magv > 576) dh /= 2;
    return shown_lines(dh, crop ? static_cast<std::uint32_t>(disp >> 12) & 0x7FFu : 0u, smode2) / magv;
}
// The two read circuits of the display (PMODE bits EN1 and EN2). With both on, the picture is circuit 2's, and circuit 1 shows over its own
// rectangle of it, blended by PMODE's fixed alpha ALP (MMOD set, bits 8-15). Devil May Cry shows its typed message windows this way: a
// 512x32 strip with the text sits at the end of video memory, circuit 1 puts it at the bottom of the picture, ALP is 0xFF (all of circuit 1),
// and nothing else of the picture shows the text. Positions come from DISPLAY1/DISPLAY2 (DX, DY: where the rectangle starts, in video
// clocks and lines, so the offset between the two is the offset in the picture).
// Only that case is merged: ALP 0xFF, SLBG clear (circuit 2 is the base, not the background colour), the same magnification. Other
// blends stay as they were, circuit 2 alone. In particular God of War and Resident Evil 4 turn both circuits on with ALP 0x80 and
// the same picture one line apart: the hardware's anti-flicker filter, a blur that emulators usually leave out as well.
// Source: the PMODE and DISPLAYx register descriptions of the GS user's manual, and what Devil May Cry shows.
DisplayOverlay display_overlay(std::uint64_t pmode, std::uint64_t smode2, std::uint64_t fb1, std::uint64_t disp1, std::uint64_t disp2) {
    DisplayOverlay o;
    if ((pmode & 3u) != 3u || !(pmode & 0x20u) || (pmode & 0x80u) || ((pmode >> 8) & 0xFFu) != 0xFFu) return o;
    const std::uint32_t magh1 = (static_cast<std::uint32_t>(disp1 >> 23) & 0xFu) + 1, magh2 = (static_cast<std::uint32_t>(disp2 >> 23) & 0xFu) + 1;
    const std::uint32_t magv1 = (static_cast<std::uint32_t>(disp1 >> 27) & 3u) + 1, magv2 = (static_cast<std::uint32_t>(disp2 >> 27) & 3u) + 1;
    if (magh1 != magh2 || magv1 != magv2) return o;
    o.width = ((static_cast<std::uint32_t>(disp1 >> 32) & 0xFFFu) + 1) / magh1;
    o.height = display_height(disp1, smode2, false);
    if (!o.width || !o.height || o.width > 2048 || o.height > 2048) return o;
    o.x = (static_cast<std::int32_t>(disp1 & 0xFFFu) - static_cast<std::int32_t>(disp2 & 0xFFFu)) / static_cast<std::int32_t>(magh2);
    o.y = (static_cast<std::int32_t>((disp1 >> 12) & 0x7FFu) - static_cast<std::int32_t>((disp2 >> 12) & 0x7FFu)) / static_cast<std::int32_t>(magv2);
    o.fbp = (static_cast<std::uint32_t>(fb1) & 0x1FFu) * 32;
    o.fbw = static_cast<std::uint32_t>(fb1 >> 9) & 0x3Fu;
    o.psm = static_cast<std::uint32_t>(fb1 >> 15) & 0x1Fu;
    o.dbx = static_cast<std::uint32_t>(fb1 >> 32) & 0x7FFu;
    o.dby = static_cast<std::uint32_t>(fb1 >> 43) & 0x7FFu;
    o.active = true;
    return o;
}
std::uint64_t g_writes[128];
std::vector<std::uint32_t> g_gpu_frame;
bool g_odd_field = false;

struct Transfer {
    bool active = false;
    std::uint32_t x = 0, y = 0;
    std::uint32_t pending_bits = 0, pending = 0;
} g_transfer;

std::uint32_t g_off32[32][64], g_offz32[32][64];
std::uint32_t g_off16[64][64], g_off16s[64][64], g_offz16[64][64], g_offz16s[64][64];
std::uint32_t g_off8[64][128], g_off4[128][128];

const int kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23}, {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
const int kBlockZ32[4][8] = {{24, 25, 28, 29, 8, 9, 12, 13}, {26, 27, 30, 31, 10, 11, 14, 15}, {16, 17, 20, 21, 0, 1, 4, 5}, {18, 19, 22, 23, 2, 3, 6, 7}};
const int kColumn32[2][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}};
const int kBlock16[8][4] = {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15}, {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
const int kBlock16S[8][4] = {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27}, {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
const int kBlockZ16[8][4] = {{24, 26, 16, 18}, {25, 27, 17, 19}, {28, 30, 20, 22}, {29, 31, 21, 23}, {8, 10, 0, 2}, {9, 11, 1, 3}, {12, 14, 4, 6}, {13, 15, 5, 7}};
const int kBlockZ16S[8][4] = {{24, 26, 8, 10}, {25, 27, 9, 11}, {16, 18, 0, 2}, {17, 19, 1, 3}, {28, 30, 12, 14}, {29, 31, 13, 15}, {20, 22, 4, 6}, {21, 23, 5, 7}};
const int kColumn16[2][16] = {{0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27}, {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31}};
const int kColumnWord[2][2][8] = {{{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}}, {{8, 9, 12, 13, 0, 1, 4, 5}, {10, 11, 14, 15, 2, 3, 6, 7}}};

void build_tables() {
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x) {
            const int column = (y & 7) / 2, cy = y & 1, cx = x & 7;
            g_off32[y][x] = static_cast<std::uint32_t>(kBlock32[y / 8][x / 8] * 256 + column * 64 + kColumn32[cy][cx] * 4);
            g_offz32[y][x] = static_cast<std::uint32_t>(kBlockZ32[y / 8][x / 8] * 256 + column * 64 + kColumn32[cy][cx] * 4);
        }
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const int column = (y & 7) / 2, cy = y & 1, cx = x & 15;
            const int inner = column * 64 + kColumn16[cy][cx] * 2;
            g_off16[y][x] = static_cast<std::uint32_t>(kBlock16[y / 8][x / 16] * 256 + inner);
            g_off16s[y][x] = static_cast<std::uint32_t>(kBlock16S[y / 8][x / 16] * 256 + inner);
            g_offz16[y][x] = static_cast<std::uint32_t>(kBlockZ16[y / 8][x / 16] * 256 + inner);
            g_offz16s[y][x] = static_cast<std::uint32_t>(kBlockZ16S[y / 8][x / 16] * 256 + inner);
        }
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 128; ++x) {
            const int block = kBlock32[(y / 16) & 3][(x / 16) & 7];
            int wx = x % 16, wy = y % 16;
            const int column = wy / 4;
            wy %= 4;
            std::uint32_t table = static_cast<std::uint32_t>((wy & 2) >> 1);
            const std::uint32_t byte = static_cast<std::uint32_t>(((wx & 8) >> 2) + ((wy & 2) >> 1));
            table ^= static_cast<std::uint32_t>((y / 4) & 1);
            g_off8[y][x] = static_cast<std::uint32_t>(block * 256 + column * 64 + kColumnWord[table][wy & 1][wx & 7] * 4) + byte;
        }
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x) {
            const int block = kBlock16[(y / 16) & 7][(x / 32) & 3];
            int wx = x % 32, wy = y % 16;
            const int column = wy / 4;
            wy %= 4;
            const std::uint32_t shift = static_cast<std::uint32_t>((wx & 0x18) + ((wy & 2) << 1));
            const std::uint32_t nibble = shift / 4;
            std::uint32_t table = static_cast<std::uint32_t>((wy & 2) >> 1);
            table ^= static_cast<std::uint32_t>(column & 1);
            g_off4[y][x] = static_cast<std::uint32_t>((column * 64 + block * 256 + kColumnWord[table][wy & 1][wx & 7] * 4) * 2) + nibble;
        }
}

std::uint32_t wrap(std::uint32_t a) { return a & (kMemorySize - 1); }

template <typename T>
T get(std::uint32_t a) {
    T v;
    std::memcpy(&v, g_memory + wrap(a), sizeof v);
    return v;
}

template <typename T>
void put(std::uint32_t a, T v) { std::memcpy(g_memory + wrap(a), &v, sizeof v); }

std::uint32_t page_address(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t pw, std::uint32_t ph) {
    const std::uint32_t per_row = std::max<std::uint32_t>(1, bw * 64 / pw);
    return bp * 256 + ((x / pw) + (y / ph) * per_row) * 8192;
}

void raise(std::uint32_t bit) {
    g_csr |= bit;
    if (!(g_imr & (bit << 8))) hw::intc_raise(0);
}

std::uint32_t bits_per_pixel(std::uint32_t psm) {
    switch (psm) {
    case PSMCT24: case PSMZ24: return 24;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
    case PSMT8: return 8;
    case PSMT4: return 4;
    case PSMT8H: return 8;
    case PSMT4HL: case PSMT4HH: return 4;
    default: return 32;
    }
}

struct DownloadKey {
    std::uint64_t buf, pos, reg;
    std::uint32_t offset, qwords;
    bool operator==(const DownloadKey &) const = default;
};

struct CachedDownload {
    DownloadKey key;
    std::vector<std::uint8_t> data;
    std::uint64_t used;
    std::uint64_t frame = 0;  // the frame the game last asked for this rectangle (frames_run)
};

// A cached download stands in for a fresh one only while the game reads the same rectangle every frame or so (the case the cache is
// for: the answer is then one frame old). A read of a rectangle last asked for longer ago than this waits for the real contents:
// Urban Reign reads its pause background once per pause, and the cache gave it the picture of the pause before.
constexpr std::uint64_t kCacheFrames = 2;

std::mutex g_cache_mutex;
std::vector<CachedDownload> g_download_cache;
std::uint64_t g_cache_clock = 0;
DownloadKey g_shadow{};

void remember(const DownloadKey &key, const std::uint8_t *data, std::size_t bytes) {
    const std::uint32_t spsm = static_cast<std::uint32_t>(key.buf >> 24) & 0x3Fu;
    const bool small_depth = (spsm == PSMZ32 || spsm == PSMZ24 || spsm == PSMZ16 || spsm == PSMZ16S) && bytes <= 4096u;
    std::lock_guard lock(g_cache_mutex);
    auto it = std::find_if(g_download_cache.begin(), g_download_cache.end(), [&](const CachedDownload &c) {
        if (c.key == key) return true;
        return small_depth && c.key.buf == key.buf && c.key.reg == key.reg && c.key.offset == key.offset && c.key.qwords == key.qwords;
    });
    if (it == g_download_cache.end()) {
        if (g_download_cache.size() >= 64)
            g_download_cache.erase(std::min_element(g_download_cache.begin(), g_download_cache.end(),
                                                    [](const CachedDownload &a, const CachedDownload &b) { return a.used < b.used; }));
        it = g_download_cache.insert(g_download_cache.end(), CachedDownload{key, {}, 0});
    } else {
        it->key = key;
    }
    it->data.assign(data, data + bytes);
    it->used = ++g_cache_clock;
    it->frame = frames_run();
}

void forget(const DownloadKey &key) {
    std::lock_guard lock(g_cache_mutex);
    std::erase_if(g_download_cache, [&](const CachedDownload &c) { return c.key == key; });
}

// The game's own picture read back to the EE (SO3 reads its frame in 64x416 strips and uploads them again as 64x512 textures for a
// screen effect): a hash of every 8 KB page it read. A texture whose pages are mostly such pages is a copy of the frame, not art:
// the HD texture matcher, its "no HD version" log and the capture dump leave it alone (fismatch::consider).
std::unordered_set<std::uint64_t> g_readback_pages;

std::uint64_t page_hash(std::uint32_t page) {
    const std::uint64_t *w = reinterpret_cast<const std::uint64_t *>(g_memory + static_cast<std::size_t>(page & 511u) * 8192u);
    std::uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 1024; ++i) h = (h ^ w[i]) * 1099511628211ull;
    return h;
}

bool page_uniform(std::uint32_t page) {  // one value all over (cleared or blank): says nothing about where it came from
    const std::uint64_t *w = reinterpret_cast<const std::uint64_t *>(g_memory + static_cast<std::size_t>(page & 511u) * 8192u);
    for (int i = 1; i < 1024; ++i)
        if (w[i] != w[0]) return false;
    return true;
}

void note_readback_pages(std::uint32_t first, std::uint32_t bytes) {
    if (g_readback_pages.size() > 4096) g_readback_pages.clear();  // old frames' pages: no use keeping them
    for (std::uint32_t a = first & ~8191u; a < first + bytes && a < kMemorySize; a += 8192u) {
        if (!page_uniform(a >> 13)) g_readback_pages.insert(page_hash(a >> 13));
    }
}

bool is_frame_copy(std::uint64_t tex0) {
    if (g_readback_pages.empty()) return false;
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    if ((tbp & 31u) != 0) return false;  // not page aligned: its pages cannot equal read-back pages
    const std::uint64_t w = 1ull << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u), h = 1ull << std::min<std::uint64_t>((tex0 >> 30) & 0xFu, 10u);
    const std::uint32_t pages = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u, (w * h * bits_per_pixel(psm) / 8u + 8191u) / 8192u));
    std::uint32_t same = 0, counted = 0;
    for (std::uint32_t i = 0; i < pages && i < 512u; ++i) {
        const std::uint32_t page = (tbp >> 5) + i;
        if (page_uniform(page)) continue;
        ++counted;
        same += g_readback_pages.count(page_hash(page)) ? 1u : 0u;
    }
    return counted > 0 && same * 2 >= counted;
}

#ifdef PS2_GPU
std::vector<std::pair<std::uint32_t, std::uint32_t>> g_seen_ranges;
std::uint32_t g_transfer_serial = 0, g_stale_first = 0, g_stale_bytes = 0;
bool g_transfer_stale = false;

void download_source(const State &s) {
    const std::uint32_t sbp = static_cast<std::uint32_t>(s.bitbltbuf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(s.bitbltbuf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(s.bitbltbuf >> 24) & 0x3Fu;
    const std::uint32_t x = static_cast<std::uint32_t>(s.trxpos) & 0x7FFu, y = static_cast<std::uint32_t>(s.trxpos >> 16) & 0x7FFu;
    const std::uint32_t w = static_cast<std::uint32_t>(s.trxreg) & 0xFFFu, h = static_cast<std::uint32_t>(s.trxreg >> 32) & 0xFFFu;
    const bool half = bits_per_pixel(spsm) == 16;
    const std::uint32_t pw = spsm == PSMT8 || spsm == PSMT4 ? 128 : 64, ph = spsm == PSMT4 ? 128 : spsm == PSMT8 || half ? 64 : 32;
    const std::uint32_t first = page_address(sbp, sbw, x, y, pw, ph);
    const std::uint32_t end = page_address(sbp, sbw, x + w - 1, y + h - 1, pw, ph) + 8192;
    ++g_transfer_serial;
    g_transfer_stale = false;
    if (!w || !h || x + w > 2048 || y + h > 2048 || end > kMemorySize) {
        gpu::download(g_memory);
        return;
    }
    const bool small_depth_probe = (spsm == PSMZ32 || spsm == PSMZ24 || spsm == PSMZ16 || spsm == PSMZ16S) &&
                                   static_cast<std::uint64_t>(w) * h <= 1024u;
    const std::pair<std::uint32_t, std::uint32_t> range{first, end - first};
    if (queue::active() && (small_depth_probe || std::find(g_seen_ranges.begin(), g_seen_ranges.end(), range) != g_seen_ranges.end())) {
        gpu::download_async(g_memory, first, end - first, g_transfer_serial);
        g_transfer_stale = true;
        g_stale_first = first;
        g_stale_bytes = end - first;
        return;
    }
    gpu::download(g_memory, first, end - first);
    note_readback_pages(first, end - first);
    g_seen_ranges.push_back(range);
    if (g_seen_ranges.size() > 64) g_seen_ranges.erase(g_seen_ranges.begin());
}
#endif

void exact_download() {
#ifdef PS2_GPU
    if (!g_transfer_stale) return;
    g_transfer_stale = false;
    if (!gpu::finish_download(g_transfer_serial)) gpu::download(g_memory, g_stale_first, g_stale_bytes);
    note_readback_pages(g_stale_first, g_stale_bytes);
#endif
}

std::uint8_t g_carry[4];
std::size_t g_carried = 0;

// HD texture replacement (PS2_TEX_OVERRIDES) and the texture dump (PS2_TEX_DUMP) name a texture by its own content at draw time:
// a sample of its texels plus the palette entries it uses. SO3 and many games upload textures into shared sheets at an offset, so
// the upload itself cannot name them. While either is on, uploads, local copies and palettes also go to the CPU copy of GS memory.
namespace texhd {
const bool g_on = !os::env("PS2_TEX_DUMP").empty() || (!os::env("PS2_TEX_OVERRIDES").empty() && os::env("PS2_TEX_OVERRIDES") != "0") ||
                  (!os::env("PS2_TEX_OVERRIDE_DIR").empty() && os::env("PS2_TEX_OVERRIDE_DIR") != "0") ||
                  (!os::env("PS2_HD_FONT").empty() && os::env("PS2_HD_FONT") != "0") ||
                  (!os::env("PS2_FIS_HD").empty() && os::env("PS2_FIS_HD") != "0");
std::uint32_t g_generation = 1;  // bumped by every upload and palette load: cached keys are only reused within one generation
const bool g_profile = std::getenv("PS2_TEX_PROFILE") != nullptr;
struct TexProf {
    std::uint64_t feed_ns = 0, target_ns = 0, texhash_ns = 0, bandhash_ns = 0, key_ns = 0, fis_ns = 0, copy_ns = 0, mat_ns = 0;
    std::uint64_t feed_calls = 0, texhash_miss = 0, bandhash_miss = 0, fis_miss = 0, copy_cpu = 0, copy_skip = 0;
    std::uint64_t def_queued = 0, def_dropped = 0, def_mat = 0, def_hit = 0;
} g_prof;
inline std::uint64_t prof_now() {
    return g_profile ? static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) : 0;
}

// Forward declarations for lazy multi-slot upload swizzling (defined right below page tables).
struct DeferredSlot {
    bool active = false;
    bool complete = false;
    bool hashed = false;
    std::uint32_t dsax = 0, dsay = 0, rrw = 0, rrh = 0, total_bytes = 0;
    std::uint64_t lhash = 0;
    std::vector<std::uint8_t> data;
};
struct DeferredGroup {
    bool pending = false;
    bool full_pages = false;
    std::uint32_t dbp = 0, dbw = 0, dpsm = 0;
    std::uint32_t first_page = 0, per_row = 1, page_col0 = 0, page_col1 = 0, page_row0 = 0, page_row1 = 0;
    int num_slots = 0;
    DeferredSlot slots[8];
};
struct LastMat {
    std::uint32_t dbp = 0, first_page = 0, per_row = 1, page_cols = 0, page_rows = 0;
    bool full_pages = false;
    std::uint64_t ukey = 0;
    std::uint64_t mem_gen = 0;
};
std::unordered_map<std::uint32_t, DeferredGroup> g_deferred;
ps2::AgingMap<std::uint64_t, std::uint64_t> g_linear_to_texhash(16384);   // aging_map.hpp: no clear() cliff at the limit
ps2::AgingMap<std::uint64_t, std::uint64_t> g_linear_to_bandhash(32768);
std::int32_t g_page_owner[512];
std::uint32_t g_mem_version[512];
std::uint64_t g_mem_gen = 1;
LastMat g_last_mat;
std::int32_t g_active_def_dbp = -1;
int g_active_def_slot = 0;
bool g_owner_inited = false;
void init_owners();
void reset_deferred();
std::uint64_t ensure_slot_hash(DeferredSlot &s);
void materialize_dbp(std::uint32_t dbp);
void flush_page(std::uint32_t page);
void flush_rect_pages(std::uint32_t bp, std::uint32_t bw, std::uint32_t psm, std::uint32_t x0, std::uint32_t y0, std::uint32_t rrw, std::uint32_t rrh);
void flush_tex0_pages(std::uint64_t tex0);
void flush_all_deferred();

std::uint64_t mix64(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xBF58476D1CE4E5B9ull;
}

std::uint32_t pages_signature(std::uint64_t tex0);  // below, with the page tables
std::uint64_t pages_content_hash(std::uint64_t tex0);

// Every texel of the texture, hashed: a sheet the game fills piece by piece must not keep one name while it changes. Cached per
// (base, buffer width, format, size) and only recomputed when one of its pages was written since (pages_signature).
// A 2nd-level cache keyed by (shape, pages_content_hash) avoids re-hashing swizzled texels when identical textures are re-uploaded.
std::uint64_t texels_hash(std::uint64_t tex0) {
    struct Entry { std::uint32_t signature; std::uint64_t hash; };
    static ps2::AgingMap<std::uint64_t, Entry> cache(8192);
    static ps2::AgingMap<std::uint64_t, std::uint64_t> content_cache(8192);
    const std::uint64_t shape = tex0 & 0x3FFFFFFFFull;  // TBP, TBW, PSM, TW, TH
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((tex0 >> 14) & 0x3Fu);
    const std::uint32_t psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const std::uint32_t w = 1u << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u), h = 1u << std::min<std::uint64_t>((tex0 >> 30) & 0xFu, 10u);
    init_owners();
    std::uint64_t pending_ukey = 0;
    const std::uint32_t npages = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u, (static_cast<std::uint64_t>(w) * h * bits_per_pixel(psm) / 8u + 8191u) / 8192u)) + ((tbp & 31u) ? 1u : 0u);
    std::int32_t sole_owner = -1;
    bool single_owner = true, all_covered = true;
    for (std::uint32_t i = 0; i < npages && i < 512u; ++i) {
        const std::int32_t ow = g_page_owner[((tbp >> 5) + i) & 511u];
        if (ow < 0) {
            all_covered = false;
        } else if (sole_owner < 0) {
            sole_owner = ow;
        } else if (sole_owner != ow) {
            single_owner = false;
            break;
        }
    }
    if (single_owner && sole_owner >= 0) {
        auto dit = g_deferred.find(static_cast<std::uint32_t>(sole_owner));
        if (dit != g_deferred.end() && dit->second.pending) {
            DeferredGroup &g = dit->second;
            bool all_complete = g.num_slots > 0;
            for (int si = 0; si < g.num_slots; ++si)
                if (!g.slots[si].active || !g.slots[si].complete) all_complete = false;
            if (all_complete) {
                std::uint64_t key = 0;
                const bool exact_single = g.num_slots == 1 && g.slots[0].dsax == 0 && g.slots[0].dsay == 0 &&
                                          g.dbp == tbp && g.dbw == tbw && g.dpsm == psm && g.slots[0].rrw == w && g.slots[0].rrh == h;
                if (all_covered && (g.full_pages || exact_single)) {
                    const std::uint64_t sh = ensure_slot_hash(g.slots[0]);
                    const std::uint64_t gmeta = (static_cast<std::uint64_t>(g.dbp) << 40) | (static_cast<std::uint64_t>(g.dbw) << 32) |
                                                (static_cast<std::uint64_t>(g.dpsm) << 24) | (static_cast<std::uint64_t>(g.slots[0].rrw) << 12) | g.slots[0].rrh;
                    key = mix64(mix64(shape, gmeta), sh);
                } else {
                    // Composite key: exact underlying g_memory page contents + sorted disjoint pending slots
                    std::uint64_t hcomp = mix64(shape, pages_content_hash(tex0));
                    hcomp = mix64(hcomp, (static_cast<std::uint64_t>(g.dbp) << 16) | (g.dbw << 8) | g.dpsm);
                    int order[8] = {0, 1, 2, 3, 4, 5, 6, 7};
                    for (int a = 0; a < g.num_slots; ++a)
                        for (int b = a + 1; b < g.num_slots; ++b) {
                            const std::uint32_t ka = (g.slots[order[a]].dsay << 12) | g.slots[order[a]].dsax;
                            const std::uint32_t kb = (g.slots[order[b]].dsay << 12) | g.slots[order[b]].dsax;
                            if (kb < ka) std::swap(order[a], order[b]);
                        }
                    for (int si = 0; si < g.num_slots; ++si) {
                        DeferredSlot &sl = g.slots[order[si]];
                        const std::uint64_t rect = (static_cast<std::uint64_t>(sl.dsax) << 36) | (static_cast<std::uint64_t>(sl.dsay) << 24) |
                                                   (static_cast<std::uint64_t>(sl.rrw) << 12) | sl.rrh;
                        hcomp = mix64(mix64(hcomp, rect), ensure_slot_hash(sl));
                    }
                    key = hcomp | 1ull;
                }
                if (const std::uint64_t *lit = g_linear_to_texhash.find(key)) {
                    if (g_profile) ++g_prof.def_hit;
                    return *lit;
                }
                pending_ukey = key;
                materialize_dbp(static_cast<std::uint32_t>(sole_owner));
            }
        }
    }
    flush_tex0_pages(tex0);
    const std::uint32_t signature = pages_signature(tex0);
    if (const Entry *it = cache.find(shape); it && it->signature == signature) {
        if (pending_ukey) g_linear_to_texhash.put(pending_ukey, it->hash);
        return it->hash;
    }
    const std::uint64_t ckey = mix64(shape, pages_content_hash(tex0));
    if (const std::uint64_t *cit = content_cache.find(ckey)) {
        const std::uint64_t found = *cit;
        cache.put(shape, {signature, found});
        if (pending_ukey) g_linear_to_texhash.put(pending_ukey, found);
        return found;
    }
    const std::uint64_t t0 = prof_now();
    std::uint64_t hash = mix64(0x9E3779B97F4A7C15ull, shape >> 20);  // format and size, not the address
    for (std::uint32_t y = 0; y < h; ++y) {
        std::uint64_t row = 0;
        for (std::uint32_t x = 0; x < w; ++x) row = row * 1099511628211ull + read_pixel(psm, tbp, tbw, x, y) + 1u;
        hash = mix64(hash, row);
    }
    cache.put(shape, {signature, hash});
    content_cache.put(ckey, hash);
    if (pending_ukey) g_linear_to_texhash.put(pending_ukey, hash);
    if (g_profile) {
        const std::uint64_t dt = prof_now() - t0;
        g_prof.texhash_ns += dt; ++g_prof.texhash_miss;
        if (dt > 10000000ull)
            std::fprintf(stderr, "[texprof] slow hash %.1f ms: tbp %u tbw %u psm %u %ux%u frame %llu\n", dt / 1e6, tbp, tbw, psm, w, h,
                         static_cast<unsigned long long>(frame_count()));
    }
    return hash;
}

std::uint64_t key_of(const State &s, std::uint64_t tex0) {
    std::uint64_t h = texels_hash(tex0);
    const std::uint32_t psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    if (psm == PSMT8 || psm == PSMT8H) {
        for (std::uint32_t i = 0; i < 256; ++i) h = mix64(h, s.clut[i]);
    } else if (psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH) {
        const std::uint32_t csa = static_cast<std::uint32_t>((tex0 >> 56) & 0x1Fu);
        for (std::uint32_t i = 0; i < 16; ++i) h = mix64(h, s.clut[((csa & 15u) * 16u + i) & 511u]);
    }
    return h < 2 ? h + 2 : h;  // 0 and 1 mean "no key" to the loader
}

// Which 8 KB pages of GS memory were last drawn into (frame or depth buffer) rather than uploaded. A texture on such a page is a
// render target: its picture lives on the GPU only, the CPU copy is stale, so it is neither named, dumped nor replaced.
bool g_drawn[512];
std::uint32_t g_page_version[512];  // bumped whenever an upload or a local copy writes the page: a texture is hashed again only then
std::uint32_t g_copy_epoch = 0;     // kept for full-state resets; local copies now dirty only their destination pages

void page_rect_of(std::uint32_t psm, std::uint32_t &pw, std::uint32_t &ph) {
    pw = 64;
    ph = 32;
    if (psm == PSMCT16 || psm == PSMCT16S || psm == PSMZ16 || psm == PSMZ16S) ph = 64;
    else if (psm == PSMT8) pw = 128, ph = 64;
    else if (psm == PSMT4) pw = 128, ph = 128;
}

void flush_local_copy_pages() {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!rrw || !rrh) return;
    const auto flush_rect = [&](std::uint32_t bp, std::uint32_t bw, std::uint32_t psm, std::uint32_t x0, std::uint32_t y0) {
        std::uint32_t pw, ph;
        page_rect_of(psm, pw, ph);
        const std::uint32_t per_row = std::max(1u, bw * 64u / pw);
        const std::uint32_t base = bp >> 5;
        const std::uint32_t py0 = y0 / ph, py1 = (y0 + rrh - 1u) / ph;
        const std::uint32_t px0 = x0 / pw, px1 = (x0 + rrw - 1u) / pw;
        for (std::uint32_t py = py0; py <= py1; ++py)
            for (std::uint32_t px = px0; px <= px1; ++px)
                flush_page((base + py * per_row + px) & 511u);
    };
    flush_rect(static_cast<std::uint32_t>(buf) & 0x3FFFu, static_cast<std::uint32_t>(buf >> 16) & 0x3Fu, static_cast<std::uint32_t>(buf >> 24) & 0x3Fu,
               static_cast<std::uint32_t>(pos) & 0x7FFu, static_cast<std::uint32_t>(pos >> 16) & 0x7FFu);
    flush_rect(static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, static_cast<std::uint32_t>(buf >> 48) & 0x3Fu, static_cast<std::uint32_t>(buf >> 56) & 0x3Fu,
               static_cast<std::uint32_t>(pos >> 32) & 0x7FFu, static_cast<std::uint32_t>(pos >> 48) & 0x7FFu);
}

bool local_copy_source_is_rt() {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    if (spsm == PSMT8H || spsm == PSMT4HL || spsm == PSMT4HH) return false;
    const std::uint32_t x0 = static_cast<std::uint32_t>(pos) & 0x7FFu, y0 = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!rrw || !rrh) return true;
    std::uint32_t pw, ph;
    page_rect_of(spsm, pw, ph);
    const std::uint32_t per_row = std::max(1u, sbw * 64u / pw);
    const std::uint32_t base = sbp >> 5;
    for (std::uint32_t py = y0 / ph; py <= (y0 + rrh - 1u) / ph; ++py)
        for (std::uint32_t px = x0 / pw; px <= (x0 + rrw - 1u) / pw; ++px)
            if (g_drawn[(base + py * per_row + px) & 511u]) return true;
    return false;
}

void note_local_copy_pages(bool copied_cpu_tex) {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu;
    const std::uint32_t dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    const std::uint32_t x0 = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu, y0 = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!rrw || !rrh) return;
    std::uint32_t pw, ph;
    page_rect_of(dpsm, pw, ph);
    const std::uint32_t per_row = std::max(1u, dbw * 64u / pw);
    const std::uint32_t base = dbp >> 5;
    bool changed = false;
    for (std::uint32_t py = y0 / ph; py <= (y0 + rrh - 1u) / ph; ++py)
        for (std::uint32_t px = x0 / pw; px <= (x0 + rrw - 1u) / pw; ++px) {
            const std::uint32_t page = (base + py * per_row + px) & 511u;
            const bool want_drawn = !copied_cpu_tex;
            if (copied_cpu_tex) {
                g_drawn[page] = false;
                ++g_page_version[page];
                ++g_mem_version[page];
                changed = true;
            } else if (!g_drawn[page]) {
                g_drawn[page] = want_drawn;
                ++g_page_version[page];
                changed = true;
            }
        }
    if (copied_cpu_tex && changed) ++g_mem_gen;
    if (changed) ++g_generation;
}

// Marks the pages this shape's bounding box covers in the frame buffer (and the depth buffer when it is written): the shape's own
// corners, not the scissor, so a small offscreen target does not mark the texture sheets next to it.
void note_target(const Context &c, const Vertex *v, int count) {
    if (count <= 0) return;
    const bool zwrite = ((c.test >> 16) & 1u) && !((c.zbuf >> 32) & 1u);
    static std::uint32_t s_all_gen = 0;
    static std::uint64_t s_all_frame = 0, s_all_zbuf = 0, s_all_scissor = 0;
    static bool s_all_zw = false, s_all_valid = false;
    if (s_all_valid && s_all_gen == g_generation && s_all_frame == c.frame && s_all_scissor == c.scissor &&
        s_all_zw == zwrite && (!zwrite || s_all_zbuf == c.zbuf)) return;
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (int i = 0; i < count; ++i) {
        const int x = (static_cast<int>(v[i].x & 0xFFFFu) - ofx) >> 4, y = (static_cast<int>(v[i].y & 0xFFFFu) - ofy) >> 4;
        x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
    }
    // the right and bottom edges are not drawn (the GS fills pixels whose centre lies inside, top-left rule)
    if (x1 > x0) --x1;
    if (y1 > y0) --y1;
    const int sx0 = static_cast<int>(c.scissor & 0x7FFu), sx1 = static_cast<int>((c.scissor >> 16) & 0x7FFu);
    const int sy0 = static_cast<int>((c.scissor >> 32) & 0x7FFu), sy1 = static_cast<int>((c.scissor >> 48) & 0x7FFu);
    x0 = std::max(x0, sx0); x1 = std::min(x1, sx1); y0 = std::max(y0, sy0); y1 = std::min(y1, sy1);
    if (x0 > x1 || y0 > y1) return;
    const auto mark_rect = [&](std::uint32_t base, std::uint32_t bw, bool sixteen) {
        const int pw = 64, ph = sixteen ? 64 : 32;
        for (int py = y0 / ph; py <= y1 / ph; ++py)
            for (int px = x0 / pw; px <= x1 / pw && px < static_cast<int>(std::max(1u, bw)); ++px)
            {
                const std::uint32_t page = (base + static_cast<std::uint32_t>(py) * std::max(1u, bw) + static_cast<std::uint32_t>(px)) & 511u;
                static const bool kTexDebug = std::getenv("PS2_TEX_DEBUG") != nullptr;
                if (page == 32u && !g_drawn[32] && kTexDebug) {
                    static unsigned shown = 0;
                    if (shown++ < 12)
                        std::fprintf(stderr, "[texhd] page 32 drawn by base %u bw %u (frame %016llX zbuf %016llX test %016llX) box %d,%d-%d,%d\n", base, bw,
                                     static_cast<unsigned long long>(c.frame), static_cast<unsigned long long>(c.zbuf), static_cast<unsigned long long>(c.test), x0, y0, x1, y1);
                }
                if (!g_drawn[page]) {
                    g_drawn[page] = true;
                    ++g_generation;
                }
            }
    };
    const std::uint32_t fbw = static_cast<std::uint32_t>((c.frame >> 16) & 0x3Fu), fpsm = static_cast<std::uint32_t>((c.frame >> 24) & 0x3Fu);
    const std::uint32_t fbp = static_cast<std::uint32_t>(c.frame & 0x1FFu);
    const bool f16 = fpsm == PSMCT16 || fpsm == PSMCT16S;
    mark_rect(fbp, fbw, f16);
    const std::uint32_t zbp = static_cast<std::uint32_t>(c.zbuf & 0x1FFu);
    const std::uint32_t zpsm = static_cast<std::uint32_t>((c.zbuf >> 24) & 0xFu) | 0x30u;
    const bool z16 = zpsm == PSMZ16 || zpsm == PSMZ16S;
    if (zwrite) mark_rect(zbp, fbw, z16);
    // If every page inside the scissor rect is already marked drawn, skip per-primitive bounds work until g_generation or target changes.
    if (sx0 <= sx1 && sy0 <= sy1) {
        const auto all_marked = [&](std::uint32_t base, std::uint32_t bw, bool sixteen) {
            const int ph = sixteen ? 64 : 32;
            const std::uint32_t stride = std::max(1u, bw);
            for (int py = sy0 / ph; py <= sy1 / ph; ++py)
                for (int px = sx0 / 64; px <= sx1 / 64 && px < static_cast<int>(stride); ++px)
                    if (!g_drawn[(base + static_cast<std::uint32_t>(py) * stride + static_cast<std::uint32_t>(px)) & 511u]) return false;
            return true;
        };
        if (all_marked(fbp, fbw, f16) && (!zwrite || all_marked(zbp, fbw, z16))) {
            s_all_gen = g_generation;
            s_all_frame = c.frame;
            s_all_zbuf = c.zbuf;
            s_all_scissor = c.scissor;
            s_all_zw = zwrite;
            s_all_valid = true;
        }
    }
}

// The first chunk of a host-to-local transfer: the pages its rectangle covers hold uploaded data again (not drawn), at a new version.
void note_upload_pages() {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu;
    const std::uint32_t psm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    const std::uint32_t x0 = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu, y0 = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg & 0xFFFu), rrh = static_cast<std::uint32_t>((reg >> 32) & 0xFFFu);
    if (!rrw || !rrh) return;
    // page size in pixels per format (GS manual): 32-bit 64x32, 16-bit 64x64, 8-bit 128x64, 4-bit 128x128
    std::uint32_t pw = 64, ph = 32;
    if (psm == PSMCT16 || psm == PSMCT16S || psm == PSMZ16 || psm == PSMZ16S) ph = 64;
    else if (psm == PSMT8) pw = 128, ph = 64;
    else if (psm == PSMT4) pw = 128, ph = 128;
    const std::uint32_t per_row = std::max(1u, dbw * 64u / pw);
    for (std::uint32_t py = y0 / ph; py <= (y0 + rrh - 1u) / ph; ++py)
        for (std::uint32_t px = x0 / pw; px <= (x0 + rrw - 1u) / pw; ++px) {
            const std::uint32_t page = ((dbp >> 5) + py * per_row + px) & 511u;
            g_drawn[page] = false;
            ++g_page_version[page];
            ++g_mem_version[page];
        }
    ++g_mem_gen;
}

std::uint32_t g_page_hash_ver[512];
std::uint64_t g_page_hash[512];

std::uint64_t page_content_hash(std::uint32_t page) {
    const std::uint32_t ver = (g_mem_version[page] + 1u) ^ (g_copy_epoch * 2654435761u);
    if (g_page_hash_ver[page] == ver && ver != 0) return g_page_hash[page];
    const std::uint8_t *base = g_memory + static_cast<std::size_t>(page) * 8192u;
    std::uint64_t h0 = 0x9E3779B97F4A7C15ull, h1 = 0x51ED270B27C5A2C1ull, h2 = 0xC2B2AE3D27D4EB4Full, h3 = 0x165667B19E3779F9ull;
    for (std::size_t i = 0; i < 8192u; i += 32) {
        std::uint64_t w0, w1, w2, w3;
        std::memcpy(&w0, base + i, 8);
        std::memcpy(&w1, base + i + 8, 8);
        std::memcpy(&w2, base + i + 16, 8);
        std::memcpy(&w3, base + i + 24, 8);
        h0 = (h0 ^ w0) * 0xBF58476D1CE4E5B9ull;
        h1 = (h1 ^ w1) * 0x94D049BB133111EBull;
        h2 = (h2 ^ w2) * 0xBF58476D1CE4E5B9ull;
        h3 = (h3 ^ w3) * 0x94D049BB133111EBull;
    }
    const std::uint64_t h = mix64(mix64(h0, h1), mix64(h2, h3));
    g_page_hash_ver[page] = ver;
    g_page_hash[page] = h;
    return h;
}

std::uint64_t pages_content_hash(std::uint64_t tex0) {
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const std::uint64_t w = 1ull << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u), h = 1ull << std::min<std::uint64_t>((tex0 >> 30) & 0xFu, 10u);
    const std::uint32_t pages = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u, (w * h * bits_per_pixel(psm) / 8u + 8191u) / 8192u));
    std::uint64_t ch = 0x51ED270B27C5A2C1ull;
    for (std::uint32_t i = 0; i < pages && i < 512u; ++i) ch = mix64(ch, page_content_hash(((tbp >> 5) + i) & 511u));
    return ch;
}

std::uint32_t pages_signature(std::uint64_t tex0) {
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const std::uint64_t w = 1ull << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u), h = 1ull << std::min<std::uint64_t>((tex0 >> 30) & 0xFu, 10u);
    const std::uint32_t pages = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u, (w * h * bits_per_pixel(psm) / 8u + 8191u) / 8192u));
    std::uint32_t sig = g_copy_epoch * 2654435761u;
    for (std::uint32_t i = 0; i < pages && i < 512u; ++i) sig = sig * 31u + g_page_version[((tbp >> 5) + i) & 511u];
    return sig;
}

// Big sheets (512+ texels on a side) mix fixed art with areas the game keeps rewriting (SO3: the font at the top of a 1024x1024
// sheet whose bottom streams), so the whole sheet never keeps one content. Such a texture is named by the 64-row bands a shape
// actually reads: every text shape then has the same name while the font rows stay the same, whatever the rest of the sheet does.
constexpr std::uint32_t kBandRows = 64;

void band_pages(std::uint64_t tex0, std::uint32_t band, std::uint32_t &first_row, std::uint32_t &rows, std::uint32_t &per_row,
                std::uint32_t &cols, std::uint32_t &base) {
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((tex0 >> 14) & 0x3Fu);
    const std::uint32_t psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu), w = 1u << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u);
    std::uint32_t pw = 64, ph = 32;
    if (psm == PSMCT16 || psm == PSMCT16S) ph = 64;
    else if (psm == PSMT8) pw = 128, ph = 64;
    else if (psm == PSMT4) pw = 128, ph = 128;
    per_row = std::max(1u, tbw * 64u / pw);
    cols = std::min(per_row, (w + pw - 1u) / pw);
    first_row = band * kBandRows / ph;
    rows = std::max(1u, kBandRows / ph);
    base = tbp >> 5;
}

std::uint64_t band_hash(std::uint64_t tex0, std::uint32_t band) {
    struct Entry { std::uint32_t signature; std::uint64_t hash; };
    static ps2::AgingMap<std::uint64_t, Entry> cache(16384);
    static ps2::AgingMap<std::uint64_t, std::uint64_t> content_cache(16384);
    const std::uint64_t shape = tex0 & 0x3FFFFFFFFull;
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((tex0 >> 14) & 0x3Fu);
    const std::uint32_t psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const std::uint32_t w = 1u << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u), h = 1u << std::min<std::uint64_t>((tex0 >> 30) & 0xFu, 10u);
    std::uint32_t first_row, rows, per_row, cols, base;
    band_pages(tex0, band, first_row, rows, per_row, cols, base);
    const std::uint32_t extra_col = (tbp & 31u) ? 1u : 0u;
    init_owners();
    std::uint64_t pending_bkey = 0;
    std::int32_t sole_owner = -1;
    bool single_owner = true, all_covered = true;
    for (std::uint32_t r = first_row; r < first_row + rows && single_owner; ++r)
        for (std::uint32_t c = 0; c < cols + extra_col; ++c) {
            const std::int32_t ow = g_page_owner[(base + r * per_row + c) & 511u];
            if (ow < 0) all_covered = false;
            else if (sole_owner < 0) sole_owner = ow;
            else if (sole_owner != ow) { single_owner = false; break; }
        }
    if (single_owner && sole_owner >= 0 && all_covered) {
        auto dit = g_deferred.find(static_cast<std::uint32_t>(sole_owner));
        if (dit != g_deferred.end() && dit->second.pending && dit->second.num_slots == 1 && dit->second.slots[0].complete) {
            DeferredGroup &g = dit->second;
            const bool exact_single = g.slots[0].dsax == 0 && g.slots[0].dsay == 0 &&
                                      g.dbp == tbp && g.dbw == tbw && g.dpsm == psm && g.slots[0].rrw == w && g.slots[0].rrh == h;
            if (g.full_pages || exact_single) {
                const std::uint64_t sh = ensure_slot_hash(g.slots[0]);
                const std::uint64_t gmeta = (static_cast<std::uint64_t>(g.dbp) << 40) | (static_cast<std::uint64_t>(g.dbw) << 32) |
                                            (static_cast<std::uint64_t>(g.dpsm) << 24) | (static_cast<std::uint64_t>(g.slots[0].rrw) << 12) | g.slots[0].rrh;
                const std::uint64_t ukey = mix64(gmeta, sh);
                const std::uint64_t bk = mix64(mix64(ukey, shape), band);
                if (const std::uint64_t *lit = g_linear_to_bandhash.find(bk)) {
                    if (g_profile) ++g_prof.def_hit;
                    return *lit;
                }
                pending_bkey = bk;
                materialize_dbp(static_cast<std::uint32_t>(sole_owner));
            }
        }
    } else if (sole_owner < 0 && g_last_mat.mem_gen == g_mem_gen && g_last_mat.full_pages) {
        // Same frame right after band 0 materialized a full_pages upload: record remaining bands on frame 1!
        bool in_last = true;
        for (std::uint32_t r = first_row; r < first_row + rows && in_last; ++r)
            for (std::uint32_t c = 0; c < cols + extra_col; ++c) {
                const std::uint32_t p = (base + r * per_row + c) & 511u;
                const std::uint32_t rel = (p - g_last_mat.first_page) & 511u;
                const std::uint32_t ly = rel / g_last_mat.per_row, lx = rel % g_last_mat.per_row;
                if (ly >= g_last_mat.page_rows || lx >= g_last_mat.page_cols) { in_last = false; break; }
            }
        if (in_last) pending_bkey = mix64(mix64(g_last_mat.ukey, shape), band);
    }
    for (std::uint32_t r = first_row; r < first_row + rows; ++r)
        for (std::uint32_t c = 0; c < cols + extra_col; ++c) flush_page((base + r * per_row + c) & 511u);
    std::uint32_t sig = g_copy_epoch * 2654435761u;
    for (std::uint32_t r = first_row; r < first_row + rows; ++r)
        for (std::uint32_t c = 0; c < cols; ++c) sig = sig * 31u + g_page_version[(base + r * per_row + c) & 511u];
    const std::uint64_t id = (tex0 & 0x3FFFFFFFFull) * 64u + band;
    if (const Entry *it = cache.find(id); it && it->signature == sig) {
        if (pending_bkey) g_linear_to_bandhash.put(pending_bkey, it->hash);
        return it->hash;
    }
    std::uint64_t ch = id;
    for (std::uint32_t r = first_row; r < first_row + rows; ++r)
        for (std::uint32_t c = 0; c < cols; ++c) ch = mix64(ch, page_content_hash((base + r * per_row + c) & 511u));
    if (const std::uint64_t *cit = content_cache.find(ch)) {
        const std::uint64_t found = *cit;
        cache.put(id, {sig, found});
        if (pending_bkey) g_linear_to_bandhash.put(pending_bkey, found);
        return found;
    }
    const std::uint64_t t0 = prof_now();
    std::uint64_t hash = mix64(0x51ED270B27C5A2C1ull + band, (tex0 & 0x3FFFFFFFFull) >> 20);
    for (std::uint32_t y = band * kBandRows; y < std::min(h, (band + 1) * kBandRows); ++y) {
        std::uint64_t row = 0;
        for (std::uint32_t x = 0; x < w; ++x) row = row * 1099511628211ull + read_pixel(psm, tbp, tbw, x, y) + 1u;
        hash = mix64(hash, row);
    }
    cache.put(id, {sig, hash});
    content_cache.put(ch, hash);
    if (pending_bkey) g_linear_to_bandhash.put(pending_bkey, hash);
    if (g_profile) { g_prof.bandhash_ns += prof_now() - t0; ++g_prof.bandhash_miss; }
    return hash;
}

bool band_drawn(std::uint64_t tex0, std::uint32_t band) {
    std::uint32_t first_row, rows, per_row, cols, base;
    band_pages(tex0, band, first_row, rows, per_row, cols, base);
    for (std::uint32_t r = first_row; r < first_row + rows; ++r)
        for (std::uint32_t c = 0; c < cols; ++c)
            if (g_drawn[(base + r * per_row + c) & 511u]) return true;
    return false;
}

// The key of the bands [lo, hi] of a big sheet plus the palette; 1 ("no key") when one of them was drawn into.
// Cached in a direct-mapped table keyed by (tex0, lo, hi, g_generation) so character triangles don't re-hash 256 CLUT entries per primitive.
std::uint64_t region_key(const State &s, std::uint64_t tex0, std::uint32_t lo, std::uint32_t hi) {
    struct RegionCacheEntry {
        std::uint64_t tex0 = 0, key = 0;
        std::uint32_t gen = 0xFFFFFFFFu, lohi = 0;
    };
    static RegionCacheEntry rcache[256];
    const std::uint32_t lohi = (lo << 8) | hi;
    const std::size_t slot = ((tex0 ^ (tex0 >> 14) ^ (tex0 >> 28)) ^ lohi) & 255u;
    if (rcache[slot].gen == g_generation && rcache[slot].tex0 == tex0 && rcache[slot].lohi == lohi) return rcache[slot].key;

    const std::uint32_t psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const bool hibits = psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH;
    std::uint64_t h = mix64(0xC2B2AE3D27D4EB4Full, lohi);
    for (std::uint32_t b = lo; b <= hi; ++b) {
        if (!hibits && band_drawn(tex0, b)) {
            rcache[slot] = {tex0, 1ull, g_generation, lohi};
            return 1ull;
        }
        h = mix64(h, band_hash(tex0, b));
    }
    if (psm == PSMT8 || psm == PSMT8H) {
        for (std::uint32_t i = 0; i < 256; ++i) h = mix64(h, s.clut[i]);
    } else if (psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH) {
        const std::uint32_t csa = static_cast<std::uint32_t>((tex0 >> 56) & 0x1Fu);
        for (std::uint32_t i = 0; i < 16; ++i) h = mix64(h, s.clut[((csa & 15u) * 16u + i) & 511u]);
    }
    const std::uint64_t res = h < 2 ? h + 2 : h;
    rcache[slot] = {tex0, res, g_generation, lohi};
    return res;
}

bool is_render_target(std::uint64_t tex0) {
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    // T8H/T4HL/T4HH live in the top 8 or 4 bits of 32-bit pixels, the bits a 24-bit colour or depth buffer never writes: games
    // (SO3's UI sheet) keep textures inside their Z24 buffer this way, so drawing there does not make them render targets.
    if (psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH) return false;
    const std::uint64_t w = 1ull << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u), h = 1ull << std::min<std::uint64_t>((tex0 >> 30) & 0xFu, 10u);
    const std::uint32_t pages = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u, (w * h * bits_per_pixel(psm) / 8u + 8191u) / 8192u));
    static const bool kTexDebug = std::getenv("PS2_TEX_DEBUG") != nullptr;
    for (std::uint32_t i = 0; i < pages && i < 512u; ++i)
        if (g_drawn[((tbp >> 5) + i) & 511u]) {
            if (kTexDebug) {
                static std::unordered_set<std::uint64_t> told;
                if (told.insert(tex0 & 0x3FFFFFFFFFull).second) std::fprintf(stderr, "[texhd] render target: tex0 %016llX tbp %u (page %u) pages %u, drawn page %u\n", static_cast<unsigned long long>(tex0), tbp, tbp >> 5, pages, ((tbp >> 5) + i) & 511u);
            }
            return true;
        }
    return false;
}

// The key of the texture the next shape uses, cached in a 256-slot direct-mapped table within one generation.
// Also caches is_render_target(tex0) so textured draws don't rescan up to 512 pages per primitive.
std::uint64_t current_key(const State &s, std::uint64_t tex0) {
    struct KeyCacheEntry {
        std::uint64_t tex0 = 0, key = 0;
        std::uint32_t gen = 0xFFFFFFFFu;
    };
    static KeyCacheEntry kcache[256];
    const std::size_t slot = (tex0 ^ (tex0 >> 14) ^ (tex0 >> 28)) & 255u;
    if (kcache[slot].gen == g_generation && kcache[slot].tex0 == tex0) return kcache[slot].key;
    const std::uint64_t k = is_render_target(tex0) ? 1ull : key_of(s, tex0);
    kcache[slot] = {tex0, k, g_generation};
    return k;
}
}  // namespace texhd

void swizzle_linear_chunk(std::uint32_t dbp, std::uint32_t dbw, std::uint32_t dpsm, std::uint32_t dsax, std::uint32_t dsay,
                          std::uint32_t rrw, std::uint32_t rrh, const std::uint8_t *data, std::size_t bytes,
                          std::uint32_t &tx, std::uint32_t &ty, bool &active) {
    const std::uint32_t bits = bits_per_pixel(dpsm);
    const auto put = [&](std::uint32_t v) {
        write_pixel(dpsm, dbp, dbw, (dsax + tx) & 0x7FFu, (dsay + ty) & 0x7FFu, v);
        if (++tx >= rrw) {
            tx = 0;
            if (++ty >= rrh) active = false;
        }
    };
    if (dpsm == PSMT8) {
        const std::uint32_t per_row = std::max<std::uint32_t>(1u, dbw >> 1);
        const std::uint32_t bp_bytes = dbp * 256u;
        std::size_t i = 0;
        while (i < bytes && active) {
            const std::uint32_t span = static_cast<std::uint32_t>(std::min<std::size_t>(bytes - i, rrw - tx));
            const std::uint32_t y = (dsay + ty) & 0x7FFu;
            const std::uint32_t row_base = bp_bytes + ((y >> 6) * per_row) * 8192u;
            const std::uint32_t *off_row = g_off8[y & 63u];
            const std::uint8_t *src_p = data + i;
            for (std::uint32_t k = 0; k < span; ++k) {
                const std::uint32_t x = (dsax + tx + k) & 0x7FFu;
                g_memory[(row_base + ((x >> 7) << 13) + off_row[x & 127u]) & (kMemorySize - 1u)] = src_p[k];
            }
            i += span;
            tx += span;
            if (tx >= rrw) { tx = 0; if (++ty >= rrh) active = false; }
        }
    } else if (dpsm == PSMCT32) {
        const std::uint32_t per_row = std::max<std::uint32_t>(1u, dbw);
        const std::uint32_t bp_bytes = dbp * 256u;
        std::size_t i = 0;
        while (i + 4 <= bytes && active) {
            const std::uint32_t span = static_cast<std::uint32_t>(std::min<std::size_t>((bytes - i) >> 2, rrw - tx));
            const std::uint32_t y = (dsay + ty) & 0x7FFu;
            const std::uint32_t row_base = bp_bytes + ((y >> 5) * per_row) * 8192u;
            const std::uint32_t *off_row = g_off32[y & 31u];
            const std::uint8_t *src_p = data + i;
            const std::uint32_t x_start = (dsax + tx) & 0x7FFu;
            if (((x_start) >> 6) == ((x_start + span - 1u) >> 6) && (x_start + span <= 0x800u)) {
                const std::uint32_t page_base = (row_base + ((x_start >> 6) << 13)) & (kMemorySize - 1u);
                const std::uint32_t *off_p = off_row + (x_start & 63u);
                std::uint8_t *dst_page = g_memory + page_base;
                for (std::uint32_t k = 0; k < span; ++k) std::memcpy(dst_page + off_p[k], src_p + (k << 2), 4);
            } else {
                for (std::uint32_t k = 0; k < span; ++k) {
                    const std::uint32_t x = (dsax + tx + k) & 0x7FFu;
                    std::memcpy(g_memory + ((row_base + ((x >> 6) << 13) + off_row[x & 63u]) & (kMemorySize - 1u)), src_p + (k << 2), 4);
                }
            }
            i += static_cast<std::size_t>(span) << 2;
            tx += span;
            if (tx >= rrw) { tx = 0; if (++ty >= rrh) active = false; }
        }
    } else if (dpsm == PSMCT24 && g_carried == 0) {
        const std::uint32_t per_row = std::max<std::uint32_t>(1u, dbw);
        const std::uint32_t bp_bytes = dbp * 256u;
        std::size_t i = 0;
        while (i + 3 <= bytes && active) {
            const std::uint32_t span = static_cast<std::uint32_t>(std::min<std::size_t>((bytes - i) / 3u, rrw - tx));
            const std::uint32_t y = (dsay + ty) & 0x7FFu;
            const std::uint32_t row_base = bp_bytes + ((y >> 5) * per_row) * 8192u;
            const std::uint32_t *off_row = g_off32[y & 31u];
            const std::uint8_t *src_p = data + i;
            for (std::uint32_t k = 0; k < span; ++k) {
                const std::uint32_t x = (dsax + tx + k) & 0x7FFu;
                std::memcpy(g_memory + ((row_base + ((x >> 6) << 13) + off_row[x & 63u]) & (kMemorySize - 1u)), src_p + k * 3u, 3);
            }
            i += static_cast<std::size_t>(span) * 3u;
            tx += span;
            if (tx >= rrw) { tx = 0; if (++ty >= rrh) active = false; }
        }
        for (; i < bytes && active; ++i) g_carry[g_carried++] = data[i];
    } else if (dpsm == PSMCT16) {
        const std::uint32_t per_row = std::max<std::uint32_t>(1u, dbw);
        const std::uint32_t bp_bytes = dbp * 256u;
        std::size_t i = 0;
        while (i + 2 <= bytes && active) {
            const std::uint32_t span = static_cast<std::uint32_t>(std::min<std::size_t>((bytes - i) >> 1, rrw - tx));
            const std::uint32_t y = (dsay + ty) & 0x7FFu;
            const std::uint32_t row_base = bp_bytes + ((y >> 6) * per_row) * 8192u;
            const std::uint32_t *off_row = g_off16[y & 63u];
            const std::uint8_t *src_p = data + i;
            for (std::uint32_t k = 0; k < span; ++k) {
                const std::uint32_t x = (dsax + tx + k) & 0x7FFu;
                std::memcpy(g_memory + ((row_base + ((x >> 6) << 13) + off_row[x & 63u]) & (kMemorySize - 1u)), src_p + (k << 1), 2);
            }
            i += static_cast<std::size_t>(span) << 1;
            tx += span;
            if (tx >= rrw) { tx = 0; if (++ty >= rrh) active = false; }
        }
    } else if (dpsm == PSMT4) {
        const std::uint32_t per_row = std::max<std::uint32_t>(1u, dbw >> 1);
        const std::uint32_t bp_bytes = dbp * 256u;
        std::size_t i = 0;
        while (i < bytes && active) {
            const std::uint32_t y = (dsay + ty) & 0x7FFu;
            const std::uint32_t row_base = bp_bytes + ((y >> 7) * per_row) * 8192u;
            const std::uint32_t *off_row = g_off4[y & 127u];
            const std::uint32_t pair_span = static_cast<std::uint32_t>(std::min<std::size_t>(bytes - i, (rrw - tx) >> 1));
            if (pair_span > 0) {
                const std::uint8_t *src_p = data + i;
                for (std::uint32_t k = 0; k < pair_span; ++k) {
                    const std::uint8_t byte_v = src_p[k];
                    const std::uint32_t x0 = (dsax + tx + (k << 1)) & 0x7FFu;
                    const std::uint32_t n0 = off_row[x0 & 127u];
                    const std::uint32_t a0 = (row_base + ((x0 >> 7) << 13) + (n0 >> 1)) & (kMemorySize - 1u);
                    std::uint8_t b0 = g_memory[a0];
                    g_memory[a0] = (n0 & 1u) ? static_cast<std::uint8_t>((b0 & 0x0Fu) | ((byte_v & 15u) << 4)) : static_cast<std::uint8_t>((b0 & 0xF0u) | (byte_v & 15u));
                    const std::uint32_t x1 = (x0 + 1u) & 0x7FFu;
                    const std::uint32_t n1 = off_row[x1 & 127u];
                    const std::uint32_t a1 = (row_base + ((x1 >> 7) << 13) + (n1 >> 1)) & (kMemorySize - 1u);
                    std::uint8_t b1 = g_memory[a1];
                    g_memory[a1] = (n1 & 1u) ? static_cast<std::uint8_t>((b1 & 0x0Fu) | (byte_v & 0xF0u)) : static_cast<std::uint8_t>((b1 & 0xF0u) | (byte_v >> 4));
                }
                i += pair_span;
                tx += pair_span << 1;
                if (tx >= rrw) { tx = 0; if (++ty >= rrh) active = false; }
            } else {
                const std::uint8_t byte_v = data[i++];
                put(byte_v & 15u);
                if (active) put(byte_v >> 4);
            }
        }
    } else if (bits == 24) {
        for (std::size_t i = 0; i < bytes && active; ++i) {
            g_carry[g_carried++] = data[i];
            if (g_carried == 3) {
                put(g_carry[0] | (g_carry[1] << 8) | (g_carry[2] << 16));
                g_carried = 0;
            }
        }
    } else if (bits == 32) {
        for (std::size_t i = 0; i + 4 <= bytes && active; i += 4) {
            std::uint32_t v;
            std::memcpy(&v, data + i, 4);
            put(v);
        }
    } else if (bits == 16) {
        for (std::size_t i = 0; i + 2 <= bytes && active; i += 2) {
            std::uint16_t v;
            std::memcpy(&v, data + i, 2);
            put(v);
        }
    } else if (bits == 8) {
        for (std::size_t i = 0; i < bytes && active; ++i) put(data[i]);
    } else if (bits == 4) {
        for (std::size_t i = 0; i < bytes && active; ++i) {
            put(data[i] & 15u);
            if (active) put(data[i] >> 4);
        }
    }
}

namespace texhd {

void init_owners() {
    if (!g_owner_inited) {
        for (int i = 0; i < 512; ++i) g_page_owner[i] = -1;
        g_owner_inited = true;
    }
}

void reset_deferred() {
    g_deferred.clear();
    for (int i = 0; i < 512; ++i) {
        g_page_owner[i] = -1;
        ++g_mem_version[i];
        ++g_page_version[i];
    }
    g_owner_inited = true;
    g_active_def_dbp = -1;
    g_active_def_slot = 0;
    g_last_mat.mem_gen = 0;
    ++g_mem_gen;
    ++g_generation;
}

std::uint64_t hash_linear_bytes(const std::uint8_t *p, std::size_t n) {
    std::uint64_t h0 = 0x9E3779B97F4A7C15ull ^ n, h1 = 0x51ED270B27C5A2C1ull;
    std::uint64_t h2 = 0xC2B2AE3D27D4EB4Full, h3 = 0x165667B19E3779F9ull;
    std::size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        std::uint64_t w0, w1, w2, w3;
        std::memcpy(&w0, p + i, 8);
        std::memcpy(&w1, p + i + 8, 8);
        std::memcpy(&w2, p + i + 16, 8);
        std::memcpy(&w3, p + i + 24, 8);
        h0 = (h0 ^ w0) * 0xBF58476D1CE4E5B9ull;
        h1 = (h1 ^ w1) * 0x94D049BB133111EBull;
        h2 = (h2 ^ w2) * 0xBF58476D1CE4E5B9ull;
        h3 = (h3 ^ w3) * 0x94D049BB133111EBull;
    }
    for (; i + 8 <= n; i += 8) {
        std::uint64_t w;
        std::memcpy(&w, p + i, 8);
        h0 = (h0 ^ w) * 0xBF58476D1CE4E5B9ull;
    }
    if (i < n) {
        std::uint64_t tail = 0;
        std::memcpy(&tail, p + i, n - i);
        h0 = (h0 ^ tail) * 0xBF58476D1CE4E5B9ull;
    }
    return mix64(mix64(h0, h1), mix64(h2, h3));
}

std::uint64_t ensure_slot_hash(DeferredSlot &s) {
    if (!s.hashed) {
        s.lhash = hash_linear_bytes(s.data.data(), s.data.size());
        s.hashed = true;
    }
    return s.lhash;
}

void clear_owner_pages(const DeferredGroup &g) {
    for (std::uint32_t py = g.page_row0; py <= g.page_row1; ++py)
        for (std::uint32_t px = g.page_col0; px <= g.page_col1; ++px) {
            const std::uint32_t page = (g.first_page + py * g.per_row + px) & 511u;
            if (g_page_owner[page] == static_cast<std::int32_t>(g.dbp)) g_page_owner[page] = -1;
        }
}

void materialize_dbp(std::uint32_t dbp) {
    auto it = g_deferred.find(dbp);
    if (it == g_deferred.end() || !it->second.pending) return;
    DeferredGroup &g = it->second;
    if (g_active_def_dbp == static_cast<std::int32_t>(dbp)) g_active_def_dbp = -1;
    clear_owner_pages(g);
    g.pending = false;
    bool did_any = false;
    const std::uint64_t t0 = prof_now();
    std::uint64_t full_ukey = 0;
    const bool record_last = g.full_pages && g.num_slots == 1 && g.slots[0].active && g.slots[0].complete;
    if (record_last) {
        const std::uint64_t sh = ensure_slot_hash(g.slots[0]);
        const std::uint64_t gmeta = (static_cast<std::uint64_t>(g.dbp) << 40) | (static_cast<std::uint64_t>(g.dbw) << 32) |
                                    (static_cast<std::uint64_t>(g.dpsm) << 24) | (static_cast<std::uint64_t>(g.slots[0].rrw) << 12) | g.slots[0].rrh;
        full_ukey = mix64(gmeta, sh);
    }
    for (int si = 0; si < g.num_slots; ++si) {
        DeferredSlot &s = g.slots[si];
        if (s.active && !s.data.empty()) {
            std::uint32_t tx = 0, ty = 0;
            bool active = true;
            swizzle_linear_chunk(g.dbp, g.dbw, g.dpsm, s.dsax, s.dsay, s.rrw, s.rrh, s.data.data(), s.data.size(), tx, ty, active);
            did_any = true;
        }
        s.active = false;
        s.complete = false;
        s.hashed = false;
        s.data.clear();
        if (s.data.capacity() > 524288u) std::vector<std::uint8_t>().swap(s.data);
    }
    g.num_slots = 0;
    if (did_any) {
        for (std::uint32_t py = g.page_row0; py <= g.page_row1; ++py)
            for (std::uint32_t px = g.page_col0; px <= g.page_col1; ++px) {
                const std::uint32_t page = (g.first_page + py * g.per_row + px) & 511u;
                // Preserve g_drawn[page]: begin_host_upload cleared it, and any subsequent render-target draw stays marked drawn.
                ++g_page_version[page];
                ++g_mem_version[page];
            }
        ++g_mem_gen;
        ++g_generation;
        if (record_last) {
            g_last_mat = {g.dbp, g.first_page, g.per_row, g.page_col1 - g.page_col0 + 1u, g.page_row1 - g.page_row0 + 1u, true, full_ukey, g_mem_gen};
        }
        if (g_profile) {
            g_prof.mat_ns += prof_now() - t0;
            ++g_prof.def_mat;
        }
    }
}

void flush_page(std::uint32_t page) {
    init_owners();
    const std::int32_t owner = g_page_owner[page & 511u];
    if (owner >= 0) materialize_dbp(static_cast<std::uint32_t>(owner));
}

void flush_rect_pages(std::uint32_t bp, std::uint32_t bw, std::uint32_t psm, std::uint32_t x0, std::uint32_t y0, std::uint32_t rrw, std::uint32_t rrh) {
    init_owners();
    if (!rrw || !rrh) return;
    std::uint32_t pw, ph;
    page_rect_of(psm, pw, ph);
    const std::uint32_t per_row = std::max(1u, bw * 64u / pw);
    const std::uint32_t base = bp >> 5;
    const std::uint32_t spill = (bp & 31u) ? 1u : 0u;
    for (std::uint32_t py = y0 / ph; py <= (y0 + rrh - 1u) / ph; ++py)
        for (std::uint32_t px = x0 / pw; px <= (x0 + rrw - 1u) / pw + spill; ++px)
            flush_page((base + py * per_row + px) & 511u);
}

void flush_tex0_pages(std::uint64_t tex0) {
    init_owners();
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const std::uint64_t w = 1ull << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u), h = 1ull << std::min<std::uint64_t>((tex0 >> 30) & 0xFu, 10u);
    const std::uint32_t pages = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u, (w * h * bits_per_pixel(psm) / 8u + 8191u) / 8192u)) + ((tbp & 31u) ? 1u : 0u);
    for (std::uint32_t i = 0; i < pages && i < 512u; ++i) flush_page(((tbp >> 5) + i) & 511u);
}

void flush_all_deferred() {
    init_owners();
    for (int i = 0; i < 512; ++i)
        if (g_page_owner[i] >= 0) materialize_dbp(static_cast<std::uint32_t>(g_page_owner[i]));
}

void begin_host_upload() {
    init_owners();
    if (g_active_def_dbp >= 0) materialize_dbp(static_cast<std::uint32_t>(g_active_def_dbp));
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu;
    const std::uint32_t dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu;
    const std::uint32_t dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    const std::uint32_t dsax = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu;
    const std::uint32_t dsay = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu;
    const std::uint32_t rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!rrw || !rrh) return;
    const std::uint32_t bits = bits_per_pixel(dpsm);
    const std::uint64_t total_bytes = (static_cast<std::uint64_t>(rrw) * rrh * bits) / 8u;
    const bool eligible = !cpu_raster() && (dbp & 31u) == 0 && total_bytes > 2048u && total_bytes <= 1048576u &&
                          (dpsm == PSMT8 || dpsm == PSMT4 || dpsm == PSMCT32 || dpsm == PSMCT24 || dpsm == PSMCT16);
    if (!eligible) {
        flush_rect_pages(dbp, dbw, dpsm, dsax, dsay, rrw, rrh);
        return;
    }
    std::uint32_t pw, ph;
    page_rect_of(dpsm, pw, ph);
    const std::uint32_t per_row = std::max(1u, dbw * 64u / pw);
    const std::uint32_t first_page = dbp >> 5;
    const std::uint32_t p_col0 = dsax / pw, p_col1 = (dsax + rrw - 1u) / pw;
    const std::uint32_t p_row0 = dsay / ph, p_row1 = (dsay + rrh - 1u) / ph;
    const bool new_full_pages = (dsax == 0 && dsay == 0 && dpsm != PSMCT24 && (rrw % pw) == 0 && (rrh % ph) == 0 &&
                                 (rrw == dbw * 64u || p_row1 == 0));

    // Try to merge/replace inside an existing DeferredGroup at the exact same (dbp, dbw, dpsm).
    int target_slot = -1;
    auto git = g_deferred.find(dbp);
    if (git != g_deferred.end() && git->second.pending && git->second.dbw == dbw && git->second.dpsm == dpsm) {
        DeferredGroup &g = git->second;
        bool foreign_owner = false;
        for (std::uint32_t py = p_row0; py <= p_row1 && !foreign_owner; ++py)
            for (std::uint32_t px = p_col0; px <= p_col1; ++px) {
                const std::int32_t ow = g_page_owner[(first_page + py * per_row + px) & 511u];
                if (ow >= 0 && ow != static_cast<std::int32_t>(dbp)) { foreign_owner = true; break; }
            }
        if (!foreign_owner) {
            bool conflict = false;
            int exact_idx = -1;
            for (int si = 0; si < g.num_slots; ++si) {
                const DeferredSlot &s = g.slots[si];
                if (!s.active) continue;
                if (s.dsax == dsax && s.dsay == dsay && s.rrw == rrw && s.rrh == rrh) {
                    exact_idx = si;
                } else {
                    const bool ov = !(dsax + rrw <= s.dsax || s.dsax + s.rrw <= dsax || dsay + rrh <= s.dsay || s.dsay + s.rrh <= dsay);
                    if (ov) { conflict = true; break; }
                }
            }
            if (!conflict) {
                if (exact_idx >= 0) {
                    target_slot = exact_idx;
                    if (g_profile) ++g_prof.def_dropped;
                } else if (g.num_slots < 8) {
                    target_slot = g.num_slots++;
                    g.full_pages = false;
                }
            }
        }
    }

    if (target_slot < 0) {
        const bool new_full_24 = (dsax == 0 && dsay == 0 && dpsm == PSMCT24 && (rrw % pw) == 0 && (rrh % ph) == 0 &&
                                  (rrw == dbw * 64u || p_row1 == 0));
        // Resolve any existing deferred groups on these pages (drop if fully covered by new_full_pages or PSMCT24->PSMCT24, else materialize).
        for (std::uint32_t py = p_row0; py <= p_row1; ++py) {
            for (std::uint32_t px = p_col0; px <= p_col1; ++px) {
                const std::uint32_t page = (first_page + py * per_row + px) & 511u;
                const std::int32_t owner = g_page_owner[page];
                if (owner < 0) continue;
                auto oit = g_deferred.find(static_cast<std::uint32_t>(owner));
                if (oit != g_deferred.end() && oit->second.pending) {
                    DeferredGroup &old = oit->second;
                    bool drop_old = false;
                    if (owner == static_cast<std::int32_t>(dbp) && old.num_slots == 1 && old.dbw == dbw && old.dpsm == dpsm &&
                        old.slots[0].dsax == dsax && old.slots[0].dsay == dsay && old.slots[0].rrw == rrw && old.slots[0].rrh == rrh) {
                        drop_old = true;
                    } else if (new_full_pages || (new_full_24 && old.dpsm == PSMCT24)) {
                        // Drop old if every undrawn page of old lies within [first_page .. new page box]
                        drop_old = true;
                        for (std::uint32_t oy = old.page_row0; oy <= old.page_row1 && drop_old; ++oy)
                            for (std::uint32_t ox = old.page_col0; ox <= old.page_col1; ++ox) {
                                const std::uint32_t op = (old.first_page + oy * old.per_row + ox) & 511u;
                                if (g_drawn[op] && old.dpsm != PSMCT32) continue;
                                const std::uint32_t rel = (op - first_page) & 511u;
                                const std::uint32_t ny = rel / per_row, nx = rel % per_row;
                                if (ny < p_row0 || ny > p_row1 || nx < p_col0 || nx > p_col1) { drop_old = false; break; }
                            }
                    } else if (old.dpsm != PSMCT32) {
                        // Drop old if ALL of its pages were already drawn over by GPU render targets!
                        drop_old = true;
                        for (std::uint32_t oy = old.page_row0; oy <= old.page_row1 && drop_old; ++oy)
                            for (std::uint32_t ox = old.page_col0; ox <= old.page_col1; ++ox)
                                if (!g_drawn[(old.first_page + oy * old.per_row + ox) & 511u]) { drop_old = false; break; }
                    }
                    if (drop_old) {
                        clear_owner_pages(old);
                        old.pending = false;
                        for (int si = 0; si < old.num_slots; ++si) {
                            old.slots[si].active = false;
                            old.slots[si].complete = false;
                            old.slots[si].hashed = false;
                            old.slots[si].data.clear();
                            if (old.slots[si].data.capacity() > 524288u) std::vector<std::uint8_t>().swap(old.slots[si].data);
                        }
                        old.num_slots = 0;
                        if (g_profile) ++g_prof.def_dropped;
                        continue;
                    }
                }
                materialize_dbp(static_cast<std::uint32_t>(owner));
            }
        }
        if (g_deferred.size() > 64) {
            for (auto it = g_deferred.begin(); it != g_deferred.end();) {
                if (!it->second.pending && it->first != dbp) it = g_deferred.erase(it);
                else ++it;
            }
        }
        DeferredGroup &g = g_deferred[dbp];
        g.pending = true;
        g.full_pages = new_full_pages;
        g.dbp = dbp;
        g.dbw = dbw;
        g.dpsm = dpsm;
        g.first_page = first_page;
        g.per_row = per_row;
        g.page_col0 = p_col0;
        g.page_col1 = p_col1;
        g.page_row0 = p_row0;
        g.page_row1 = p_row1;
        g.num_slots = 1;
        target_slot = 0;
    } else {
        DeferredGroup &g = g_deferred[dbp];
        g.page_col0 = std::min(g.page_col0, p_col0);
        g.page_col1 = std::max(g.page_col1, p_col1);
        g.page_row0 = std::min(g.page_row0, p_row0);
        g.page_row1 = std::max(g.page_row1, p_row1);
    }

    DeferredGroup &g = g_deferred[dbp];
    DeferredSlot &s = g.slots[target_slot];
    s.active = true;
    s.complete = false;
    s.hashed = false;
    s.dsax = dsax;
    s.dsay = dsay;
    s.rrw = rrw;
    s.rrh = rrh;
    s.total_bytes = static_cast<std::uint32_t>(total_bytes);
    s.lhash = 0;
    s.data.clear();
    if (s.data.capacity() < total_bytes) s.data.reserve(static_cast<std::size_t>(total_bytes));
    for (std::uint32_t py = p_row0; py <= p_row1; ++py)
        for (std::uint32_t px = p_col0; px <= p_col1; ++px) {
            const std::uint32_t page = (first_page + py * per_row + px) & 511u;
            g_page_owner[page] = static_cast<std::int32_t>(dbp);
            g_drawn[page] = false;
            ++g_page_version[page];
        }
    ++g_generation;
    g_active_def_dbp = static_cast<std::int32_t>(dbp);
    g_active_def_slot = target_slot;
    if (g_profile) ++g_prof.def_queued;
}

}  // namespace texhd

void feed_image(const std::uint8_t *data, std::size_t bytes) {
#ifdef PS2_GPU
    if (gpu_on() && (g_state.trxdir & 3u) == 0) gpu::image_data(data, bytes);
#endif
    if (!cpu_raster() && !texhd::g_on) return;
    if (!g_transfer.active || (g_state.trxdir & 3u) != 0) return;
    const std::uint64_t t0_feed = texhd::prof_now();
    if (texhd::g_active_def_dbp >= 0) {
        texhd::DeferredSlot &s = texhd::g_deferred[static_cast<std::uint32_t>(texhd::g_active_def_dbp)].slots[texhd::g_active_def_slot];
        const std::size_t rem = s.total_bytes > s.data.size() ? s.total_bytes - s.data.size() : 0;
        const std::size_t take = std::min(bytes, rem);
        if (take > 0) {
            const std::size_t old_sz = s.data.size();
            s.data.resize(old_sz + take);
            std::memcpy(s.data.data() + old_sz, data, take);
        }
        if (s.data.size() >= s.total_bytes) {
            s.complete = true;
            s.hashed = false;
            texhd::g_active_def_dbp = -1;
            g_transfer.active = false;
        }
        if (texhd::g_profile) { texhd::g_prof.feed_ns += texhd::prof_now() - t0_feed; ++texhd::g_prof.feed_calls; }
        return;
    }
    if (texhd::g_on && g_transfer.x == 0 && g_transfer.y == 0) texhd::note_upload_pages();
    ++texhd::g_generation;
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu;
    const std::uint32_t dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu;
    const std::uint32_t dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    const std::uint32_t dsax = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu;
    const std::uint32_t dsay = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu;
    const std::uint32_t rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!rrw || !rrh) return;
    std::uint32_t tx = g_transfer.x, ty = g_transfer.y;
    bool active = g_transfer.active;
    swizzle_linear_chunk(dbp, dbw, dpsm, dsax, dsay, rrw, rrh, data, bytes, tx, ty, active);
    g_transfer.x = tx;
    g_transfer.y = ty;
    g_transfer.active = active;
    if (texhd::g_profile) { texhd::g_prof.feed_ns += texhd::prof_now() - t0_feed; ++texhd::g_prof.feed_calls; }
}

void local_copy() {
    texhd::flush_local_copy_pages();
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu, spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu, dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t dsax = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu, dsay = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    const std::uint32_t dir = static_cast<std::uint32_t>(pos >> 59) & 3u;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!rrw || !rrh) return;
    static std::vector<std::uint32_t> pixels;
    pixels.resize(static_cast<std::size_t>(rrw) * rrh);
    if (spsm == PSMCT32 && dpsm == PSMCT32 && dir == 0) {
        const std::uint32_t sper = std::max(1u, (sbw * 64u) / 64u), dper = std::max(1u, (dbw * 64u) / 64u);
        const std::uint32_t sbase = sbp * 256u, dbase = dbp * 256u;
        for (std::uint32_t y = 0; y < rrh; ++y) {
            const std::uint32_t sy = (ssay + y) & 0x7FFu;
            const std::uint32_t spy = sbase + (sy >> 5) * sper * 8192u;
            const std::uint32_t *soff = g_off32[sy & 31u];
            std::uint32_t *row = &pixels[static_cast<std::size_t>(y) * rrw];
            for (std::uint32_t x = 0; x < rrw; ++x) {
                const std::uint32_t sx = (ssax + x) & 0x7FFu;
                row[x] = get<std::uint32_t>(spy + (sx >> 6) * 8192u + soff[sx & 63u]);
            }
        }
        for (std::uint32_t y = 0; y < rrh; ++y) {
            const std::uint32_t dy = (dsay + y) & 0x7FFu;
            const std::uint32_t dpy = dbase + (dy >> 5) * dper * 8192u;
            const std::uint32_t *doff = g_off32[dy & 31u];
            const std::uint32_t *row = &pixels[static_cast<std::size_t>(y) * rrw];
            for (std::uint32_t x = 0; x < rrw; ++x) {
                const std::uint32_t dx = (dsax + x) & 0x7FFu;
                put<std::uint32_t>(dpy + (dx >> 6) * 8192u + doff[dx & 63u], row[x]);
            }
        }
        return;
    }
    if (spsm == PSMT8 && dpsm == PSMT8 && dir == 0) {
        const std::uint32_t sper = std::max(1u, (sbw * 64u) / 128u), dper = std::max(1u, (dbw * 64u) / 128u);
        const std::uint32_t sbase = sbp * 256u, dbase = dbp * 256u;
        for (std::uint32_t y = 0; y < rrh; ++y) {
            const std::uint32_t sy = (ssay + y) & 0x7FFu;
            const std::uint32_t spy = sbase + (sy >> 6) * sper * 8192u;
            const std::uint32_t *soff = g_off8[sy & 63u];
            std::uint32_t *row = &pixels[static_cast<std::size_t>(y) * rrw];
            for (std::uint32_t x = 0; x < rrw; ++x) {
                const std::uint32_t sx = (ssax + x) & 0x7FFu;
                row[x] = g_memory[wrap(spy + (sx >> 7) * 8192u + soff[sx & 127u])];
            }
        }
        for (std::uint32_t y = 0; y < rrh; ++y) {
            const std::uint32_t dy = (dsay + y) & 0x7FFu;
            const std::uint32_t dpy = dbase + (dy >> 6) * dper * 8192u;
            const std::uint32_t *doff = g_off8[dy & 63u];
            const std::uint32_t *row = &pixels[static_cast<std::size_t>(y) * rrw];
            for (std::uint32_t x = 0; x < rrw; ++x) {
                const std::uint32_t dx = (dsax + x) & 0x7FFu;
                g_memory[wrap(dpy + (dx >> 7) * 8192u + doff[dx & 127u])] = static_cast<std::uint8_t>(row[x]);
            }
        }
        return;
    }
    for (std::uint32_t y = 0; y < rrh; ++y)
        for (std::uint32_t x = 0; x < rrw; ++x)
            pixels[y * rrw + x] = read_pixel(spsm, sbp, sbw, (ssax + x) & 0x7FFu, (ssay + y) & 0x7FFu);
    for (std::uint32_t y = 0; y < rrh; ++y) {
        const std::uint32_t sy = (dir & 2u) ? rrh - 1 - y : y;
        for (std::uint32_t x = 0; x < rrw; ++x) {
            const std::uint32_t sx = (dir & 1u) ? rrw - 1 - x : x;
            write_pixel(dpsm, dbp, dbw, (dsax + x) & 0x7FFu, (dsay + y) & 0x7FFu, pixels[sy * rrw + sx]);
        }
    }
}

void load_clut(std::uint64_t tex0) {
    const std::uint32_t cld = static_cast<std::uint32_t>(tex0 >> 61) & 7u;
    static std::uint32_t cbp0 = ~0u, cbp1 = ~0u;
    const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu;
    const std::uint32_t before0 = cbp0, before1 = cbp1;
    bool skipped = false;
    switch (cld) {
    case 0: skipped = true; break;
    case 1: break;
    case 2: cbp0 = cbp; break;
    case 3: cbp1 = cbp; break;
    case 4: if (cbp0 == cbp) skipped = true; cbp0 = cbp; break;
    case 5: if (cbp1 == cbp) skipped = true; cbp1 = cbp; break;
    default: skipped = true; break;
    }
    if (trace::traced(trace::g_frame))
        std::fprintf(stderr, "[gs-clut] f%llu after #%llu tex0 %016llX cld %u cbp %X csa %llu csm %llu cpsm %llX psm %llX | cbp0 %X cbp1 %X | %s\n", static_cast<unsigned long long>(trace::g_frame),
                     static_cast<unsigned long long>(trace::g_number), static_cast<unsigned long long>(tex0), cld, cbp, static_cast<unsigned long long>((tex0 >> 56) & 0x1Fu),
                     static_cast<unsigned long long>((tex0 >> 55) & 1u), static_cast<unsigned long long>((tex0 >> 51) & 0xFu), static_cast<unsigned long long>((tex0 >> 20) & 0x3Fu), before0, before1,
                     skipped ? "skipped" : "loaded");
    if (skipped) return;
    const std::uint32_t psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu;
    const std::uint32_t cpsm = static_cast<std::uint32_t>(tex0 >> 51) & 0xFu;
    const std::uint32_t csm = static_cast<std::uint32_t>(tex0 >> 55) & 1u;
    const std::uint32_t csa = static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu;
#ifdef PS2_GPU
    if (gpu_on()) gpu::load_clut(tex0, g_state.texclut);
#endif
    if (!cpu_raster() && !texhd::g_on) return;
    if (csm) texhd::flush_all_deferred();
    else {
        texhd::flush_page(cbp >> 5);
        texhd::flush_page((cbp >> 5) + 1u);
    }
    ++texhd::g_generation;
    const bool eight = psm == PSMT8 || psm == PSMT8H;
    const std::uint32_t entries = eight ? 256u : 16u;
    const std::uint32_t texclut = static_cast<std::uint32_t>(g_state.texclut);
    for (std::uint32_t i = 0; i < entries; ++i) {
        std::uint32_t x, y;
        if (csm) {
            const std::uint32_t cbw = texclut & 0x3Fu, cou = (texclut >> 6) & 0x3Fu, cov = (texclut >> 12) & 0x3FFu;
            x = cou * 16 + i;
            y = cov;
            const std::uint32_t c = read_pixel(cpsm == 0 ? PSMCT32 : cpsm, cbp, cbw, x, y);
            const std::uint32_t slot = (csa * 16 + i) & 511u;
            g_state.clut[slot] = c;
            continue;
        }
        if (eight) {
            const std::uint32_t j = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
            x = j & 15u;
            y = j >> 4;
        } else {
            x = i & 7u;
            y = i >> 3;
        }
        const std::uint32_t c = read_pixel(cpsm == 0 ? PSMCT32 : cpsm, cbp, 1, x, y);
        const std::uint32_t slot = eight ? i : ((csa & 15u) * 16u + i) & 255u;
        g_state.clut[slot] = c;
    }
}

}

std::uint8_t *memory() { return g_memory; }

void swizzle_tables(std::vector<std::uint32_t> &out) {
    out.clear();
    for (auto &row : g_off32) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_offz32) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off16) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off16s) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_offz16) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_offz16s) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off8) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off4) out.insert(out.end(), std::begin(row), std::end(row));
}

// The base pointer (in 256-byte blocks) and buffer width of mip levels 0 to 6 (GS User's Manual: TEX0, TEX1 MTBA, MIPTBP1/2; docs/mipmap.md).
// MIPTBP1 holds levels 1 to 3 and MIPTBP2 levels 4 to 6, each as a 14-bit base pointer and a 6-bit width, 20 bits a level.
// With MTBA = 1 the chip works out levels 1 to 3 itself; the rule used here (each level right after the one before, the buffer width halved)
// is the natural packing and a guess in its details: the manual's restrictions on that mode are not checked.
void mip_levels(const Context &c, std::uint32_t bp[7], std::uint32_t bw[7]) {
    bp[0] = static_cast<std::uint32_t>(c.tex0) & 0x3FFFu;
    bw[0] = static_cast<std::uint32_t>(c.tex0 >> 14) & 0x3Fu;
    for (int n = 1; n <= 6; ++n) {
        const std::uint64_t r = n <= 3 ? c.miptbp1 : c.miptbp2;
        const int shift = ((n - 1) % 3) * 20;
        bp[n] = static_cast<std::uint32_t>(r >> shift) & 0x3FFFu;
        bw[n] = static_cast<std::uint32_t>(r >> (shift + 14)) & 0x3Fu;
    }
    if (!((c.tex1 >> 9) & 1u)) return;
    const std::uint32_t psm = static_cast<std::uint32_t>(c.tex0 >> 20) & 0x3Fu;
    const std::uint32_t tw = std::min<std::uint32_t>(static_cast<std::uint32_t>(c.tex0 >> 26) & 0xFu, 10u), th = std::min<std::uint32_t>(static_cast<std::uint32_t>(c.tex0 >> 30) & 0xFu, 10u);
    for (std::uint32_t n = 1; n <= 3; ++n) {
        const std::uint32_t w = 1u << (tw > n - 1 ? tw - (n - 1) : 0u), h = 1u << (th > n - 1 ? th - (n - 1) : 0u);
        const std::uint32_t bytes = w * h * bits_per_pixel(psm) / 8u;
        bp[n] = (bp[n - 1] + std::max(1u, (bytes + 255u) / 256u)) & 0x3FFFu;
        bw[n] = std::max(1u, bw[n - 1] / 2u);
    }
}

std::uint32_t address32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) {
    return wrap(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]);
}

std::uint32_t read_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) {
    switch (psm) {
    case PSMCT32: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]);
    case PSMCT24: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) & 0xFFFFFFu;
    case PSMZ32: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63]);
    case PSMZ24: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63]) & 0xFFFFFFu;
    case PSMCT16: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16[y & 63][x & 63]);
    case PSMCT16S: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16s[y & 63][x & 63]);
    case PSMZ16: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16[y & 63][x & 63]);
    case PSMZ16S: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16s[y & 63][x & 63]);
    case PSMT8: return get<std::uint8_t>(page_address(bp, bw, x, y, 128, 64) + g_off8[y & 63][x & 127]);
    case PSMT4: {
        const std::uint32_t n = g_off4[y & 127][x & 127];
        const std::uint8_t b = get<std::uint8_t>(page_address(bp, bw, x, y, 128, 128) + n / 2);
        return (n & 1u) ? b >> 4 : b & 15u;
    }
    case PSMT8H: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) >> 24;
    case PSMT4HL: return (get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) >> 24) & 15u;
    case PSMT4HH: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) >> 28;
    default: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]);
    }
}

void write_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t value) {
    switch (psm) {
    case PSMCT32: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63], value); break;
    case PSMZ32: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63], value); break;
    case PSMCT24: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xFF000000u) | (value & 0xFFFFFFu));
        break;
    }
    case PSMZ24: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xFF000000u) | (value & 0xFFFFFFu));
        break;
    }
    case PSMCT16: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMCT16S: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16s[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMZ16: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMZ16S: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16s[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMT8: put<std::uint8_t>(page_address(bp, bw, x, y, 128, 64) + g_off8[y & 63][x & 127], static_cast<std::uint8_t>(value)); break;
    case PSMT4: {
        const std::uint32_t n = g_off4[y & 127][x & 127];
        const std::uint32_t a = page_address(bp, bw, x, y, 128, 128) + n / 2;
        std::uint8_t b = get<std::uint8_t>(a);
        b = (n & 1u) ? static_cast<std::uint8_t>((b & 0x0Fu) | ((value & 15u) << 4)) : static_cast<std::uint8_t>((b & 0xF0u) | (value & 15u));
        put<std::uint8_t>(a, b);
        break;
    }
    case PSMT8H: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0x00FFFFFFu) | (value << 24));
        break;
    }
    case PSMT4HL: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xF0FFFFFFu) | ((value & 15u) << 24));
        break;
    }
    case PSMT4HH: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0x0FFFFFFFu) | ((value & 15u) << 28));
        break;
    }
    default: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63], value); break;
    }
}

void init() {
    static bool built = false;
    if (built) return;
    build_tables();
    built = true;
#ifdef PS2_GPU
    const char *backend = std::getenv("PS2_GS");
    const gpu::Mode wanted = !backend || std::strcmp(backend, "gpu") == 0 ? gpu::Mode::primary : std::strcmp(backend, "both") == 0 ? gpu::Mode::mirror : gpu::Mode::off;
    if (wanted != gpu::Mode::off && !gpu::init(wanted)) std::fprintf(stderr, "[gs] WebGPU unavailable, using the software renderer\n");
#endif
}

void render_reset() {
#ifdef PS2_GPU
    g_seen_ranges.clear();
    g_transfer_stale = false;
#endif
    init();
    std::memset(&g_state, 0, sizeof g_state);
    std::memset(g_memory, 0, sizeof g_memory);
    texhd::reset_deferred();
    ++g_setup_generation;
    g_transfer = Transfer{};
    g_primitives = 0;
    raster::reset();
}

// A reset through CSR clears the drawing environment, not just the vertex queue,
// as PCSX2 does: Downhill Domination's movie player leaves SCANMSK set for it.
void soft_reset() {
    std::uint32_t clut[512];
    std::memcpy(clut, g_state.clut, sizeof clut);
    std::memset(&g_state, 0, sizeof g_state);
    std::memcpy(g_state.clut, clut, sizeof clut);
    ++g_setup_generation;
}

void reset() {
    g_shadow = DownloadKey{};
    {
        std::lock_guard lock(g_cache_mutex);
        g_download_cache.clear();
    }
    g_csr = 0x551B4000ull;
    g_imr = 0x7F00ull;
    g_finish_pending = 0;
    g_finish_queued = 0;
    if (queue::active()) queue::post(queue::kReset, 0, 0, nullptr, 0);
    else render_reset();
}

// Draw trace, to find which draws make a part of the picture (docs/gow2-shadows.md, "The draw trace"):
// PS2_TRACE_DRAWS=<frame>[,<count>] prints the GS draws of <count> frames (default 1) from <frame> on, to stderr. A frame
// is the time from one vertical blank to the next, numbered like the --frames-dir pictures and --press (the numbers go on
// after --load-state); the draws of frame N first show in the picture of frame N+1 or later. Primitives in a row that draw
// with the same registers share one line: their numbers within the frame, how many, the box they cover, the first one's
// vertices, then the registers. Image transfers into GS memory and copies inside it get a [gs-xfer] line.
// PS2_DRAW_RANGE=<first>,<last> draws only the primitives with those numbers in the traced frames and skips the others,
// to see what the frame looks like part way through; PS2_DRAW_SKIP=<first>,<last> skips just those, to see what they add.
// PS2_TRACE_PIXEL=<x>,<y> adds a [gs-pixel] line for every primitive of the traced frames that reaches that pixel (of any
// buffer): what became of it (drawn, or which test stopped it), the pixel and depth before and after (software renderer).
// Exact frame borders need one thread (--frames-dir or PS2_ONE_THREAD=1); with threads they can be off by a few draws.
namespace trace {

const char *spec() {
    static const char *value = std::getenv("PS2_TRACE_DRAWS");
    return value;
}

extern const bool g_any = std::getenv("PS2_TRACE_DRAWS") != nullptr;

std::uint64_t g_frame = 0;  // frame of the draws the render side is doing now
std::uint64_t g_number = 0; // primitives so far in this frame
std::string g_state;        // registers of the line being collected
std::uint64_t g_first = 0, g_count = 0, g_line_frame = 0;
int g_x0, g_y0, g_x1, g_y1;
std::string g_vertices;

bool traced(std::uint64_t frame) {
    if (!spec()) [[likely]] return false;
    static const std::uint64_t from = std::strtoull(spec(), nullptr, 10);
    static const std::uint64_t count = std::strchr(spec(), ',') ? std::strtoull(std::strchr(spec(), ',') + 1, nullptr, 10) : 1;
    return frame >= from && frame < from + count;
}

void flush() {
    if (!g_count) return;
    std::fprintf(stderr, "[gs-draw] f%llu #%llu-%llu n%llu box %d,%d-%d,%d | %s| %s\n", static_cast<unsigned long long>(g_line_frame),
                 static_cast<unsigned long long>(g_first), static_cast<unsigned long long>(g_first + g_count - 1), static_cast<unsigned long long>(g_count), g_x0, g_y0,
                 g_x1, g_y1, g_vertices.c_str(), g_state.c_str());
    g_count = 0;
}

void frame_start(std::uint64_t frame) {
    if (spec()) flush();
    g_frame = frame;
    g_number = 0;
    raster::g_probe.on = false;
}

std::string registers(const State &s, std::uint64_t attr) {
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    char line[1024];
    std::snprintf(line, sizeof line,
                  "prim %llu%s%s%s%s%s%s ctx%llu | FRAME fbp %llX fbw %llu psm %02llX fbmsk %08llX | ZBUF zbp %llX psm %02llX zmsk %llu | TEST ate %llu atst %llu aref %02llX"
                  " afail %llu date %llu datm %llu zte %llu ztst %llu | ALPHA a%llu b%llu c%llu d%llu fix %02llX pabe %llu fba %llu colclamp %llu | TEX0 tbp %llX tbw %llu"
                  " psm %02llX %llux%llu tcc %llu tfx %llu cbp %llX cpsm %02llX csm %llu csa %llu | TEX1 lcm %llu mxl %llu mmag %llu mmin %llu l %llu k %llu | CLAMP wms %llu"
                  " wmt %llu u %llu-%llu v %llu-%llu | TEXA ta0 %02llX aem %llu ta1 %02llX | dthe %llu dimx %016llX | scissor %llu,%llu-%llu,%llu scanmsk %llu ",
                  u(s.prim & 7u), (attr & 0x8u) ? " IIP" : "", (attr & 0x10u) ? " TME" : "", (attr & 0x20u) ? " FGE" : "", (attr & 0x40u) ? " ABE" : "",
                  (attr & 0x80u) ? " AA1" : "", (attr & 0x100u) ? " FST" : "", u((attr >> 9) & 1u), u(c.frame & 0x1FFu) * 32, u((c.frame >> 16) & 0x3Fu),
                  u((c.frame >> 24) & 0x3Fu), u(c.frame >> 32), u(c.zbuf & 0x1FFu) * 32, u(0x30u | ((c.zbuf >> 24) & 0xFu)), u((c.zbuf >> 32) & 1u), u(c.test & 1u),
                  u((c.test >> 1) & 7u), u((c.test >> 4) & 0xFFu), u((c.test >> 12) & 3u), u((c.test >> 14) & 1u), u((c.test >> 15) & 1u), u((c.test >> 16) & 1u),
                  u((c.test >> 17) & 3u), u(c.alpha & 3u), u((c.alpha >> 2) & 3u), u((c.alpha >> 4) & 3u), u((c.alpha >> 6) & 3u), u((c.alpha >> 32) & 0xFFu),
                  u(s.pabe & 1u), u(c.fba & 1u), u(s.colclamp & 1u), u(c.tex0 & 0x3FFFu), u((c.tex0 >> 14) & 0x3Fu), u((c.tex0 >> 20) & 0x3Fu),
                  1ull << std::min<std::uint64_t>((c.tex0 >> 26) & 0xFu, 10u), 1ull << std::min<std::uint64_t>((c.tex0 >> 30) & 0xFu, 10u), u((c.tex0 >> 34) & 1u), u((c.tex0 >> 35) & 3u), u((c.tex0 >> 37) & 0x3FFFu),
                  u((c.tex0 >> 51) & 0xFu), u((c.tex0 >> 55) & 1u), u((c.tex0 >> 56) & 0x1Fu), u(c.tex1 & 1u), u((c.tex1 >> 2) & 7u), u((c.tex1 >> 5) & 1u),
                  u((c.tex1 >> 6) & 7u), u((c.tex1 >> 19) & 3u), u((c.tex1 >> 32) & 0xFFFu), u(c.clamp & 3u), u((c.clamp >> 2) & 3u), u((c.clamp >> 4) & 0x3FFu),
                  u((c.clamp >> 14) & 0x3FFu), u((c.clamp >> 24) & 0x3FFu), u((c.clamp >> 34) & 0x3FFu), u(s.texa & 0xFFu), u((s.texa >> 15) & 1u),
                  u((s.texa >> 32) & 0xFFu), u(s.dthe & 1u), u(s.dimx), u(c.scissor & 0x7FFu), u((c.scissor >> 32) & 0x7FFu), u((c.scissor >> 16) & 0x7FFu),
                  u((c.scissor >> 48) & 0x7FFu), u(s.scanmsk & 3u));
    return line;
}

// PS2_DUMP_TEXAT=<n>,<path prefix>: at primitive <n> of the traced frame, writes the texture it uses (raw indices or colours,
// <prefix>_tex.pgm / .ppm) and the 256 palette entries the software renderer holds (<prefix>_clut.txt).
void dump_texture(const State &s, std::uint64_t attr, const char *spec) {
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const char *comma = std::strchr(spec, ',');
    if (!comma) return;
    const std::string prefix = comma + 1;
    const std::uint32_t tbp = static_cast<std::uint32_t>(c.tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((c.tex0 >> 14) & 0x3Fu), psm = static_cast<std::uint32_t>((c.tex0 >> 20) & 0x3Fu);
    const std::uint32_t w = 1u << std::min<std::uint64_t>((c.tex0 >> 26) & 0xFu, 10u), h = 1u << std::min<std::uint64_t>((c.tex0 >> 30) & 0xFu, 10u);
    const bool indexed = psm == PSMT8 || psm == PSMT4;
    std::FILE *f = os::open((prefix + (indexed ? "_tex.pgm" : "_tex.ppm")).c_str(), "wb");
    if (f) {
        std::fprintf(f, indexed ? "P5\n%u %u\n255\n" : "P6\n%u %u\n255\n", w, h);
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const std::uint32_t v = read_pixel(psm, tbp, tbw, x, y);
                const std::uint8_t px[3] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v >> 16)};
                std::fwrite(px, 1, indexed ? 1 : 3, f);
            }
        std::fclose(f);
    }
    f = os::open((prefix + "_clut.txt").c_str(), "wb");
    if (f) {
        for (int i = 0; i < 256; ++i) std::fprintf(f, "%02X %08X\n", i, s.clut[i]);
        std::fclose(f);
    }
}

// PS2_TEX_DUMP=<folder>: every texture a textured shape uses, written once as <key>.png (RGBA, palette applied, PS2 alpha 0..128
// scaled to 0..255) plus a line in <folder>/textures_index.tsv, in the format the .png override loader reads (gpu.cpp
// load_tex_index_file). <key> is the content key (texhd::key_of), so an upscaled copy of a dumped file (2x, 4x
// or 8x, same name) is picked up with PS2_TEX_OVERRIDES=<folder> PS2_TEX_OVERRIDE_ALL=1. Works with the GPU renderer: while texhd::g_on
// uploads and palettes also go to the CPU copy of GS memory.
namespace texdump {

std::uint32_t crc(std::uint32_t c, const std::uint8_t *p, std::size_t n) {
    static std::uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t v = i;
            for (int k = 0; k < 8; ++k) v = (v & 1u) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            table[i] = v;
        }
        ready = true;
    }
    c = ~c;
    for (std::size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 255u] ^ (c >> 8);
    return ~c;
}

void put32(std::vector<std::uint8_t> &o, std::uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) o.push_back(static_cast<std::uint8_t>(v >> s));
}

void chunk(std::vector<std::uint8_t> &o, const char *type, const std::vector<std::uint8_t> &data) {
    put32(o, static_cast<std::uint32_t>(data.size()));
    const std::size_t start = o.size();
    o.insert(o.end(), type, type + 4);
    o.insert(o.end(), data.begin(), data.end());
    put32(o, crc(0, o.data() + start, o.size() - start));
}

// An RGBA8 .png with PNG Sub-filter + RFC 1951 fixed-Huffman LZ77 deflate: zero external deps, 4x-15x smaller than stored blocks,
// and decoded cleanly by puff / standard PNG readers.
bool write_png(const std::string &path, std::uint32_t w, std::uint32_t h, const std::vector<std::uint8_t> &rgba, std::size_t *out_bytes = nullptr) {
    const std::size_t row_bytes = static_cast<std::size_t>(w) * 4u;
    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<std::size_t>(h) * (row_bytes + 1u));
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t *src = rgba.data() + static_cast<std::size_t>(y) * row_bytes;
        raw.push_back(1);  // PNG filter 1 (Sub, bpp=4)
        for (std::size_t i = 0; i < row_bytes; ++i)
            raw.push_back(static_cast<std::uint8_t>(src[i] - (i >= 4u ? src[i - 4u] : 0u)));
    }
    std::vector<std::uint8_t> z;
    z.reserve(raw.size() / 2u + 64u);
    z.push_back(0x78);
    z.push_back(0x01);
    std::uint32_t bitbuf = 0;
    int bitcnt = 0;
    const auto put_bits = [&](std::uint32_t val, int n) {
        bitbuf |= (val << bitcnt);
        bitcnt += n;
        while (bitcnt >= 8) {
            z.push_back(static_cast<std::uint8_t>(bitbuf & 0xFFu));
            bitbuf >>= 8;
            bitcnt -= 8;
        }
    };
    const auto put_rev = [&](std::uint32_t code, int n) {
        std::uint32_t rev = 0;
        for (int i = 0; i < n; ++i) rev = (rev << 1) | ((code >> i) & 1u);
        put_bits(rev, n);
    };
    const auto put_litlen = [&](std::uint32_t sym) {
        if (sym <= 143u) put_rev(0x30u + sym, 8);
        else if (sym <= 255u) put_rev(0x190u + (sym - 144u), 9);
        else if (sym <= 279u) put_rev(sym - 256u, 7);
        else put_rev(0xC0u + (sym - 280u), 8);
    };
    static constexpr std::uint16_t kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr std::uint16_t kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr std::uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    put_bits(1, 1);  // BFINAL = 1
    put_bits(1, 2);  // BTYPE = 01 (fixed Huffman)
    constexpr std::uint32_t kHashBits = 14, kHashSize = 1u << kHashBits;
    std::vector<std::int32_t> head(kHashSize, -1);
    const std::size_t n = raw.size();
    const std::uint8_t *rp = raw.data();
    const auto h3 = [&](std::size_t pos) -> std::uint32_t {
        return ((static_cast<std::uint32_t>(rp[pos]) << 10) ^ (static_cast<std::uint32_t>(rp[pos + 1]) << 5) ^ rp[pos + 2]) & (kHashSize - 1u);
    };
    std::size_t i = 0;
    while (i < n) {
        std::size_t best_len = 0, best_dist = 0;
        if (i + 3u <= n) {
            const std::uint32_t hv = h3(i);
            const std::int32_t prev = head[hv];
            head[hv] = static_cast<std::int32_t>(i);
            if (prev >= 0 && i - static_cast<std::size_t>(prev) <= 32768u) {
                const std::size_t dist = i - static_cast<std::size_t>(prev);
                const std::size_t max_l = std::min<std::size_t>(258u, n - i);
                std::size_t l = 0;
                while (l < max_l && rp[prev + l] == rp[i + l]) ++l;
                if (l >= 3u) { best_len = l; best_dist = dist; }
            }
        }
        if (best_len >= 3u) {
            int lc = 0;
            while (lc < 28 && best_len >= kLenBase[lc + 1]) ++lc;
            put_litlen(257u + static_cast<std::uint32_t>(lc));
            if (kLenExtra[lc]) put_bits(static_cast<std::uint32_t>(best_len - kLenBase[lc]), kLenExtra[lc]);
            int dc = 0;
            while (dc < 29 && best_dist >= kDistBase[dc + 1]) ++dc;
            put_rev(static_cast<std::uint32_t>(dc), 5);
            if (kDistExtra[dc]) put_bits(static_cast<std::uint32_t>(best_dist - kDistBase[dc]), kDistExtra[dc]);
            for (std::size_t k = 1; k < best_len && i + k + 3u <= n; ++k) head[h3(i + k)] = static_cast<std::int32_t>(i + k);
            i += best_len;
        } else {
            put_litlen(rp[i++]);
        }
    }
    put_litlen(256u);  // end of block
    if (bitcnt > 0) z.push_back(static_cast<std::uint8_t>(bitbuf & 0xFFu));
    std::uint32_t a = 1, b = 0;
    for (std::uint8_t v : raw) {
        a = (a + v) % 65521u;
        b = (b + a) % 65521u;
    }
    put32(z, (b << 16) | a);
    std::vector<std::uint8_t> ihdr;
    put32(ihdr, w);
    put32(ihdr, h);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
    std::vector<std::uint8_t> out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", {});
    std::FILE *f = os::open(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    if (ok && out_bytes) *out_bytes = out.size();
    return ok;
}

std::uint32_t expand16(std::uint32_t v, std::uint64_t texa) {
    const std::uint32_t ta0 = static_cast<std::uint32_t>(texa) & 0xFFu, ta1 = static_cast<std::uint32_t>(texa >> 32) & 0xFFu;
    const bool aem = (texa >> 15) & 1u;
    const std::uint32_t r = (v & 31u) << 3, g = ((v >> 5) & 31u) << 3, b = ((v >> 10) & 31u) << 3;
    const std::uint32_t a = (v & 0x8000u) ? ta1 : ((aem && !(v & 0x7FFFu)) ? 0u : ta0);
    return r | (g << 8) | (b << 16) | (a << 24);
}

// The texture's top `rows` rows as RGBA8 (palette applied, PS2 alpha 0..128 scaled to 0..255, 255 without TCC): what a dumped
// .png holds, and what the .png loader turns back into texels.
void read_rgba(const State &s, std::uint64_t tex0, std::uint32_t rows, std::vector<std::uint8_t> &rgba, std::vector<std::uint8_t> *idx = nullptr) {
    texhd::flush_tex0_pages(tex0);
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((tex0 >> 14) & 0x3Fu);
    const std::uint32_t psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const std::uint32_t w = 1u << std::min<std::uint64_t>((tex0 >> 26) & 0xFu, 10u);
    const bool tcc = (tex0 >> 34) & 1u;
    const std::uint32_t cpsm = static_cast<std::uint32_t>((tex0 >> 51) & 0xFu), csa = static_cast<std::uint32_t>((tex0 >> 56) & 0x1Fu);
    rgba.resize(static_cast<std::size_t>(w) * rows * 4);
    auto *dst = reinterpret_cast<std::uint32_t *>(rgba.data());
    // the raw palette indices too, when asked (palettized formats only; fismatch's palette-variant search)
    const bool want_idx = idx && (psm == PSMT8 || psm == PSMT4 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH);
    if (idx) idx->assign(want_idx ? static_cast<std::size_t>(w) * rows : 0, 0);
    std::uint8_t *ix = want_idx ? idx->data() : nullptr;
    const bool clut32 = cpsm == PSMCT32 || cpsm == PSMCT24;
    const auto pack_rgba = [tcc](std::uint32_t e) -> std::uint32_t {
        const std::uint32_t a = tcc ? std::min<std::uint32_t>(255u, ((e >> 24) & 0xFFu) * 255u / 128u) : 255u;
        return (e & 0x00FFFFFFu) | (a << 24);
    };
    const std::uint32_t base = tbp * 256u;
    if (psm == PSMT8) {
        std::uint32_t pal[256];
        for (std::uint32_t i = 0; i < 256u; ++i) pal[i] = pack_rgba(clut32 ? s.clut[i] : expand16(s.clut[i], s.texa));
        const std::uint32_t per_row = std::max(1u, (tbw * 64u) / 128u);
        for (std::uint32_t y = 0; y < rows; ++y) {
            const std::uint32_t py = base + (y >> 6) * per_row * 8192u;
            const std::uint32_t *off = g_off8[y & 63u];
            std::uint32_t *row_dst = dst + static_cast<std::size_t>(y) * w;
            for (std::uint32_t x0 = 0; x0 < w; x0 += 128u) {
                const std::uint32_t page = py + (x0 >> 7) * 8192u;
                const std::uint32_t lim = std::min(128u, w - x0);
                if (ix) {
                    std::uint8_t *row_ix = ix + static_cast<std::size_t>(y) * w + x0;
                    for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pal[row_ix[lx] = g_memory[wrap(page + off[lx])]];
                } else {
                    for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pal[g_memory[wrap(page + off[lx])]];
                }
            }
        }
        return;
    }
    if (psm == PSMT4) {
        std::uint32_t pal[16];
        for (std::uint32_t i = 0; i < 16u; ++i) {
            const std::uint32_t e = s.clut[((csa & 15u) * 16u + i) & 511u];
            pal[i] = pack_rgba(clut32 ? e : expand16(e, s.texa));
        }
        const std::uint32_t per_row = std::max(1u, (tbw * 64u) / 128u);
        for (std::uint32_t y = 0; y < rows; ++y) {
            const std::uint32_t py = base + (y >> 7) * per_row * 8192u;
            const std::uint32_t *off = g_off4[y & 127u];
            std::uint32_t *row_dst = dst + static_cast<std::size_t>(y) * w;
            for (std::uint32_t x0 = 0; x0 < w; x0 += 128u) {
                const std::uint32_t page = py + (x0 >> 7) * 8192u;
                const std::uint32_t lim = std::min(128u, w - x0);
                for (std::uint32_t lx = 0; lx < lim; ++lx) {
                    const std::uint32_t n = off[lx];
                    const std::uint8_t b = g_memory[wrap(page + (n >> 1))];
                    const std::uint8_t v = (n & 1u) ? (b >> 4) : (b & 15u);
                    if (ix) ix[static_cast<std::size_t>(y) * w + x0 + lx] = v;
                    row_dst[x0 + lx] = pal[v];
                }
            }
        }
        return;
    }
    if (psm == PSMCT32) {
        const std::uint32_t per_row = std::max(1u, (tbw * 64u) / 64u);
        for (std::uint32_t y = 0; y < rows; ++y) {
            const std::uint32_t py = base + (y >> 5) * per_row * 8192u;
            const std::uint32_t *off = g_off32[y & 31u];
            std::uint32_t *row_dst = dst + static_cast<std::size_t>(y) * w;
            for (std::uint32_t x0 = 0; x0 < w; x0 += 64u) {
                const std::uint32_t page = py + (x0 >> 6) * 8192u;
                const std::uint32_t lim = std::min(64u, w - x0);
                for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pack_rgba(get<std::uint32_t>(page + off[lx]));
            }
        }
        return;
    }
    if (psm == PSMCT16 || psm == PSMCT16S) {
        const auto &tbl = (psm == PSMCT16) ? g_off16 : g_off16s;
        const std::uint32_t per_row = std::max(1u, (tbw * 64u) / 64u);
        for (std::uint32_t y = 0; y < rows; ++y) {
            const std::uint32_t py = base + (y >> 6) * per_row * 8192u;
            const std::uint32_t *off = tbl[y & 63u];
            std::uint32_t *row_dst = dst + static_cast<std::size_t>(y) * w;
            for (std::uint32_t x0 = 0; x0 < w; x0 += 64u) {
                const std::uint32_t page = py + (x0 >> 6) * 8192u;
                const std::uint32_t lim = std::min(64u, w - x0);
                for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pack_rgba(expand16(get<std::uint16_t>(page + off[lx]), s.texa));
            }
        }
        return;
    }
    if (psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH) {
        std::uint32_t pal[256];
        if (psm == PSMT8H) {
            for (std::uint32_t i = 0; i < 256u; ++i) pal[i] = pack_rgba(clut32 ? s.clut[i] : expand16(s.clut[i], s.texa));
        } else {
            for (std::uint32_t i = 0; i < 16u; ++i) {
                const std::uint32_t e = s.clut[((csa & 15u) * 16u + i) & 511u];
                pal[i] = pack_rgba(clut32 ? e : expand16(e, s.texa));
            }
        }
        const std::uint32_t per_row = std::max(1u, (tbw * 64u) / 64u);
        for (std::uint32_t y = 0; y < rows; ++y) {
            const std::uint32_t py = base + (y >> 5) * per_row * 8192u;
            const std::uint32_t *off = g_off32[y & 31u];
            std::uint32_t *row_dst = dst + static_cast<std::size_t>(y) * w;
            std::uint8_t *row_ix = ix ? (ix + static_cast<std::size_t>(y) * w) : nullptr;
            for (std::uint32_t x0 = 0; x0 < w; x0 += 64u) {
                const std::uint32_t page = py + (x0 >> 6) * 8192u;
                const std::uint32_t lim = std::min(64u, w - x0);
                if (psm == PSMT8H) {
                    if (row_ix) {
                        for (std::uint32_t lx = 0; lx < lim; ++lx) {
                            const std::uint8_t v = g_memory[wrap(page + off[lx] + 3u)];
                            row_ix[x0 + lx] = v;
                            row_dst[x0 + lx] = pal[v];
                        }
                    } else {
                        for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pal[g_memory[wrap(page + off[lx] + 3u)]];
                    }
                } else if (psm == PSMT4HL) {
                    if (row_ix) {
                        for (std::uint32_t lx = 0; lx < lim; ++lx) {
                            const std::uint8_t v = g_memory[wrap(page + off[lx] + 3u)] & 15u;
                            row_ix[x0 + lx] = v;
                            row_dst[x0 + lx] = pal[v];
                        }
                    } else {
                        for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pal[g_memory[wrap(page + off[lx] + 3u)] & 15u];
                    }
                } else {
                    if (row_ix) {
                        for (std::uint32_t lx = 0; lx < lim; ++lx) {
                            const std::uint8_t v = g_memory[wrap(page + off[lx] + 3u)] >> 4;
                            row_ix[x0 + lx] = v;
                            row_dst[x0 + lx] = pal[v];
                        }
                    } else {
                        for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pal[g_memory[wrap(page + off[lx] + 3u)] >> 4];
                    }
                }
            }
        }
        return;
    }
    if (psm == PSMCT24) {
        const std::uint32_t per_row = std::max(1u, (tbw * 64u) / 64u);
        const std::uint32_t a_bits = (static_cast<std::uint32_t>(s.texa) & 0xFFu) << 24;
        for (std::uint32_t y = 0; y < rows; ++y) {
            const std::uint32_t py = base + (y >> 5) * per_row * 8192u;
            const std::uint32_t *off = g_off32[y & 31u];
            std::uint32_t *row_dst = dst + static_cast<std::size_t>(y) * w;
            for (std::uint32_t x0 = 0; x0 < w; x0 += 64u) {
                const std::uint32_t page = py + (x0 >> 6) * 8192u;
                const std::uint32_t lim = std::min(64u, w - x0);
                for (std::uint32_t lx = 0; lx < lim; ++lx) row_dst[x0 + lx] = pack_rgba((get<std::uint32_t>(page + off[lx]) & 0xFFFFFFu) | a_bits);
            }
        }
        return;
    }
    for (std::uint32_t y = 0; y < rows; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint32_t raw = read_pixel(psm, tbp, tbw, x, y);
            if (ix) ix[static_cast<std::size_t>(y) * w + x] = static_cast<std::uint8_t>(psm == PSMT8H ? (raw & 255u) : (raw & 15u));
            std::uint32_t e;
            switch (psm) {
            case PSMT8H: e = s.clut[raw & 255u]; e = clut32 ? e : expand16(e, s.texa); break;
            case PSMT4HL: case PSMT4HH: e = s.clut[((csa & 15u) * 16u + (raw & 15u)) & 511u]; e = clut32 ? e : expand16(e, s.texa); break;
            case PSMCT24: e = (raw & 0xFFFFFFu) | ((static_cast<std::uint32_t>(s.texa) & 0xFFu) << 24); break;
            default: e = raw; break;
            }
            dst[static_cast<std::size_t>(y) * w + x] = pack_rgba(e);
        }
}

// PS2_HD_FONT=<folder> with cells.tsv (codepoint, cell x, y, ink box x0 y0 x1 y1 in sheet pixels) and glyphs4x.cov (4096 x 1024
// bytes: each letter drawn from a real typeface at 4x, value = coverage). Star Ocean 3's font lives in the top 256 rows of a
// 1024x1024 sheet, in a new palette for every text colour. The first time a shape reads such a sheet under a new key, the sheet's
// top is checked against the letter boxes, and if it is the font a 4096x1024 HD copy is made in memory: each listed letter
// redrawn from the coverage in this palette's own text colour (and background, for sheets whose shapes are in the colours), the
// rest of the cells enlarged smoothly. Every text colour gets the HD letters, not only the ones in a prepared pack.
#ifdef PS2_GPU
namespace hdfont {

constexpr std::uint32_t kScale = 4, kCell = 24, kRows = 256, kSheet = 1024, kAtlasW = kSheet * kScale, kAtlasH = kRows * kScale;
struct Cell { std::uint32_t cx, cy, ix0, iy0, ix1, iy1; };
std::vector<Cell> g_cells;
std::vector<std::uint8_t> g_cov;
std::vector<float> g_cov1;  // 1x downsampled coverage (kSheet x kRows) for per-cell glyph verification
std::unordered_set<std::uint64_t> g_done;
std::unordered_set<std::uint64_t> g_font_keys;  // keys that got the HD font: PS2_TEX_DUMP leaves them out (nothing to upscale)

bool load() {
    static int state = -1;
    if (state >= 0) return state == 1;
    state = 0;
    const std::string dir = os::env("PS2_HD_FONT");
    if (dir.empty() || dir == "0") return false;
    if (std::FILE *f = os::open((dir + "/cells.tsv").c_str(), "rb")) {
        char line[256];
        while (std::fgets(line, sizeof line, f)) {
            unsigned cp, cx, cy, x0, y0, x1, y1;  // a font column may follow (it only matters to the drawing script)
            if (std::sscanf(line, "%u %u %u %u %u %u %u", &cp, &cx, &cy, &x0, &y0, &x1, &y1) == 7 && cy + kCell <= kRows && cx + kCell <= kSheet)
                g_cells.push_back({cx, cy, x0, y0, x1, y1});
        }
        std::fclose(f);
    }
    if (std::FILE *f = os::open((dir + "/glyphs4x.cov").c_str(), "rb")) {
        g_cov.resize(static_cast<std::size_t>(kAtlasW) * kAtlasH);
        if (std::fread(g_cov.data(), 1, g_cov.size(), f) != g_cov.size()) g_cov.clear();
        std::fclose(f);
    }
    if (g_cells.size() < 20 || g_cov.empty()) {
        std::fprintf(stderr, "[hdfont] %s: cells.tsv or glyphs4x.cov missing\n", dir.c_str());
        return false;
    }
    g_cov1.resize(static_cast<std::size_t>(kSheet) * kRows);
    for (std::uint32_t y = 0; y < kRows; ++y)
        for (std::uint32_t x = 0; x < kSheet; ++x) {
            std::uint32_t s = 0;
            for (std::uint32_t dy = 0; dy < kScale; ++dy) {
                const std::uint8_t *p = &g_cov[(static_cast<std::size_t>(y * kScale + dy) * kAtlasW) + x * kScale];
                s += p[0] + p[1] + p[2] + p[3];
            }
            g_cov1[static_cast<std::size_t>(y) * kSheet + x] = static_cast<float>(s) * (1.0f / (16.0f * 255.0f));
        }
    std::fprintf(stderr, "[hdfont] %zu letters from %s\n", g_cells.size(), dir.c_str());
    state = 1;
    return true;
}

struct Style { bool ink = false, alpha_mode = false, matched = false; std::uint8_t fg[3] = {}, bg[3] = {}, fa = 255; };

// One cell of the 1x sheet: is a letter drawn there, in which colours, and does its 1x shape match our HD glyph in g_cov.
// Per-cell shape matching prevents replacing context-swapped SO3 header cells (e.g. Main Menu Lv/Next/HP/MP vs Save Lv/Gold/Time/Hp).
Style style_of(const std::vector<std::uint8_t> &crop, const Cell &c, std::uint32_t &inside, std::uint32_t &outside) {
    Style st;
    const auto px = [&](std::uint32_t x, std::uint32_t y) { return &crop[(static_cast<std::size_t>(c.cy + y) * kSheet + c.cx + x) * 4]; };
    std::uint32_t amin = 255, amax = 0, lmin = 0xFFFF, lmax = 0;
    for (std::uint32_t y = 0; y < kCell; ++y)
        for (std::uint32_t x = 0; x < kCell; ++x) {
            const std::uint8_t *p = px(x, y);
            amin = std::min<std::uint32_t>(amin, p[3]); amax = std::max<std::uint32_t>(amax, p[3]);
            const std::uint32_t l = p[0] * 3u + p[1] * 6u + p[2];
            lmin = std::min(lmin, l); lmax = std::max(lmax, l);
        }
    st.alpha_mode = amax - amin > 60;
    if (!st.alpha_mode && lmax - lmin < 60) return st;
    st.ink = true;
    const float inv_span = 1.0f / static_cast<float>(std::max<std::uint32_t>(1u, st.alpha_mode ? (amax - amin) : (lmax - lmin)));
    std::uint32_t fs[3] = {}, fn = 0, bs[3] = {}, bn = 0, cell_in = 0, cell_out = 0;
    float dot = 0.0f, nm2 = 0.0f, nc2 = 0.0f;
    for (std::uint32_t y = 0; y < kCell; ++y)
        for (std::uint32_t x = 0; x < kCell; ++x) {
            const std::uint8_t *p = px(x, y);
            const std::uint32_t l = p[0] * 3u + p[1] * 6u + p[2];
            const bool is_fg = st.alpha_mode ? p[3] + 8u >= amax : l >= lmax - (lmax - lmin) / 8u;
            const bool is_bg = !st.alpha_mode && l <= lmin + (lmax - lmin) / 8u;
            const bool half = st.alpha_mode ? p[3] * 2u >= amin + amax : l * 2u >= lmin + lmax;
            if (is_fg) { for (int i = 0; i < 3; ++i) fs[i] += p[i]; ++fn; }
            if (is_bg) { for (int i = 0; i < 3; ++i) bs[i] += p[i]; ++bn; }
            if (half) {
                const std::uint32_t X = c.cx + x, Y = c.cy + y;
                const bool in_box = X + 1 >= c.ix0 && X <= c.ix1 + 1 && Y + 1 >= c.iy0 && Y <= c.iy1 + 1;
                ++(in_box ? cell_in : cell_out);
            }
            const float vm = static_cast<float>(st.alpha_mode ? (p[3] - amin) : (l - lmin)) * inv_span;
            const float vc = g_cov1[static_cast<std::size_t>(c.cy + y) * kSheet + (c.cx + x)];
            dot += vm * vc;
            nm2 += vm * vm;
            nc2 += vc * vc;
        }
    inside += cell_in;
    outside += cell_out;
    const float cos_sim = (nm2 > 1e-6f && nc2 > 1e-6f) ? (dot / std::sqrt(nm2 * nc2)) : 0.0f;
    st.matched = (cell_in > 0u) && (cell_out * 20u <= cell_in) && (cos_sim >= 0.61f);
    for (int i = 0; i < 3; ++i) {
        st.fg[i] = static_cast<std::uint8_t>(fn ? fs[i] / fn : 255);
        st.bg[i] = static_cast<std::uint8_t>(bn ? bs[i] / bn : 0);
    }
    st.fa = static_cast<std::uint8_t>(st.alpha_mode ? amax : px(0, 0)[3]);
    return st;
}

std::uint64_t digest(const std::vector<std::uint8_t> &crop) {
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint8_t b : crop) h = (h ^ b) * 1099511628211ull;
    return h;
}

// A new text colour's HD sheet is built on a background thread (about 50-100 ms of work that stalled the game, and so its sound,
// the moment a menu opened): the game keeps drawing the 1x font meanwhile, and the sheet is handed to the GPU by the game thread
// on the next font shape (drain) once it is ready. Only the 1x crop (a copy) and the read-only letter atlas are used off-thread.
struct Built {
    std::uint64_t digest = 0;
    bool font = false;
    std::uint32_t matched = 0, inked = 0, inside = 0, outside = 0;
    std::vector<std::uint32_t> words;
};
std::mutex g_built_mutex;
std::vector<Built> g_built;
std::atomic<std::uint32_t> g_built_count{0};
std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> g_pending;  // digest -> keys waiting for its sheet (game thread)
std::unordered_set<std::uint64_t> g_made, g_not_font;                      // game thread

std::string sheet_name(std::uint64_t d) {
    char name[40];
    std::snprintf(name, sizeof name, "font_%016llX", static_cast<unsigned long long>(d));
    return name;
}

Built build(std::vector<std::uint8_t> crop, std::uint64_t d);

// Game thread: hand every finished sheet to the GPU under all the keys that asked for it.
void drain() {
    if (g_built_count.load(std::memory_order_acquire) == 0) return;
    std::vector<Built> done;
    {
        std::lock_guard<std::mutex> lock(g_built_mutex);
        done.swap(g_built);
        g_built_count.store(0, std::memory_order_release);
    }
    for (Built &b : done) {
        std::vector<std::uint64_t> keys;
        if (auto it = g_pending.find(b.digest); it != g_pending.end()) {
            keys = std::move(it->second);
            g_pending.erase(it);
        }
        if (!b.font) {
            g_not_font.insert(b.digest);
            for (std::uint64_t key : keys) g_font_keys.erase(key);
            if (os::env("PS2_TEX_DEBUG") == "1")
                std::fprintf(stderr, "[hdfont] not the font: %u matched / %u inked of %zu cells (ink %u in / %u out)\n", b.matched, b.inked, g_cells.size(), b.inside, b.outside);
            continue;
        }
        g_made.insert(b.digest);
        const std::string name = sheet_name(b.digest);
        bool first = true;
        for (std::uint64_t key : keys) {
            g_font_keys.insert(key);
            gpu::add_generated_override(key, kSheet, kSheet, name, kSheet * kScale, kRows * kScale, first ? &b.words : nullptr);
            first = false;
        }
        std::fprintf(stderr, "[hdfont] HD font made for a new text colour (%s, %u/%zu matched letters, built in the background)\n", name.c_str(), b.matched, g_cells.size());
    }
}

void consider(const State &s, std::uint64_t tex0, std::uint64_t key) {
    drain();
    if (!g_done.insert(key).second || !load() || gpu::has_tex_override(key)) return;
    std::vector<std::uint8_t> crop;
    read_rgba(s, tex0, kRows, crop);
    const std::uint64_t d = digest(crop);
    if (g_made.count(d)) { g_font_keys.insert(key); gpu::add_generated_override(key, kSheet, kSheet, sheet_name(d), 0, 0, nullptr); return; }
    if (g_not_font.count(d)) return;
    auto [it, fresh] = g_pending.try_emplace(d);
    it->second.push_back(key);
    g_font_keys.insert(key);  // while its sheet is built: the capture (PS2_TEX_DUMP) leaves it out too
    if (!fresh) return;  // already being built: this key gets it too
    std::thread([crop = std::move(crop), d]() mutable {
        lower_bg_thread_priority();
        Built b = build(std::move(crop), d);
        std::lock_guard<std::mutex> lock(g_built_mutex);
        g_built.push_back(std::move(b));
        g_built_count.store(static_cast<std::uint32_t>(g_built.size()), std::memory_order_release);
    }).detach();
}

// Background thread: check the 1x crop against the letter boxes and, if it is the font, make its 4x sheet.
Built build(std::vector<std::uint8_t> crop, std::uint64_t d) {
    Built out;
    out.digest = d;
    std::vector<Style> styles(g_cells.size());
    std::uint32_t inked = 0, matched = 0, inside = 0, outside = 0;
    for (std::size_t i = 0; i < g_cells.size(); ++i) {
        styles[i] = style_of(crop, g_cells[i], inside, outside);
        inked += styles[i].ink;
        matched += styles[i].matched;
    }
    out.matched = matched;
    out.inked = inked;
    out.inside = inside;
    out.outside = outside;
    // The font: at least 75% of cells pass per-cell box + shape verification against g_cov.
    if (matched * 4u < g_cells.size() * 3u) return out;
    out.font = true;
    // Fast fixed-point 4x bilinear upscale for the base sheet (cells without a matched HD glyph keep their exact original shape).
    const std::uint32_t W = kSheet * kScale, H = kRows * kScale;
    std::vector<std::uint32_t> words(static_cast<std::size_t>(W) * H);
    const auto ps2 = [](std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a) {
        return r | (g << 8) | (b << 16) | (((a * 128u + 127u) / 255u) << 24);
    };
    std::uint32_t x0_lut[W], x1_lut[W], tx_lut[W];
    for (std::uint32_t X = 0; X < W; ++X) {
        const int num = static_cast<int>(X) * 2 - 3;  // (X + 0.5) / 4 - 0.5 == (2*X - 3) / 8
        const int x0 = std::clamp(num >> 3, 0, static_cast<int>(kSheet) - 1);
        const int x1 = std::min(x0 + 1, static_cast<int>(kSheet) - 1);
        x0_lut[X] = static_cast<std::uint32_t>(x0) * 4u;
        x1_lut[X] = static_cast<std::uint32_t>(x1) * 4u;
        tx_lut[X] = (num < 0 || x0 == x1) ? 0u : static_cast<std::uint32_t>(num & 7);
    }
    for (std::uint32_t Y = 0; Y < H; ++Y) {
        const int num = static_cast<int>(Y) * 2 - 3;
        const int y0 = std::clamp(num >> 3, 0, static_cast<int>(kRows) - 1);
        const int y1 = std::min(y0 + 1, static_cast<int>(kRows) - 1);
        const std::uint32_t ty = (num < 0 || y0 == y1) ? 0u : static_cast<std::uint32_t>(num & 7);
        const std::uint32_t ity = 8u - ty;
        const std::uint8_t *row0 = crop.data() + static_cast<std::size_t>(y0) * kSheet * 4u;
        const std::uint8_t *row1 = crop.data() + static_cast<std::size_t>(y1) * kSheet * 4u;
        std::uint32_t *dst = words.data() + static_cast<std::size_t>(Y) * W;
        for (std::uint32_t X = 0; X < W; ++X) {
            const std::uint32_t o0 = x0_lut[X], o1 = x1_lut[X], tx = tx_lut[X], itx = 8u - tx;
            const std::uint32_t w00 = itx * ity, w10 = tx * ity, w01 = itx * ty, w11 = tx * ty;
            const std::uint8_t *a = row0 + o0, *b = row0 + o1, *c = row1 + o0, *e = row1 + o1;
            const std::uint32_t r = (a[0] * w00 + b[0] * w10 + c[0] * w01 + e[0] * w11 + 32u) >> 6;
            const std::uint32_t g = (a[1] * w00 + b[1] * w10 + c[1] * w01 + e[1] * w11 + 32u) >> 6;
            const std::uint32_t bl = (a[2] * w00 + b[2] * w10 + c[2] * w01 + e[2] * w11 + 32u) >> 6;
            const std::uint32_t al = (a[3] * w00 + b[3] * w10 + c[3] * w01 + e[3] * w11 + 32u) >> 6;
            dst[X] = ps2(r, g, bl, al);
        }
    }
    // Crisp SDF-like alpha curve for context-swapped alpha-mode cells (e.g. Main Menu Lv/Next/HP/MP) so they stay sharp at 4x
    // without ever substituting a wrong character.
    std::uint8_t sharp_a[129];
    for (std::uint32_t a = 0; a <= 128u; ++a) {
        const float t = std::clamp((static_cast<float>(a) / 128.0f - 0.30f) / 0.40f, 0.0f, 1.0f);
        const float s_val = t * t * (3.0f - 2.0f * t);
        sharp_a[a] = static_cast<std::uint8_t>(s_val * 128.0f + 0.5f);
    }
    for (std::size_t i = 0; i < g_cells.size(); ++i) {
        const Style &st = styles[i];
        if (!st.ink) continue;
        const Cell &cl = g_cells[i];
        if (!st.matched) {
            if (st.alpha_mode) {
                for (std::uint32_t y = 0; y < kCell * kScale; ++y)
                    for (std::uint32_t x = 0; x < kCell * kScale; ++x) {
                        std::uint32_t &o = words[static_cast<std::size_t>(cl.cy * kScale + y) * W + (cl.cx * kScale + x)];
                        const std::uint32_t a = std::min<std::uint32_t>(128u, (o >> 24) & 0xFFu);
                        o = (o & 0x00FFFFFFu) | (static_cast<std::uint32_t>(sharp_a[a]) << 24);
                    }
            }
            continue;
        }
        for (std::uint32_t y = 0; y < kCell * kScale; ++y)
            for (std::uint32_t x = 0; x < kCell * kScale; ++x) {
                const std::uint32_t X = cl.cx * kScale + x, Y = cl.cy * kScale + y;
                const std::uint32_t cov = g_cov[static_cast<std::size_t>(Y) * kAtlasW + X];
                std::uint32_t &o = words[static_cast<std::size_t>(Y) * W + X];
                if (st.alpha_mode) {
                    o = ps2(st.fg[0], st.fg[1], st.fg[2], (cov * st.fa + 127u) / 255u);
                } else {
                    std::uint32_t ch[3];
                    for (int k = 0; k < 3; ++k) ch[k] = (st.bg[k] * (255u - cov) + st.fg[k] * cov + 127u) / 255u;
                    o = ps2(ch[0], ch[1], ch[2], st.fa);
                }
            }
    }
    out.words = std::move(words);
    return out;
}

}  // namespace hdfont
#endif

#ifdef PS2_GPU
// Source-based HD replacement: match a runtime texture against the decoded FIS images, then crop the corresponding 4x
// source. The sorted 16-pixel signature index (so3tex index) makes the first lookup cheap; candidates are always checked
// against exact RGB before an override is made. PS2_FIS_SRC names the 1x metadata folder, PS2_FIS_HD the 4x PNG folder.
namespace fismatch {

struct Source {
    std::uint32_t w = 0, h = 0, psm = 0;
    std::uint64_t index_offset = 0;
    std::string png;
};
struct Signature {
    std::uint32_t hash = 0, packed = 0;  // packed: (id << 15) | (((y >> 3) & 0x7Fu) << 8) | ((x >> 2) & 0xFFu) -> up to 131,072 sources (<=1024x1024)
};
static_assert(sizeof(Signature) == 8, "the index is an array of 8-byte records");
inline std::uint32_t pack_sig(std::uint32_t id, std::uint32_t x, std::uint32_t y) {
    return (id << 15) | (((y >> 3) & 0x7Fu) << 8) | ((x >> 2) & 0xFFu);
}
inline void unpack_sig(std::uint32_t packed, std::uint32_t &id, std::uint32_t &x, std::uint32_t &y) {
    id = packed >> 15;
    x = (packed & 0xFFu) << 2;
    y = ((packed >> 8) & 0x7Fu) << 3;
}

std::vector<Source> g_sources;
std::vector<Signature> g_signatures;
std::vector<Signature> g_idx_signatures;  // the same 16-texel runs over raw palette indices: finds palette variants (re-tints)
std::vector<std::uint8_t> g_indices;
std::vector<std::uint32_t> g_palettes;
std::string g_hd_dir;
std::atomic<int> g_load_state{-1};  // -1 unstarted, 0 loading in background, 1 ready, 2 disabled/failed

bool palettized(std::uint32_t psm) { return psm == PSMT8 || psm == PSMT4 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH; }

// The extra pack (PS2_EXTRA_HD=<folder>, extra.tsv + 4x PNGs): textures that are not FIS images on the disc (field ground, for
// one), upscaled from captures. Each is named by its "shape": every colour renamed by order of first appearance (row-major), so all
// palette variants (re-tints) of one image share the name; the 4x image is re-tinted to the colours the game draws with now.
// extra.tsv: shape hash (hex), width, height, png, the image's colours in shape order (hex RGB, comma separated).
struct Extra {
    std::uint32_t w = 0, h = 0;
    std::string png;
    std::vector<std::uint32_t> colours;
};
std::unordered_map<std::uint64_t, Extra> g_extra;

// The shape hash of an RGBA texture and its colours in shape order; false for more than 256 colours (not a palette image).
bool shape_of(const std::vector<std::uint8_t> &rgba, std::uint32_t w, std::uint32_t h, std::uint64_t &hash, std::vector<std::uint32_t> &colours,
              std::vector<std::uint8_t> *per_texel = nullptr) {
    std::unordered_map<std::uint32_t, std::uint32_t> ids;
    colours.clear();
    if (per_texel) per_texel->resize(static_cast<std::size_t>(w) * h);
    std::uint64_t hv = 1469598103934665603ull;
    for (std::size_t p = 0; p < static_cast<std::size_t>(w) * h; ++p) {
        const std::uint8_t *c = rgba.data() + p * 4;
        const std::uint32_t rgb = c[0] | (c[1] << 8) | (c[2] << 16);
        auto [it, fresh] = ids.try_emplace(rgb, static_cast<std::uint32_t>(colours.size()));
        if (fresh) {
            if (colours.size() >= 256) return false;
            colours.push_back(rgb);
        }
        if (per_texel) (*per_texel)[p] = static_cast<std::uint8_t>(it->second);
        hv = (hv ^ it->second) * 1099511628211ull;
    }
    hash = hv;
    return true;
}

void load_extra(const std::string &dir) {
    std::ifstream f(os::path(dir + "/extra.tsv"));
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> v;
        std::size_t at = 0;
        for (std::size_t p = line.find('\t'); p != std::string::npos; p = line.find('\t', at)) {
            v.push_back(line.substr(at, p - at));
            at = p + 1;
        }
        v.push_back(line.substr(at));
        if (v.size() < 5) continue;
        Extra e;
        e.w = static_cast<std::uint32_t>(std::strtoul(v[1].c_str(), nullptr, 10));
        e.h = static_cast<std::uint32_t>(std::strtoul(v[2].c_str(), nullptr, 10));
        e.png = dir + "/" + v[3];
        for (std::size_t p = 0; p < v[4].size();) {
            const std::size_t q = v[4].find(',', p);
            e.colours.push_back(static_cast<std::uint32_t>(std::strtoul(v[4].substr(p, q == std::string::npos ? std::string::npos : q - p).c_str(), nullptr, 16)));
            if (q == std::string::npos) break;
            p = q + 1;
        }
        g_extra[std::strtoull(v[0].c_str(), nullptr, 16)] = std::move(e);
    }
    std::fprintf(stderr, "[fis] extra pack: %zu images from %s (all their palette variants)\n", g_extra.size(), dir.c_str());
}

bool read_bytes(const std::string &path, std::vector<std::uint8_t> &out) {
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(os::path(path), ec);
    if (ec) {
        std::fprintf(stderr, "[fis] cannot stat %s: %s\n", path.c_str(), ec.message().c_str());
        return false;
    }
    std::ifstream f(os::path(path), std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "[fis] cannot open %s\n", path.c_str());
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    if (!out.empty()) f.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(out.size()));
    const bool ok = f.good() || f.eof();
    if (!ok) std::fprintf(stderr, "[fis] short read %s: %zu of %zu bytes\n", path.c_str(), static_cast<std::size_t>(f.gcount()), out.size());
    return ok;
}

void start_async_load() {
    int expected = -1;
    if (!g_load_state.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) return;
    std::string src = os::env("PS2_FIS_SRC"), hd = os::env("PS2_FIS_HD");
    if (hd.empty() || hd == "0") {
        g_load_state.store(2, std::memory_order_release);
        return;
    }
    if (src.empty()) src = hd;
    g_hd_dir = hd;
    std::thread([src = std::move(src)] {
        lower_bg_thread_priority();
        std::ifstream manifest(src + "/sources.tsv");
        if (!manifest) {
            g_load_state.store(2, std::memory_order_release);
            return;
        }
        std::fprintf(stderr, "[fis] loading manifest %s (async)\n", (src + "/sources.tsv").c_str());
        std::string line;
        std::getline(manifest, line);
        while (std::getline(manifest, line)) {
            std::vector<std::string> f;
            std::size_t at = 0;
            for (std::size_t p = line.find('\t', at); p != std::string::npos; p = line.find('\t', at)) {
                f.push_back(line.substr(at, p - at));
                at = p + 1;
            }
            f.push_back(line.substr(at));
            if (f.size() < 7) continue;
            Source s;
            s.w = static_cast<std::uint32_t>(std::strtoul(f[1].c_str(), nullptr, 10));
            s.h = static_cast<std::uint32_t>(std::strtoul(f[2].c_str(), nullptr, 10));
            s.psm = static_cast<std::uint32_t>(std::strtoul(f[3].c_str(), nullptr, 10));
            s.index_offset = std::strtoull(f[4].c_str(), nullptr, 10);
            s.png = f[5];
            g_sources.push_back(std::move(s));
        }
        if (g_sources.empty() || !read_bytes(src + "/indices.bin", g_indices)) {
            g_load_state.store(2, std::memory_order_release);
            return;
        }
        std::vector<std::uint8_t> palette_bytes;
        if (!read_bytes(src + "/palettes.bin", palette_bytes)) {
            g_load_state.store(2, std::memory_order_release);
            return;
        }
        g_palettes.resize(palette_bytes.size() / 4);
        std::memcpy(g_palettes.data(), palette_bytes.data(), palette_bytes.size());
        // Build compact 4x8-strided non-uniform signature index off the main thread (~18 MiB).
        g_signatures.clear();
        g_signatures.reserve(3500000);
        for (std::uint32_t id = 0; id < g_sources.size(); ++id) {
            const Source &s = g_sources[id];
            if (s.w < 16 || s.h == 0) continue;
            const std::uint32_t *pal = g_palettes.data() + static_cast<std::size_t>(id) * 256u;
            const std::uint8_t *idx_base = g_indices.data() + s.index_offset;
            for (std::uint32_t y = 0; y < s.h; y += 8) {
                const std::uint8_t *row = idx_base + static_cast<std::size_t>(y) * s.w;
                for (std::uint32_t x = 0; x + 16 <= s.w; x += 4) {
                    const std::uint32_t first_rgb = pal[row[x]] & 0xFFFFFFu;
                    std::uint32_t h = (2166136261u ^ first_rgb) * 16777619u;
                    bool uniform = true;
                    for (int i = 1; i < 16; ++i) {
                        const std::uint32_t rgb = pal[row[x + i]] & 0xFFFFFFu;
                        if (rgb != first_rgb) uniform = false;
                        h = (h ^ rgb) * 16777619u;
                    }
                    if (uniform) continue;
                    if (id < (1u << 17) && x < 1024u && y < 1024u)
                        g_signatures.push_back(Signature{h, pack_sig(id, x, y)});
                }
            }
        }
        std::sort(g_signatures.begin(), g_signatures.end(),
                  [](const Signature &a, const Signature &b) { return a.hash < b.hash || (a.hash == b.hash && a.packed < b.packed); });
        g_signatures.shrink_to_fit();
        // Index runs of the palettized sources: SO3 draws many of them through other palettes (area tint, lighting), which the
        // colour runs above can never find.
        g_idx_signatures.clear();
        for (std::uint32_t id = 0; id < g_sources.size(); ++id) {
            const Source &s = g_sources[id];
            if (s.w < 16 || s.h == 0 || !palettized(s.psm)) continue;
            const std::uint8_t *idx_base = g_indices.data() + s.index_offset;
            for (std::uint32_t y = 0; y < s.h; y += 8) {
                const std::uint8_t *row = idx_base + static_cast<std::size_t>(y) * s.w;
                for (std::uint32_t x = 0; x + 16 <= s.w; x += 4) {
                    bool uniform = true;
                    std::uint32_t h = 2166136261u;
                    for (int i = 0; i < 16; ++i) {
                        if (row[x + i] != row[x]) uniform = false;
                        h = (h ^ row[x + i]) * 16777619u;
                    }
                    if (uniform) continue;
                    if (id < (1u << 17) && x < 1024u && y < 1024u)
                        g_idx_signatures.push_back(Signature{h, pack_sig(id, x, y)});
                }
            }
        }
        std::sort(g_idx_signatures.begin(), g_idx_signatures.end(),
                  [](const Signature &a, const Signature &b) { return a.hash < b.hash || (a.hash == b.hash && a.packed < b.packed); });
        g_idx_signatures.shrink_to_fit();
        std::fprintf(stderr, "[fis] %zu palette-index signatures for re-tinted textures\n", g_idx_signatures.size());
        if (const std::string extra = os::env("PS2_EXTRA_HD"); !extra.empty() && extra != "0") load_extra(extra);
        std::fprintf(stderr, "[fis] ready: %zu sources, %zu compact signatures (%zu MiB)\n", g_sources.size(), g_signatures.size(),
                     (g_signatures.size() * sizeof(Signature)) >> 20);
        g_load_state.store(1, std::memory_order_release);
    }).detach();
}

bool load() {
    const int st = g_load_state.load(std::memory_order_acquire);
    if (st == 1) return true;
    if (st == -1) start_async_load();
    return false;
}

std::uint32_t source_rgb(std::uint32_t id, std::uint32_t at) {
    const Source &s = g_sources[id];
    const std::uint8_t index = g_indices[s.index_offset + at];
    return g_palettes[id * 256 + index] & 0xFFFFFFu;
}

bool is_uniform16(const std::vector<std::uint8_t> &rgba, std::uint32_t start) {
    const std::uint8_t *p0 = rgba.data() + start * 4;
    const std::uint32_t rgb0 = p0[0] | (p0[1] << 8) | (p0[2] << 16);
    for (int i = 1; i < 16; ++i) {
        const std::uint8_t *p = rgba.data() + (start + i) * 4;
        const std::uint32_t rgb = p[0] | (p[1] << 8) | (p[2] << 16);
        if (rgb != rgb0) return false;
    }
    return true;
}

std::uint32_t hash16(const std::vector<std::uint8_t> &rgba, std::uint32_t start) {
    std::uint32_t h = 2166136261u;
    for (int i = 0; i < 16; ++i) {
        const std::uint8_t *p = rgba.data() + (start + i) * 4;
        const std::uint32_t rgb = p[0] | (p[1] << 8) | (p[2] << 16);
        h = (h ^ rgb) * 16777619u;
    }
    return h;
}

bool exact_crop(const std::vector<std::uint8_t> &rgba, std::uint32_t w, std::uint32_t h, std::uint32_t id,
                std::uint32_t cx, std::uint32_t cy) {
    const Source &s = g_sources[id];
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint8_t *p = rgba.data() + (y * w + x) * 4;
            const std::uint32_t rgb = p[0] | (p[1] << 8) | (p[2] << 16);
            if (rgb != source_rgb(id, (cy + y) * s.w + cx + x)) return false;
        }
    return true;
}

bool exact_placed(const std::vector<std::uint8_t> &rgba, std::uint32_t w, std::uint32_t /*h*/, std::uint32_t id,
                  std::uint32_t tx, std::uint32_t ty) {
    const Source &s = g_sources[id];
    for (std::uint32_t y = 0; y < s.h; ++y)
        for (std::uint32_t x = 0; x < s.w; ++x) {
            const std::uint8_t *p = rgba.data() + ((ty + y) * w + tx + x) * 4;
            const std::uint32_t rgb = p[0] | (p[1] << 8) | (p[2] << 16);
            if (rgb != source_rgb(id, y * s.w + x)) return false;
        }
    return true;
}

struct Match {
    std::uint32_t id = ~0u, x = 0, y = 0;
    bool crop = false;
};

// The same search as find() below, over raw palette indices: the texture is a crop of a palettized source, or contains one,
// with the very same indices, whatever palette it is drawn with.
Match find_idx(const std::vector<std::uint8_t> &idx, std::uint32_t w, std::uint32_t h) {
    if (w < 16 || h == 0 || idx.size() < static_cast<std::size_t>(w) * h) return Match{};
    std::uint32_t slot_pos[32] = {};
    bool slot_has[32] = {};
    int filled = 0;
    for (std::uint32_t y = 0; y < h && filled < 32; ++y)
        for (std::uint32_t x = 0; x + 16 <= w && filled < 32; ++x) {
            const std::uint32_t slot = (y & 7u) * 4u + (x & 3u);
            if (slot_has[slot]) continue;
            const std::uint8_t *r = idx.data() + static_cast<std::size_t>(y) * w + x;
            bool uniform = true;
            for (int i = 1; i < 16 && uniform; ++i) uniform = r[i] == r[0];
            if (uniform) continue;
            slot_pos[slot] = y * w + x;
            slot_has[slot] = true;
            ++filled;
        }
    for (int slot = 0; slot < 32; ++slot) {
        if (!slot_has[slot]) continue;
        const std::uint32_t pos = slot_pos[slot], px = pos % w, py = pos / w;
        std::uint32_t pat = 2166136261u;
        for (int i = 0; i < 16; ++i) pat = (pat ^ idx[pos + i]) * 16777619u;
        const auto first = std::lower_bound(g_idx_signatures.begin(), g_idx_signatures.end(), Signature{pat, 0},
                                            [](const Signature &a, const Signature &b) { return a.hash < b.hash || (a.hash == b.hash && a.packed < b.packed); });
        unsigned tested = 0;
        for (auto it = first; it != g_idx_signatures.end() && it->hash == pat && tested < 256; ++it, ++tested) {
            std::uint32_t id = 0, hx = 0, hy = 0;
            unpack_sig(it->packed, id, hx, hy);
            if (id >= g_sources.size()) continue;
            const Source &s = g_sources[id];
            const std::uint8_t *src = g_indices.data() + s.index_offset;
            const std::int64_t sx = static_cast<std::int64_t>(hx) - px, sy = static_cast<std::int64_t>(hy) - py;
            if (s.w >= w && s.h >= h) {
                if (sx < 0 || sy < 0 || sx + w > s.w || sy + h > s.h) continue;
                bool same = true;
                for (std::uint32_t y = 0; y < h && same; ++y)
                    same = std::memcmp(idx.data() + static_cast<std::size_t>(y) * w, src + (sy + y) * s.w + sx, w) == 0;
                if (same) return Match{id, static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sy), true};
            } else {
                const std::int64_t tx = -sx, ty = -sy;
                if (tx < 0 || ty < 0 || tx + s.w > w || ty + s.h > h) continue;
                bool same = true;
                for (std::uint32_t y = 0; y < s.h && same; ++y)
                    same = std::memcmp(idx.data() + (ty + y) * w + tx, src + static_cast<std::size_t>(y) * s.w, s.w) == 0;
                if (same) return Match{id, static_cast<std::uint32_t>(tx), static_cast<std::uint32_t>(ty), false};
            }
        }
    }
    return Match{};
}

// The palette entries a matched region uses: their colour in the source's palette and in the one the game draws with now.
// Empty when they are all the same (no re-tint needed).
gpu::FisTint tint_of(const Match &m, const std::vector<std::uint8_t> &idx, const std::vector<std::uint8_t> &rgba, std::uint32_t w,
                     std::uint32_t h) {
    gpu::FisTint t;
    if (idx.empty()) return t;
    const Source &s = g_sources[m.id];
    std::uint32_t now[256] = {};
    bool seen[256] = {};
    const std::uint32_t x0 = m.crop ? 0 : m.x, y0 = m.crop ? 0 : m.y, cw = m.crop ? w : s.w, chh = m.crop ? h : s.h;
    for (std::uint32_t y = y0; y < y0 + chh && y < h; ++y)
        for (std::uint32_t x = x0; x < x0 + cw && x < w; ++x) {
            const std::uint8_t i = idx[static_cast<std::size_t>(y) * w + x];
            if (seen[i]) continue;
            seen[i] = true;
            const std::uint8_t *p = rgba.data() + (static_cast<std::size_t>(y) * w + x) * 4;
            now[i] = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
        }
    bool differs = false, clear_entry = false;
    std::uint8_t pos[256] = {};
    for (int i = 0; i < 256; ++i) {
        if (!seen[i]) continue;
        // the source palette keeps PS2 alpha (0..128); the game's texture is read with it scaled to 0..255 (read_rgba)
        const std::uint32_t pe = g_palettes[static_cast<std::size_t>(m.id) * 256u + i];
        const std::uint32_t was = (pe & 0xFFFFFFu) | (std::min<std::uint32_t>(255u, (pe >> 24) * 255u / 128u) << 24);
        pos[i] = static_cast<std::uint8_t>(t.src.size());
        t.src.push_back(was);
        t.dst.push_back(now[i]);
        differs |= was != now[i];
        clear_entry |= (now[i] >> 24) < 250u;
    }
    // Same palette as the source, but some of its entries are see-through: the 4x picture still gets that transparency from the
    // palette. A pack image saved without alpha (fully opaque) otherwise drew its clear texels as solid cards (Arias bushes,
    // bug report 2026-11-28); a pack image that has the alpha is not changed by it (each 4x pixel keeps the lower of the two).
    if (!differs && !clear_entry) {
        t.src.clear();
        t.dst.clear();
        return t;
    }
    t.alpha = true;
    t.alpha_only = !differs;
    // the entry of every texel of the replaced region (the whole texture for a crop, the source's rectangle when it is placed)
    t.ids_w = std::min(cw, w - std::min(w, x0));
    t.ids_h = std::min(chh, h - std::min(h, y0));
    t.ids.resize(static_cast<std::size_t>(t.ids_w) * t.ids_h);
    std::uint64_t ih = 1469598103934665603ull;
    for (std::uint32_t y = 0; y < t.ids_h; ++y)
        for (std::uint32_t x = 0; x < t.ids_w; ++x) {
            const std::uint8_t v = pos[idx[static_cast<std::size_t>(y0 + y) * w + x0 + x]];
            t.ids[static_cast<std::size_t>(y) * t.ids_w + x] = v;
            ih = (ih ^ v) * 1099511628211ull;
        }
    t.ids_hash = ih ? ih : 1ull;
    return t;
}

Match find(const std::vector<std::uint8_t> &rgba, std::uint32_t w, std::uint32_t h) {
    if (w < 16 || h == 0) return Match{};
    // Collect up to one non-uniform 16-pixel run for each (x % 4, y % 8) residue class so any crop offset
    // is guaranteed to align with an indexed (sx % 4 == 0, sy % 8 == 0) source anchor.
    std::uint32_t slot_pos[32] = {};
    bool slot_has[32] = {};
    int filled = 0;
    for (std::uint32_t y = 0; y < h && filled < 32; ++y) {
        const std::uint32_t ym = y & 7u;
        if (slot_has[ym * 4u + 0] && slot_has[ym * 4u + 1] && slot_has[ym * 4u + 2] && slot_has[ym * 4u + 3]) continue;
        for (std::uint32_t x = 0; x + 16 <= w && filled < 32; ++x) {
            const std::uint32_t slot = ym * 4u + (x & 3u);
            if (slot_has[slot]) continue;
            const std::uint32_t start = y * w + x;
            if (!is_uniform16(rgba, start)) {
                slot_pos[slot] = start;
                slot_has[slot] = true;
                ++filled;
            }
        }
    }
    for (int slot = 0; slot < 32; ++slot) {
        if (!slot_has[slot]) continue;
        const std::uint32_t pos = slot_pos[slot];
        const std::uint32_t px = pos % w, py = pos / w;
        const std::uint32_t pat_hash = hash16(rgba, pos);
        const auto first = std::lower_bound(g_signatures.begin(), g_signatures.end(), Signature{pat_hash, 0},
                                            [](const Signature &a, const Signature &b) { return a.hash < b.hash || (a.hash == b.hash && a.packed < b.packed); });
        unsigned tested = 0;
        for (auto it = first; it != g_signatures.end() && it->hash == pat_hash && tested < 256; ++it, ++tested) {
            std::uint32_t id = 0, hx = 0, hy = 0;
            unpack_sig(it->packed, id, hx, hy);
            if (id >= g_sources.size()) continue;
            const Source &s = g_sources[id];
            const std::int64_t sx = static_cast<std::int64_t>(hx) - px, sy = static_cast<std::int64_t>(hy) - py;
            if (s.w >= w && s.h >= h) {
                if (sx < 0 || sy < 0 || sx + w > s.w || sy + h > s.h) continue;
                if (exact_crop(rgba, w, h, id, static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sy)))
                    return Match{id, static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sy), true};
            } else {
                const std::int64_t tx = -sx, ty = -sy;
                if (tx < 0 || ty < 0 || tx + s.w > w || ty + s.h > h) continue;
                if (exact_placed(rgba, w, h, id, static_cast<std::uint32_t>(tx), static_cast<std::uint32_t>(ty)))
                    return Match{id, static_cast<std::uint32_t>(tx), static_cast<std::uint32_t>(ty), false};
            }
        }
    }
    return Match{};
}

// A patchwork sheet: Disc 2's map sheets (PSMT4, 512x512) are drawn through a frame where only parts still hold the FIS image that
// was loaded there (other data was loaded over the rest of that graphics memory), so no source matches whole. Runs of 16 indices are
// sampled on a 3 x 5 grid (steps prime to the 4 x 8 anchor grid of the signatures), each hit votes for a placement (source, x, y),
// and the placements (2 votes or more, largest first) keep every 8 x 8 texel block that has the very same raw indices and is not taken
// by an earlier one. Empty when the blocks cover less than 1/16 of the sheet.
struct CompPart {
    Match m;
    std::vector<std::uint8_t> blocks;  // 1 = this 8 x 8 block of the source is in the sheet
    std::uint32_t bw = 0, bh = 0;
};
std::vector<CompPart> find_composite(const std::vector<std::uint8_t> &idx, std::uint32_t w, std::uint32_t h) {
    std::vector<CompPart> out;
    if (w < 32 || h < 32 || idx.size() < static_cast<std::size_t>(w) * h || g_idx_signatures.empty()) return out;
    std::unordered_map<std::uint64_t, std::uint32_t> votes;
    for (std::uint32_t y = 0; y < h; y += 5)
        for (std::uint32_t x = 0; x + 16 <= w; x += 3) {
            const std::uint8_t *r = idx.data() + static_cast<std::size_t>(y) * w + x;
            bool uniform = true;
            for (int i = 1; i < 16 && uniform; ++i) uniform = r[i] == r[0];
            if (uniform) continue;
            std::uint32_t pat = 2166136261u;
            for (int i = 0; i < 16; ++i) pat = (pat ^ r[i]) * 16777619u;
            auto it = std::lower_bound(g_idx_signatures.begin(), g_idx_signatures.end(), Signature{pat, 0},
                                       [](const Signature &a, const Signature &b) { return a.hash < b.hash || (a.hash == b.hash && a.packed < b.packed); });
            for (unsigned tested = 0; it != g_idx_signatures.end() && it->hash == pat && tested < 64; ++it, ++tested) {
                std::uint32_t id = 0, hx = 0, hy = 0;
                unpack_sig(it->packed, id, hx, hy);
                if (id >= g_sources.size()) continue;
                const Source &s = g_sources[id];
                if (s.w * s.h < 256 || s.w > w || s.h > h || hx > x || hy > y) continue;
                const std::uint32_t tx = x - hx, ty = y - hy;
                if (tx + s.w > w || ty + s.h > h) continue;
                ++votes[(static_cast<std::uint64_t>(id) << 40) | (static_cast<std::uint64_t>(tx) << 20) | ty];
            }
        }
    struct Cand {
        std::uint32_t id, x, y, area, votes;
    };
    std::vector<Cand> cands;
    for (const auto &kv : votes) {
        if (kv.second < 2) continue;
        const std::uint32_t id = static_cast<std::uint32_t>(kv.first >> 40);
        cands.push_back({id, static_cast<std::uint32_t>((kv.first >> 20) & 0xFFFFFu), static_cast<std::uint32_t>(kv.first & 0xFFFFFu),
                         g_sources[id].w * g_sources[id].h, kv.second});
    }
    static const bool dbg = os::env("PS2_FIS_DEBUG") == "1";
    if (dbg) {
        // the best-voted placements and how many of their texels agree with the sheet (100% = the source sits whole in it)
        std::vector<std::pair<std::uint32_t, std::uint64_t>> top;
        for (const auto &kv : votes) top.push_back({kv.second, kv.first});
        std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        std::string line;
        for (std::size_t i = 0; i < top.size() && i < 6; ++i) {
            const std::uint32_t id = static_cast<std::uint32_t>(top[i].second >> 40);
            const std::uint32_t tx = static_cast<std::uint32_t>((top[i].second >> 20) & 0xFFFFFu), ty = static_cast<std::uint32_t>(top[i].second & 0xFFFFFu);
            const Source &s = g_sources[id];
            const std::uint8_t *src = g_indices.data() + s.index_offset;
            std::uint64_t same = 0;
            for (std::uint32_t y = 0; y < s.h; ++y)
                for (std::uint32_t x = 0; x < s.w; ++x) same += idx[static_cast<std::size_t>(ty + y) * w + tx + x] == src[static_cast<std::size_t>(y) * s.w + x];
            char b[96];
            std::snprintf(b, sizeof b, " S%u(%ux%u)@%u,%u v%u %.0f%%", id, s.w, s.h, tx, ty, top[i].first, 100.0 * same / (s.w * s.h));
            line += b;
        }
        std::fprintf(stderr, "[fis-comp] %ux%u %zu placements voted:%s\n", w, h, votes.size(), line.c_str());
    }
    std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) { return a.area > b.area || (a.area == b.area && a.votes > b.votes); });
    std::uint64_t covered = 0;
    std::vector<std::uint8_t> taken(static_cast<std::size_t>(w) * h, 0);
    unsigned checked = 0;
    for (const Cand &c : cands) {
        if (out.size() >= 16 || ++checked > 256) break;
        const Source &s = g_sources[c.id];
        const std::uint8_t *src = g_indices.data() + s.index_offset;
        CompPart p;
        p.m = Match{c.id, c.x, c.y, false};
        p.bw = (s.w + 7) / 8;
        p.bh = (s.h + 7) / 8;
        p.blocks.assign(static_cast<std::size_t>(p.bw) * p.bh, 0);
        std::uint32_t textured = 0;  // kept blocks that are not one flat index (those prove the placement)
        std::uint64_t area = 0;
        for (std::uint32_t by = 0; by < p.bh; ++by)
            for (std::uint32_t bx = 0; bx < p.bw; ++bx) {
                const std::uint32_t x0 = bx * 8, y0 = by * 8, bw = std::min(8u, s.w - x0), bh = std::min(8u, s.h - y0);
                bool same = true, flat = true;
                const std::uint8_t first = src[static_cast<std::size_t>(y0) * s.w + x0];
                for (std::uint32_t y = 0; y < bh && same; ++y) {
                    const std::size_t at = static_cast<std::size_t>(c.y + y0 + y) * w + c.x + x0;
                    const std::uint8_t *sr = src + static_cast<std::size_t>(y0 + y) * s.w + x0;
                    same = std::memcmp(idx.data() + at, sr, bw) == 0;
                    for (std::uint32_t x = 0; x < bw && same; ++x) {
                        same = !taken[at + x];
                        flat &= sr[x] == first;
                    }
                }
                if (!same) continue;
                p.blocks[static_cast<std::size_t>(by) * p.bw + bx] = 1;
                textured += flat ? 0u : 1u;
                area += static_cast<std::uint64_t>(bw) * bh;
            }
        if (textured < 4) continue;
        for (std::uint32_t by = 0; by < p.bh; ++by)
            for (std::uint32_t bx = 0; bx < p.bw; ++bx) {
                if (!p.blocks[static_cast<std::size_t>(by) * p.bw + bx]) continue;
                const std::uint32_t x0 = bx * 8, y0 = by * 8, bw = std::min(8u, s.w - x0), bh = std::min(8u, s.h - y0);
                for (std::uint32_t y = 0; y < bh; ++y)
                    std::memset(taken.data() + static_cast<std::size_t>(c.y + y0 + y) * w + c.x + x0, 1, bw);
            }
        covered += area;
        out.push_back(std::move(p));
    }
    if (covered * 16 < static_cast<std::uint64_t>(w) * h) out.clear();
    if (dbg && !out.empty()) std::fprintf(stderr, "[fis-comp] %ux%u kept %zu parts covering %.0f%%\n", w, h, out.size(), 100.0 * covered / (static_cast<double>(w) * h));
    return out;
}

// A matched palettized texture's layout (its raw indices, hashed): SO3 animates some palettes (the field ground changes about every
// 2 s), and each new palette is a new texture key. With the layout known, the next palette skips the full signature search and is
// re-tinted at the front of the match worker queue (off the window/GS thread) while g_fis_last_variant holds the HD image with 0 flicker.
struct Layout {
    std::uint32_t id = 0, x = 0, y = 0;
    bool crop = true;
    std::string extra_png;                       // set: an extra-pack image
    std::vector<std::uint32_t> extra_colours;    // its colours in shape order
    std::uint8_t val_to_shape[256] = {};         // raw index -> shape id (extra pack)
    std::vector<CompPart> comp;                  // set: a patchwork sheet, the source blocks found in it (find_composite)
};
struct PendingMatch {
    std::uint64_t key = 0;
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
    std::vector<std::uint8_t> idx;  // raw palette indices (palettized textures only)
    bool has_layout = false;
    Layout known_layout;
};
struct ReadyMatch {
    std::uint64_t key = 0;
    std::uint32_t w = 0, h = 0, id = 0, x = 0, y = 0;
    bool crop = false;
    std::vector<std::uint8_t> rgba;
    gpu::FisTint tint;
    std::string extra_png;  // set: an extra-pack image (id unused)
    std::vector<gpu::FisPart> parts;  // set: a patchwork sheet (id unused, rgba = the 1x sheet)
    std::vector<CompPart> comp;       // the same parts as placements (for the log)
};
std::unordered_map<std::uint64_t, Layout> g_layouts;  // under g_match_mu

// The parts of a patchwork sheet for the GPU: each found source's 4x PNG, place and tint in this palette.
std::vector<gpu::FisPart> parts_of(const std::vector<CompPart> &comp, const std::vector<std::uint8_t> &idx, const std::vector<std::uint8_t> &rgba,
                                   std::uint32_t w, std::uint32_t h) {
    std::vector<gpu::FisPart> parts;
    for (const CompPart &cp : comp) {
        const Match &c = cp.m;
        gpu::FisPart p;
        p.source_path = g_hd_dir + "/" + g_sources[c.id].png;
        p.x = c.x;
        p.y = c.y;
        p.tint = tint_of(c, idx, rgba, w, h);
        p.blocks = cp.blocks;
        p.blocks_w = cp.bw;
        p.blocks_h = cp.bh;
        parts.push_back(std::move(p));
    }
    return parts;
}

std::uint64_t layout_hash(const std::vector<std::uint8_t> &idx, std::uint32_t w, std::uint32_t h) {
    std::uint64_t v = 1469598103934665603ull ^ (static_cast<std::uint64_t>(w) << 32 | h);
    const std::uint8_t *p = idx.data();
    const std::size_t n = idx.size();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        std::uint64_t chunk = 0;
        std::memcpy(&chunk, p + i, 8);
        v = (v ^ chunk) * 0xBF58476D1CE4E5B9ull;
        v ^= v >> 31;
    }
    for (; i < n; ++i) v = (v ^ p[i]) * 1099511628211ull;
    return v;
}

std::mutex g_match_mu;
std::condition_variable &g_match_cv = *new std::condition_variable;  // never destroyed: the worker threads wait on it for good, and at exit glibc's pthread_cond_destroy waits for its waiters, so a
// static one hung every Linux run after the last frame (the process never ended; ThreeSpark, 2026-11-29). Windows did not show it.
std::deque<PendingMatch> g_match_q;
std::vector<ReadyMatch> g_match_ready;
std::unordered_map<std::uint64_t, std::uint8_t> g_key_state;  // 1=pending, 2=matched, 3=missed (for texdump FIS sync)
std::atomic<bool> g_has_ready{false};
bool g_match_workers = false;

int capture_status(std::uint64_t key) {
    const int st = g_load_state.load(std::memory_order_acquire);
    if (st == 2) return 3;  // FIS disabled: ok to capture immediately
    if (st != 1) return 1;  // FIS still loading: wait
    std::lock_guard<std::mutex> lock(g_match_mu);
    const auto it = g_key_state.find(key);
    return it == g_key_state.end() ? 1 : static_cast<int>(it->second);
}

void start_match_workers_locked() {
    if (g_match_workers) return;
    g_match_workers = true;
    for (int i = 0; i < 2; ++i) {
        std::thread([] {
            lower_bg_thread_priority();
            for (;;) {
                PendingMatch job;
                {
                    std::unique_lock<std::mutex> lock(g_match_mu);
                    g_match_cv.wait(lock, [] { return !g_match_q.empty(); });
                    job = std::move(g_match_q.front());
                    g_match_q.pop_front();
                }
                Match m;
                gpu::FisTint tint;
                std::string extra_png;
                std::vector<CompPart> comp;  // set: a patchwork sheet
                if (job.has_layout) {
                    const Layout &lay = job.known_layout;
                    if (!lay.comp.empty()) {
                        comp = lay.comp;
                        m = Match{0, 0, 0, false};
                    } else if (!lay.extra_png.empty()) {
                        const std::size_t n = lay.extra_colours.size();
                        std::vector<std::uint32_t> now(n, 0);
                        bool seen[256] = {};
                        for (std::size_t p = 0; p < job.idx.size(); ++p) {
                            const std::uint8_t v = job.idx[p];
                            if (seen[v]) continue;
                            seen[v] = true;
                            if (lay.val_to_shape[v] < n) {
                                const std::uint8_t *c = job.rgba.data() + p * 4;
                                now[lay.val_to_shape[v]] = static_cast<std::uint32_t>(c[0] | (c[1] << 8) | (c[2] << 16));
                            }
                        }
                        if (now != lay.extra_colours) {
                            tint.src = lay.extra_colours;
                            tint.dst = std::move(now);
                            tint.ids.resize(job.idx.size());
                            std::uint64_t ih = 1469598103934665603ull;
                            for (std::size_t p = 0; p < job.idx.size(); ++p) {
                                const std::uint8_t s_id = lay.val_to_shape[job.idx[p]];
                                tint.ids[p] = s_id;
                                ih = (ih ^ s_id) * 1099511628211ull;
                            }
                            tint.ids_w = job.w;
                            tint.ids_h = job.h;
                            tint.ids_hash = ih ? ih : 1ull;
                        }
                        m = Match{0, 0, 0, true};
                        extra_png = lay.extra_png;
                    } else {
                        m = Match{lay.id, lay.x, lay.y, lay.crop};
                        tint = tint_of(m, job.idx, job.rgba, job.w, job.h);
                    }
                    static std::atomic<unsigned> told{0};
                    const unsigned t = told.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (t <= 20 || t % 100 == 0)
                        std::fprintf(stderr, "[fis] %016llX -> same layout as an earlier match, re-tinted in background (%u so far)\n",
                                     static_cast<unsigned long long>(job.key), t);
                } else {
                m = find(job.rgba, job.w, job.h);
                if (m.id == ~0u && !job.idx.empty()) {
                    m = find_idx(job.idx, job.w, job.h);
                    if (m.id != ~0u) tint = tint_of(m, job.idx, job.rgba, job.w, job.h);
                }
                if (m.id == ~0u && !g_extra.empty()) {
                    std::uint64_t sh = 0;
                    std::vector<std::uint32_t> now;
                    std::vector<std::uint8_t> per_texel;
                    if (shape_of(job.rgba, job.w, job.h, sh, now, &per_texel)) {
                        const auto ex = g_extra.find(sh);
                        if (ex != g_extra.end() && ex->second.w == job.w && ex->second.h == job.h && ex->second.colours.size() == now.size()) {
                            m = Match{0, 0, 0, true};
                            extra_png = ex->second.png;
                            if (ex->second.colours != now) {
                                tint.src = ex->second.colours;
                                tint.dst = std::move(now);
                                std::uint64_t ih = 1469598103934665603ull;
                                for (std::uint8_t s_id : per_texel) ih = (ih ^ s_id) * 1099511628211ull;
                                tint.ids = std::move(per_texel);  // shape ids = the entries in shape order, the same in every variant
                                tint.ids_w = job.w;
                                tint.ids_h = job.h;
                                tint.ids_hash = ih ? ih : 1ull;
                            }
                        }
                    }
                }
                // PS2_FIS_PATCHWORK=1: sheets that hold only blocks of a source get those blocks in HD (16 MiB per sheet; off by default,
                // since the big misses found so far are pack sources the extractor laid out wrongly, see WORKLIST H-19)
                static const bool patchwork = os::env("PS2_FIS_PATCHWORK") == "1";
                if (m.id == ~0u && patchwork && !job.idx.empty()) {
                    comp = find_composite(job.idx, job.w, job.h);
                    if (!comp.empty()) m = Match{0, 0, 0, false};
                }
                }
                // PS2_FIS_TINT_DUMP=<folder>: the first 60 re-tints as <key>.png (the 1x texture as the game draws it) + <key>.txt (the
                // source, the crop and the colour pairs), to check a re-tinted 4x image against the original offline
                static const std::string tint_dump = os::env("PS2_FIS_TINT_DUMP");
                if (!tint_dump.empty() && !tint.src.empty()) {
                    static std::atomic<int> dumped{0};
                    if (dumped.fetch_add(1) < 60) {
                        std::error_code ec;
                        std::filesystem::create_directories(os::path(tint_dump), ec);
                        char name[32];
                        std::snprintf(name, sizeof name, "%016llX", static_cast<unsigned long long>(job.key));
                        write_png(tint_dump + "/" + name + ".png", job.w, job.h, job.rgba);
                        if (std::FILE *f = os::open((tint_dump + "/" + name + ".txt").c_str(), "wb")) {
                            std::fprintf(f, "source %s\nsize %u %u\nat %u %u crop %d\n", extra_png.empty() ? g_sources[m.id].png.c_str() : extra_png.c_str(),
                                         job.w, job.h, m.x, m.y, m.crop ? 1 : 0);
                            for (std::size_t i = 0; i < tint.src.size(); ++i) std::fprintf(f, "%06X %06X\n", tint.src[i], tint.dst[i]);
                            std::fclose(f);
                        }
                    }
                }
                static const bool dbg = os::env("PS2_FIS_DEBUG") == "1";
                if (dbg && m.id != ~0u && comp.empty() && extra_png.empty() && tint.src.empty() && !job.idx.empty()) {
                    // self-check of the index search: a colour match of a palettized texture must be found by indices too
                    const Match mi = find_idx(job.idx, job.w, job.h);
                    std::fprintf(stderr, "[fis-idxcheck] %016llX %ux%u colour->S%u index->%s%u %s\n", static_cast<unsigned long long>(job.key), job.w, job.h,
                                 m.id, mi.id == ~0u ? "none " : "S", mi.id == ~0u ? 0u : mi.id, mi.id == m.id ? "SAME" : "DIFF");
                }
                if (dbg && m.id == ~0u) {
                    // how many sampled 16-texel runs of the texture exist anywhere in the pack (colours / indices), and in which sources
                    unsigned runs = 0, col_hits = 0, idx_hits = 0, max_idx = 0;
                    std::unordered_map<std::uint32_t, unsigned> per_src;
                    for (std::uint32_t y = 0; y + 1 < job.h; y += 37)
                        for (std::uint32_t x = 0; x + 16 <= job.w; x += 53) {
                            const std::uint32_t at = y * job.w + x;
                            ++runs;
                            const std::uint32_t hc = hash16(job.rgba, at);
                            if (std::binary_search(g_signatures.begin(), g_signatures.end(), Signature{hc, 0},
                                                   [](const Signature &a, const Signature &b) { return a.hash < b.hash; })) ++col_hits;
                            if (job.idx.empty()) continue;
                            std::uint32_t hi = 2166136261u;
                            for (int i = 0; i < 16; ++i) { hi = (hi ^ job.idx[at + i]) * 16777619u; max_idx = std::max<unsigned>(max_idx, job.idx[at + i]); }
                            auto it = std::lower_bound(g_idx_signatures.begin(), g_idx_signatures.end(), Signature{hi, 0},
                                                       [](const Signature &a, const Signature &b) { return a.hash < b.hash; });
                            if (it != g_idx_signatures.end() && it->hash == hi) { ++idx_hits; ++per_src[it->packed >> 15]; }
                        }
                    std::string srcs;
                    for (const auto &kv : per_src) srcs += " S" + std::to_string(kv.first) + "x" + std::to_string(kv.second);
                    std::fprintf(stderr, "[fis-miss] %016llX %ux%u idx=%d runs=%u colour-hits=%u index-hits=%u max-index=%u%s\n",
                                 static_cast<unsigned long long>(job.key), job.w, job.h, job.idx.empty() ? 0 : 1, runs, col_hits, idx_hits, max_idx, srcs.c_str());
                }
                if (m.id == ~0u) {
                    std::lock_guard<std::mutex> lock(g_match_mu);
                    g_key_state[job.key] = 3;
                    continue;
                }
                if (!job.has_layout && !job.idx.empty()) {
                    // remember the layout (the raw indices): its next palettes skip signature search on the match workers
                    Layout lay;
                    lay.id = m.id;
                    lay.x = m.x;
                    lay.y = m.y;
                    lay.crop = m.crop;
                    lay.extra_png = extra_png;
                    lay.comp = comp;
                    if (!extra_png.empty()) {
                        std::uint64_t sh = 0;
                        std::vector<std::uint8_t> per_texel;
                        shape_of(job.rgba, job.w, job.h, sh, lay.extra_colours, &per_texel);
                        const auto ex = g_extra.find(sh);
                        if (ex != g_extra.end()) lay.extra_colours = ex->second.colours;
                        for (std::size_t p = 0; p < per_texel.size(); ++p) lay.val_to_shape[job.idx[p]] = per_texel[p];
                    }
                    const std::uint64_t lh = layout_hash(job.idx, job.w, job.h);
                    std::lock_guard<std::mutex> lock(g_match_mu);
                    g_layouts.emplace(lh, std::move(lay));
                }
                ReadyMatch r;
                r.key = job.key;
                r.w = job.w;
                r.h = job.h;
                r.id = m.id;
                r.x = m.x;
                r.y = m.y;
                r.crop = m.crop;
                r.tint = std::move(tint);
                r.extra_png = std::move(extra_png);
                if (!comp.empty()) {
                    r.parts = parts_of(comp, job.idx, job.rgba, job.w, job.h);
                    r.comp = std::move(comp);
                }
                if (!m.crop) r.rgba = std::move(job.rgba);
                {
                    std::lock_guard<std::mutex> lock(g_match_mu);
                    g_key_state[job.key] = 2;
                    g_match_ready.push_back(std::move(r));
                    g_has_ready.store(true, std::memory_order_release);
                }
            }
        }).detach();
    }
}

void drain_ready() {
    if (!g_has_ready.load(std::memory_order_acquire)) return;
    std::vector<ReadyMatch> ready;
    {
        std::lock_guard<std::mutex> lock(g_match_mu);
        ready.swap(g_match_ready);
        g_has_ready.store(false, std::memory_order_release);
    }
    const bool apply = os::env("PS2_FIS_APPLY") != "0";
    for (const ReadyMatch &r : ready) {
        if (!r.parts.empty()) {
            if (apply) gpu::add_fis_composite(r.key, r.w, r.h, r.rgba, r.parts);
            std::string list;
            std::uint32_t tinted = 0;
            for (std::size_t i = 0; i < r.comp.size(); ++i) {
                if (i < 6) list += " S" + std::to_string(r.comp[i].m.id) + "@" + std::to_string(r.comp[i].m.x) + "," + std::to_string(r.comp[i].m.y);
                tinted += r.parts[i].tint.src.empty() ? 0u : 1u;
            }
            std::fprintf(stderr, "[fis] %016llX -> patchwork %ux%u of %zu sources (%u re-tinted):%s%s\n", static_cast<unsigned long long>(r.key), r.w, r.h,
                         r.comp.size(), tinted, list.c_str(), r.comp.size() > 6 ? " ..." : "");
            continue;
        }
        if (!r.extra_png.empty()) {
            if (apply) gpu::add_fis_override(r.key, r.w, r.h, r.extra_png, 0, 0, true, nullptr, r.tint.src.empty() ? nullptr : &r.tint);
            std::fprintf(stderr, "[fis] %016llX -> extra %s %ux%u%s\n", static_cast<unsigned long long>(r.key), r.extra_png.c_str(), r.w, r.h,
                         r.tint.src.empty() ? "" : " (re-tinted palette variant)");
            continue;
        }
        const Source &source = g_sources[r.id];
        if (apply)
            gpu::add_fis_override(r.key, r.w, r.h, g_hd_dir + "/" + source.png, r.x, r.y, r.crop, r.crop ? nullptr : &r.rgba,
                                  r.tint.src.empty() ? nullptr : &r.tint);
        std::fprintf(stderr, "[fis] %016llX -> S%04u %s %ux%u at %u,%u%s\n", static_cast<unsigned long long>(r.key), r.id, source.png.c_str(), source.w, source.h,
                     r.x, r.y, r.tint.src.empty() ? "" : " (re-tinted palette variant)");
    }
}

void consider(const State &s, std::uint64_t tex0, std::uint64_t key, std::uint32_t w, std::uint32_t h) {
    if (key == 1 || !load()) return;
    drain_ready();
    static std::uint64_t last_key = 0;
    if (key == last_key) return;
    static std::unordered_set<std::uint64_t> done;
    if (done.count(key) || gpu::has_tex_override(key)) {
        last_key = key;
        return;
    }
    if (is_frame_copy(tex0)) {  // the game's own picture, read back and uploaded again: not art, nothing to make HD
        done.insert(key);
        last_key = key;
        static std::uint64_t told = 0;
        if (++told <= 3) std::fprintf(stderr, "[fis] %016llX: a copy of the game's own picture (read back, uploaded again): left alone\n",
                                      static_cast<unsigned long long>(key));
        std::lock_guard<std::mutex> lock(g_match_mu);
        g_key_state[key] = 2;  // like a match: the capture dump skips it
        return;
    }
    // Pace brand-new texture read_rgba() + deferred-page flushes by BOTH count and texels (<= 4 small textures or <= 131K texels/frame)
    // so save-load, area-entry, and 1024x1024 sheet bursts spread smoothly with zero frame hitch.
    static std::uint64_t s_frame = ~0ull;
    static int s_frame_queued = 0;
    static std::uint64_t s_frame_texels = 0;
    const std::uint64_t f = frame_count();
    if (f != s_frame) {
        s_frame = f;
        s_frame_queued = 0;
        s_frame_texels = 0;
    }
    const std::uint64_t texels = static_cast<std::uint64_t>(w) * h;
    if (s_frame_queued >= 4 || (s_frame_queued > 0 && s_frame_texels + texels > 131072ull)) return;
    done.insert(key);
    last_key = key;
    ++s_frame_queued;
    s_frame_texels += texels;
    PendingMatch job;
    job.key = key;
    job.w = w;
    job.h = h;
    read_rgba(s, tex0, h, job.rgba, &job.idx);  // palettized: the raw indices too, for the palette-variant search
    // Hash layout outside g_match_mu so the window/GS thread never blocks match workers while hashing up to 262 KiB.
    const std::uint64_t lh = !job.idx.empty() ? layout_hash(job.idx, w, h) : 0ull;
    {
        std::lock_guard<std::mutex> lock(g_match_mu);
        start_match_workers_locked();
        if (!job.idx.empty()) {
            if (const auto it = g_layouts.find(lh); it != g_layouts.end()) {
                job.has_layout = true;
                job.known_layout = it->second;
            }
        }
        if (job.has_layout) {
            g_key_state[key] = 1;
            g_match_q.push_front(std::move(job));  // high-priority off-thread re-tint; g_fis_last_variant holds HD with 0 flicker
            g_match_cv.notify_one();
        } else if (g_match_q.size() < 256) {
            g_key_state[key] = 1;
            g_match_q.push_back(std::move(job));
            g_match_cv.notify_one();
        } else {
            g_key_state[key] = 3;
        }
    }
}

}  // namespace fismatch
#endif

// Before every textured shape while texhd::g_on: name its texture by content, hand the name to the GPU's .png override loader,
// and with PS2_TEX_DUMP write the texture once as <key>.png + a textures_index.tsv line.
void before_shape(const State &s, std::uint64_t attr, int needed) {
    const Context &c = s.ctx[(attr >> 9) & 1u];
    texhd::note_target(c, s.queue, needed);
    if (!(attr & 0x10u)) return;  // the shape has no texture (TME)
    const std::uint32_t tbp = static_cast<std::uint32_t>(c.tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((c.tex0 >> 14) & 0x3Fu);
    const std::uint32_t psm = static_cast<std::uint32_t>((c.tex0 >> 20) & 0x3Fu);
    const std::uint32_t w = 1u << std::min<std::uint64_t>((c.tex0 >> 26) & 0xFu, 10u), h = 1u << std::min<std::uint64_t>((c.tex0 >> 30) & 0xFu, 10u);
    if (w * h < 64) return;
    std::uint64_t key;
    int band_lo = -1, band_hi = -1;  // the 64-row bands a big sheet's key covers (in the dump's file name), -1: the whole texture
    if (w >= 512 || h >= 512) {
        // the texel rows this shape reads: UV (FST, 12.4 fixed) or ST/Q scaled by the height
        const bool fst = attr & 0x100u;
        float vlo = 1e9f, vhi = -1e9f;
        for (int i = 0; i < needed; ++i) {
            const Vertex &v = s.queue[i];
            const float t = fst ? static_cast<float>(v.v) / 16.0f : (v.q != 0.0f ? v.t / v.q * static_cast<float>(h) : 0.0f);
            vlo = std::min(vlo, t);
            vhi = std::max(vhi, t);
        }
        const auto band_of = [&](float t) { return static_cast<std::uint32_t>(std::clamp(t, 0.0f, static_cast<float>(h - 1u))) / texhd::kBandRows; };
        const std::uint32_t lo = band_of(vlo), hi = band_of(vhi > vlo ? vhi - 0.5f : vhi);
        if (hi - lo <= 3u) {
            key = texhd::region_key(s, c.tex0, lo, hi);
            band_lo = static_cast<int>(lo);
            band_hi = static_cast<int>(hi);
        } else {
            // a shape over most of the sheet (a full-screen logo, a loading picture): the whole sheet names it, as for a small
            // texture; a sheet whose rows keep changing simply gets a new name each time and is left alone
            key = texhd::current_key(s, c.tex0);
        }
    } else {
        key = texhd::current_key(s, c.tex0);  // 1: "no key"
    }
#ifdef PS2_GPU
    if (gpu_on()) {
        if (band_lo >= 0 && band_hi < static_cast<int>(hdfont::kRows / texhd::kBandRows) && key != 1ull && w == hdfont::kSheet && h == hdfont::kSheet)
            hdfont::consider(s, c.tex0, key);
        gpu::set_draw_tex_key(tbp, key);
        if (key != 1ull && !hdfont::g_font_keys.count(key)) fismatch::consider(s, c.tex0, key, w, h);
    }
#endif
    static const std::string dir = os::env("PS2_TEX_DUMP");
    if (dir.empty() || key == 1ull) return;
    static const bool dump_all = os::env("PS2_TEX_DUMP_ALL") == "1";
#ifdef PS2_GPU
    if (hdfont::g_font_keys.count(key)) return;
    // Skip textures already replaced by ui-pack / fis-hd / hdfont unless PS2_TEX_DUMP_ALL=1
    if (!dump_all && gpu::has_tex_override(key)) return;
#endif
    static std::unordered_set<std::uint64_t> seen = [&] {
        std::unordered_set<std::uint64_t> s0;
        if (!dump_all) {
            if (std::FILE *fp = os::open((dir + "/textures_index.tsv").c_str(), "rb")) {
                char line[256];
                while (std::fgets(line, sizeof line, fp)) {
                    unsigned long long k = 0;
                    if (std::sscanf(line, "%llx", &k) == 1 && k) s0.insert(static_cast<std::uint64_t>(k));
                }
                std::fclose(fp);
            }
        }
        return s0;
    }();
    if (seen.count(key)) return;
#ifdef PS2_GPU
    // Wait until async FIS matching finishes so already-HD 3D textures are never dumped before FIS resolves them.
    if (!dump_all && gpu_on()) {
        const int fis_st = fismatch::capture_status(key);
        if (fis_st == 1) return;
        if (fis_st == 2) { seen.insert(key); return; }
    }
#endif
    // Pace texture captures to at most 4 per frame and enforce a disk cap (default 256 MiB, PS2_TEX_DUMP_MAX_MB)
    static const std::uint64_t max_bytes = [] {
        const std::string v = os::env("PS2_TEX_DUMP_MAX_MB");
        const unsigned long mb = v.empty() ? 256ul : std::strtoul(v.c_str(), nullptr, 10);
        return static_cast<std::uint64_t>(mb ? mb : 256ul) * 1024ull * 1024ull;
    }();
    static std::atomic<std::uint64_t> bytes_written{0};
    static bool cap_logged = false;
    if (bytes_written.load(std::memory_order_relaxed) >= max_bytes) {
        if (!cap_logged) {
            cap_logged = true;
            std::fprintf(stderr, "[texdump] reached %llu MiB capture cap in %s\n", static_cast<unsigned long long>(max_bytes >> 20), dir.c_str());
        }
        return;
    }
    static std::uint64_t s_dump_frame = ~0ull;
    static int s_dump_queued = 0;
    const std::uint64_t f = frame_count();
    if (f != s_dump_frame) {
        s_dump_frame = f;
        s_dump_queued = 0;
    }
    if (s_dump_queued >= 4) return;
    seen.insert(key);
    ++s_dump_queued;
    static bool made = false;
    if (!made) {
        std::error_code ec;
        std::filesystem::create_directories(os::path(dir), ec);
        made = true;
    }
    std::vector<std::uint8_t> rgba;
    read_rgba(s, c.tex0, h, rgba);
    char name[48];
    if (band_lo >= 0) std::snprintf(name, sizeof name, "%016llX_b%d-%d.png", static_cast<unsigned long long>(key), band_lo, band_hi);
    else std::snprintf(name, sizeof name, "%016llX.png", static_cast<unsigned long long>(key));
    static const bool raw_dump = os::env("PS2_TEX_DUMP_RAW") == "1";
    if (raw_dump) {
        std::size_t png_sz = 0;
        if (!write_png(dir + "/" + name, w, h, rgba, &png_sz)) return;
        const std::string stem = dir + "/" + std::string(name, std::strlen(name) - 4);
        if (std::FILE *fp = os::open((stem + ".idx").c_str(), "wb")) {
            for (std::uint32_t y = 0; y < h; ++y)
                for (std::uint32_t x = 0; x < w; ++x) {
                    const std::uint8_t v = static_cast<std::uint8_t>(read_pixel(psm, tbp, tbw, x, y));
                    std::fwrite(&v, 1, 1, fp);
                }
            std::fclose(fp);
        }
        if (std::FILE *fp = os::open((stem + ".clut").c_str(), "wb")) {
            std::fwrite(s.clut, sizeof(std::uint32_t), 256, fp);
            std::fclose(fp);
        }
        if (std::FILE *fp = os::open((stem + ".txt").c_str(), "wb")) {
            std::fprintf(fp, "tex0 %016llX\ntbp %u\ntbw %u\npsm %u\nwidth %u\nheight %u\ntcc %u\ncpsm %u\ncsa %u\ntexa %016llX\n",
                         static_cast<unsigned long long>(c.tex0), tbp, tbw, psm, w, h, static_cast<unsigned>((c.tex0 >> 34) & 1u),
                         static_cast<unsigned>((c.tex0 >> 51) & 0xFu), static_cast<unsigned>((c.tex0 >> 56) & 0x1Fu), static_cast<unsigned long long>(s.texa));
            std::fclose(fp);
        }
        if (std::FILE *fp = os::open((dir + "/textures_index.tsv").c_str(), "ab")) {
            std::fprintf(fp, "%016llX\t%u\t%u\t0\t0\t%s\n", static_cast<unsigned long long>(key), w, h, name);
            std::fclose(fp);
        }
        bytes_written.fetch_add(png_sz, std::memory_order_relaxed);
        return;
    }
    // Async background PNG writer: keeps capture = 1 hitch-free on the render thread.
    struct DumpJob {
        std::uint64_t key = 0;
        std::uint32_t w = 0, h = 0;
        std::string name;
        std::vector<std::uint8_t> rgba;
    };
    static std::mutex dump_mu;
    static std::condition_variable dump_cv;
    static std::deque<DumpJob> dump_q;
    static bool dump_worker_started = false;
    {
        std::lock_guard<std::mutex> lock(dump_mu);
        if (!dump_worker_started) {
            dump_worker_started = true;
            std::thread([] {
                unsigned written = 0;
                for (;;) {
                    DumpJob job;
                    {
                        std::unique_lock<std::mutex> lk(dump_mu);
                        dump_cv.wait(lk, [] { return !dump_q.empty(); });
                        job = std::move(dump_q.front());
                        dump_q.pop_front();
                    }
                    if (bytes_written.load(std::memory_order_relaxed) >= max_bytes) continue;
                    const std::string path = dir + "/" + job.name;
                    std::size_t png_sz = 0;
                    if (!write_png(path, job.w, job.h, job.rgba, &png_sz)) continue;
                    bytes_written.fetch_add(png_sz, std::memory_order_relaxed);
                    if (std::FILE *fp = os::open((dir + "/textures_index.tsv").c_str(), "ab")) {
                        std::fprintf(fp, "%016llX\t%u\t%u\t0\t0\t%s\n", static_cast<unsigned long long>(job.key), job.w, job.h, job.name.c_str());
                        std::fclose(fp);
                    }
                    if (++written % 100 == 0) std::fprintf(stderr, "[texdump] %u textures written to %s\n", written, dir.c_str());
                }
            }).detach();
        }
        if (dump_q.size() < 128) {
            dump_q.push_back(DumpJob{key, w, h, name, std::move(rgba)});
            dump_cv.notify_one();
        }
    }
}

}  // namespace texdump

// Called for every primitive; false: skip drawing it (PS2_DRAW_RANGE).
bool draw(const State &s, int needed) {
    if (!traced(g_frame)) [[likely]] return true;
    static const char *range = std::getenv("PS2_DRAW_RANGE");
    static const std::uint64_t first = range ? std::strtoull(range, nullptr, 10) : 0;
    static const std::uint64_t last = range && std::strchr(range, ',') ? std::strtoull(std::strchr(range, ',') + 1, nullptr, 10) : ~0ull;
    static const char *skip = std::getenv("PS2_DRAW_SKIP");
    static const std::uint64_t skip_first = skip ? std::strtoull(skip, nullptr, 10) : 1;
    static const std::uint64_t skip_last = skip && std::strchr(skip, ',') ? std::strtoull(std::strchr(skip, ',') + 1, nullptr, 10) : skip_first;
    const std::uint64_t n = g_number++;
    if (static const char *vd = std::getenv("PS2_DUMP_VU1AT"); vd && std::strchr(vd, ',') && n == std::strtoull(vd, nullptr, 10)) ps2::vu::trace_dump(std::strchr(vd, ',') + 1);
    static const char *dump_at = std::getenv("PS2_DUMP_TEXAT");
    if (dump_at && n == std::strtoull(dump_at, nullptr, 10)) dump_texture(s, s.prmodecont & 1u ? s.prim : (s.prim & 7u) | (s.prmode & ~7ull), dump_at);
    raster::g_probe = raster::Probe{std::getenv("PS2_TRACE_PIXEL") != nullptr, g_frame, n};
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (int i = 0; i < needed; ++i) {
        const int x = (static_cast<int>(s.queue[i].x) - ofx) >> 4, y = (static_cast<int>(s.queue[i].y) - ofy) >> 4;
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
    if (static const char *tv = std::getenv("PS2_TRACE_VERTS"); tv && n >= std::strtoull(tv, nullptr, 10) && n <= (std::strchr(tv, ',') ? std::strtoull(std::strchr(tv, ',') + 1, nullptr, 10) : ~0ull)) {
        std::fprintf(stderr, "[gs-vert] f%llu #%llu", static_cast<unsigned long long>(g_frame), static_cast<unsigned long long>(n));
        for (int i = 0; i < needed; ++i) {
            const Vertex &v = s.queue[i];
            std::fprintf(stderr, " | %.3f %.3f %u %.5f %.5f %.5f", (static_cast<int>(v.x) - ofx) / 16.0, (static_cast<int>(v.y) - ofy) / 16.0, v.z, v.s, v.t, v.q);
        }
        std::fprintf(stderr, "\n");
    }
    std::string state = registers(s, attr);
    { char tail[32]; std::snprintf(tail, sizeof tail, "| vu1pc %X ", ps2::vu::g_trace_vu1_pc); state += tail; }
    if (g_count && state == g_state && n == g_first + g_count) {
        ++g_count;
        g_x0 = std::min(g_x0, x0), g_y0 = std::min(g_y0, y0), g_x1 = std::max(g_x1, x1), g_y1 = std::max(g_y1, y1);
    } else {
        flush();
        g_state.swap(state);
        g_first = n, g_count = 1, g_line_frame = g_frame;
        g_x0 = x0, g_y0 = y0, g_x1 = x1, g_y1 = y1;
        g_vertices.clear();
        for (int i = 0; i < needed; ++i) {
            const Vertex &v = s.queue[i];
            char text[192];
            std::snprintf(text, sizeof text, "v%d %.4g,%.4g z %X rgba %02X%02X%02X%02X stq %.4g,%.4g,%.4g uv %.4g,%.4g ", i, (static_cast<int>(v.x) - ofx) / 16.0,
                          (static_cast<int>(v.y) - ofy) / 16.0, v.z, v.r, v.g, v.b, v.a, v.s, v.t, v.q, v.u / 16.0, v.v / 16.0);
            g_vertices += text;
        }
    }
    return n >= first && n <= last && !(skip && n >= skip_first && n <= skip_last);
}

void transfer(const State &s, std::uint64_t dir) {
    if (!traced(g_frame)) [[likely]] return;
    flush();
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    const std::uint64_t b = s.bitbltbuf;
    std::fprintf(stderr, "[gs-xfer] f%llu after #%llu dir %llu | src bp %llX bw %llu psm %02llX at %llu,%llu | dst bp %llX bw %llu psm %02llX at %llu,%llu | %llux%llu\n",
                 u(g_frame), u(g_number), u(dir & 3u), u(b & 0x3FFFu), u((b >> 16) & 0x3Fu), u((b >> 24) & 0x3Fu), u(s.trxpos & 0x7FFu), u((s.trxpos >> 16) & 0x7FFu),
                 u((b >> 32) & 0x3FFFu), u((b >> 48) & 0x3Fu), u((b >> 56) & 0x3Fu), u((s.trxpos >> 32) & 0x7FFu), u((s.trxpos >> 48) & 0x7FFu), u(s.trxreg & 0xFFFu),
                 u((s.trxreg >> 32) & 0xFFFu));
}

}

// Inlined into the PACKED run (write_packed_run): as a call of its own it cost the ship about 0.15 ms of the drawing thread a frame.
[[gnu::always_inline]] static inline void kick(bool draw) {
    State &s = g_state;
    const std::uint32_t prim = static_cast<std::uint32_t>(s.prim) & 7u;
    const int needed = prim == 0 ? 1 : (prim == 1 || prim == 2 || prim == 6) ? 2 : prim == 7 ? 1 : 3;
    if (s.count < needed) return;
    if (draw) {
        if (texhd::g_on) [[unlikely]] trace::texdump::before_shape(s, s.prmodecont & 1u ? s.prim : (s.prim & 7u) | (s.prmode & ~7ull), needed);
        if (!trace::g_any || trace::draw(s, needed)) {
            if (cpu_raster()) raster::draw(s, s.queue, needed);
#ifdef PS2_GPU
            if (gpu_on()) gpu::draw(s, s.queue, needed);
#endif
        }
        ++g_primitives;
    }
    switch (prim) {
    case 2:
        s.queue[0] = s.queue[1];
        s.count = 1;
        break;
    case 4:
        s.queue[0] = s.queue[1];
        s.queue[1] = s.queue[2];
        s.count = 2;
        break;
    case 5:
        s.queue[1] = s.queue[2];
        s.count = 2;
        break;
    default:
        s.count = 0;
        break;
    }
}

[[gnu::always_inline]] static inline void vertex(std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint8_t f, bool draw) {
    State &s = g_state;
    if (s.count >= 3) s.count = 2;
    Vertex &v = s.queue[s.count++];
    v.x = x;
    v.y = y;
    v.z = z;
    v.f = f;
    v.r = static_cast<std::uint8_t>(s.rgbaq);
    v.g = static_cast<std::uint8_t>(s.rgbaq >> 8);
    v.b = static_cast<std::uint8_t>(s.rgbaq >> 16);
    v.a = static_cast<std::uint8_t>(s.rgbaq >> 24);
    std::uint32_t qbits = static_cast<std::uint32_t>(s.rgbaq >> 32), sbits = static_cast<std::uint32_t>(s.st), tbits = static_cast<std::uint32_t>(s.st >> 32);
    std::memcpy(&v.q, &qbits, 4);
    std::memcpy(&v.s, &sbits, 4);
    std::memcpy(&v.t, &tbits, 4);
    v.u = static_cast<std::uint32_t>(s.uv) & 0x3FFFu;
    v.v = static_cast<std::uint32_t>(s.uv >> 16) & 0x3FFFu;
    kick(draw);
}

static const char *const g_gsseq = std::getenv("PS2_TRACE_GSSEQ");

void write(std::uint32_t reg, std::uint64_t value) {
    State &s = g_state;
    ++g_writes[reg & 127u];
    constexpr std::uint64_t kVertexRegs = (1ull << 0x01) | (1ull << 0x02) | (1ull << 0x03) | (1ull << 0x04) | (1ull << 0x05) | (1ull << 0x0A) | (1ull << 0x0C) | (1ull << 0x0D);
    if (reg >= 64 || !((kVertexRegs >> reg) & 1u)) ++g_setup_generation;
    if (g_gsseq) [[unlikely]] {
        static std::uint64_t n = 0, start = std::strtoull(g_gsseq, nullptr, 10);
        if (++n >= start && n < start + 100000) std::fprintf(stderr, "[gs] w %02X %016llX\n", reg, static_cast<unsigned long long>(value));
    }
    switch (reg) {
    case 0x00:
        s.prim = value;
        s.count = 0;
        break;
    case 0x01: s.rgbaq = value; break;
    case 0x02: s.st = value; break;
    case 0x03: s.uv = value; break;
    case 0x04: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32) & 0xFFFFFFu, static_cast<std::uint8_t>(value >> 56), true); break;
    case 0x05: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32), static_cast<std::uint8_t>(s.fog >> 56), true); break;
    case 0x06: case 0x07:
        s.ctx[reg - 6].tex0 = value;
        load_clut(value);
        break;
    case 0x08: case 0x09: s.ctx[reg - 8].clamp = value; break;
    case 0x0A: s.fog = value; break;
    case 0x0C: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32) & 0xFFFFFFu, static_cast<std::uint8_t>(value >> 56), false); break;
    case 0x0D: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32), static_cast<std::uint8_t>(s.fog >> 56), false); break;
    case 0x14: case 0x15: s.ctx[reg - 0x14].tex1 = value; break;
    case 0x16: case 0x17: {
        Context &c = s.ctx[reg - 0x16];
        const std::uint64_t mask = 0xFFFFFFE0'03F00000ull;
        c.tex0 = (c.tex0 & ~mask) | (value & mask);
        load_clut(c.tex0);
        break;
    }
    case 0x18: case 0x19: s.ctx[reg - 0x18].xyoffset = value; break;
    case 0x1A: s.prmodecont = value; break;
    case 0x1B: s.prmode = value; break;
    case 0x1C: s.texclut = value; break;
    case 0x22: s.scanmsk = value; break;
    case 0x34: case 0x35: s.ctx[reg - 0x34].miptbp1 = value; break;
    case 0x36: case 0x37: s.ctx[reg - 0x36].miptbp2 = value; break;
    case 0x3B: s.texa = value; break;
    case 0x3D: s.fogcol = value; break;
    case 0x3F:
#ifdef PS2_GPU
        if (gpu_on()) gpu::texflush();
#endif
        break;
    case 0x40: case 0x41: s.ctx[reg - 0x40].scissor = value; break;
    case 0x42: case 0x43: s.ctx[reg - 0x42].alpha = value; break;
    case 0x44: s.dimx = value; break;
    case 0x45: s.dthe = value; break;
    case 0x46: s.colclamp = value; break;
    case 0x47: case 0x48: s.ctx[reg - 0x47].test = value; break;
    case 0x49: s.pabe = value; break;
    case 0x4A: case 0x4B: s.ctx[reg - 0x4A].fba = value; break;
    case 0x4C: case 0x4D: s.ctx[reg - 0x4C].frame = value; break;
    case 0x4E: case 0x4F: s.ctx[reg - 0x4E].zbuf = value; break;
    case 0x50: s.bitbltbuf = value; break;
    case 0x51: s.trxpos = value; break;
    case 0x52: s.trxreg = value; break;
    case 0x53:
        if (trace_display()) {
            std::fprintf(stderr, "[gs] trx dir %llu buf 0x%016llX pos 0x%016llX reg 0x%016llX\n", static_cast<unsigned long long>(value & 3u),
                         static_cast<unsigned long long>(s.bitbltbuf), static_cast<unsigned long long>(s.trxpos), static_cast<unsigned long long>(s.trxreg));
        }
        trace::transfer(s, value);
        s.trxdir = value;
        g_transfer = Transfer{};
        g_carried = 0;
#ifdef PS2_GPU
        if (gpu_on()) {
            if ((value & 3u) == 0) gpu::image_begin(s);
            else if ((value & 3u) == 2) gpu::local_copy(s);
            else if ((value & 3u) == 1 && !cpu_raster()) download_source(s);
        }
#endif
        if ((value & 3u) == 0) {
            g_transfer.active = true;
            if (texhd::g_on) texhd::begin_host_upload();
        }
        else if ((value & 3u) == 2) {
            if (cpu_raster()) {
                const std::uint64_t t0_cp = texhd::prof_now();
                local_copy();
                if (texhd::g_on) texhd::note_local_copy_pages(true);
                if (texhd::g_profile) { texhd::g_prof.copy_ns += texhd::prof_now() - t0_cp; ++texhd::g_prof.copy_cpu; }
            } else if (texhd::g_on) {
                const std::uint64_t t0_cp = texhd::prof_now();
                if (texhd::local_copy_source_is_rt()) {
                    texhd::note_local_copy_pages(false);
                    if (texhd::g_profile) { texhd::g_prof.copy_ns += texhd::prof_now() - t0_cp; ++texhd::g_prof.copy_skip; }
                } else {
                    local_copy();
                    texhd::note_local_copy_pages(true);
                    if (texhd::g_profile) { texhd::g_prof.copy_ns += texhd::prof_now() - t0_cp; ++texhd::g_prof.copy_cpu; }
                }
            }
        }
        else if ((value & 3u) == 1) {
            if (texhd::g_on && (!gpu_on() || cpu_raster())) texhd::flush_all_deferred();
            g_transfer.active = true;
        }
        break;
    case 0x54:
        feed_image(reinterpret_cast<const std::uint8_t *>(&value), 8);
        break;
    case 0x60: case 0x61: case 0x62:
        if (!queue::active()) signal(reg, value);
        break;
    default:
        break;
    }
}

// A game that counts FINISH events (Metal Gear Solid 3) would lose those that land while CSR.FINISH is still set from the one
// before: they merge into one. So a FINISH that arrives with the bit set waits and is raised, one by one, as the game clears the
// bit (follows upstream 75ccb0b, where the FINISH is raised at the write itself).
static bool trace_finish() {
    static const bool on = !ps2::os::env("PS2_TRACE_FINISH").empty();   // debugging: one line for every FINISH event and every write to CSR
    return on;
}

void raise_finish() {
    if (trace_finish()) std::fprintf(stderr, "[gs] FINISH event f%llu csr %llX imr %llX pending %u\n", static_cast<unsigned long long>(frame_count()),
                                     static_cast<unsigned long long>(g_csr), static_cast<unsigned long long>(g_imr), g_finish_pending);
    if (g_csr & 2u) ++g_finish_pending;
    else raise(2);
    if (g_finish_queued) {
        --g_finish_queued;
        schedule(hw::kEventGsFinish, now() + kFinishDelay, raise_finish);
    }
}

void signal(std::uint32_t reg, std::uint64_t value) {
    const std::uint32_t mask = static_cast<std::uint32_t>(value >> 32), id = static_cast<std::uint32_t>(value);
    switch (reg) {
    case 0x60:
        g_siglblid = (g_siglblid & ~static_cast<std::uint64_t>(mask)) | (id & mask);
        raise(1);
        break;
    case 0x61:
        // The GS only gets to FINISH after it has drawn what came before, so it must not be visible the
        // moment the DMA starts: ps2sdk's graph_wait_vsync writes CSR back right after starting the DMA,
        // and a FINISH that is already set would be wiped before draw_wait_finish ever sees it.
        // The scheduler keeps one event per id, so a second FINISH written before the first has fired would replace it and one event
        // would be lost; a game that counts them (Metal Gear Solid 3 sends three in a row and waits for all three) then waits for ever.
        // The later ones wait in g_finish_queued and follow one kFinishDelay apart.
        if (scheduled_at(hw::kEventGsFinish) != UINT64_MAX) {
            ++g_finish_queued;
            if (trace_finish()) std::fprintf(stderr, "[gs] FINISH write f%llu queued behind an earlier one (%u waiting)\n",
                                             static_cast<unsigned long long>(frame_count()), g_finish_queued);
        } else schedule(hw::kEventGsFinish, now() + kFinishDelay, raise_finish);
        break;
    case 0x62: {
        const std::uint64_t label = (g_siglblid >> 32 & ~static_cast<std::uint64_t>(mask)) | (id & mask);
        g_siglblid = (g_siglblid & 0xFFFFFFFFull) | (label << 32);
        break;
    }
    default: break;
    }
}

static void write_packed_generic(std::uint32_t reg, const Reg128 &q);

// The register writes of the PACKED mode that make up almost every shape (colour, texture coordinates, vertices) go straight to the code that
// stores them; write() would unpack the vertex words into one 64-bit value just for vertex() to take them apart again. It counts the register
// in g_writes (statistics) and does not change g_setup_generation for these registers, as write() does. The rest, and everything while
// PS2_TRACE_GSSEQ prints the writes, goes the old way.
[[gnu::always_inline]] static inline void packed_one(std::uint32_t reg, const Reg128 &q) {
    State &s = g_state;
    switch (reg) {
    case 0x1: {
        std::uint32_t qbits;
        std::memcpy(&qbits, &s.q, 4);
        s.rgbaq = (q.w[0] & 0xFFu) | ((q.w[1] & 0xFFu) << 8) | ((q.w[2] & 0xFFu) << 16) | ((q.w[3] & 0xFFu) << 24) |
                  (static_cast<std::uint64_t>(qbits) << 32);
        break;
    }
    case 0x2:
        s.st = q.d[0];
        std::memcpy(&s.q, &q.w[2], 4);
        break;
    case 0x3: s.uv = (q.w[0] & 0x3FFFu) | ((q.w[1] & 0x3FFFu) << 16); break;
    case 0x4: {
        const bool adc = (q.d[1] >> 47) & 1u;
        ++g_writes[adc ? 0x0C : 0x04];
        vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, (q.w[2] >> 4) & 0xFFFFFFu, static_cast<std::uint8_t>((q.w[3] >> 4) & 0xFFu), !adc);
        break;
    }
    case 0x5: {
        const bool adc = (q.d[1] >> 47) & 1u;
        ++g_writes[adc ? 0x0D : 0x05];
        vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, q.w[2], static_cast<std::uint8_t>(s.fog >> 56), !adc);
        break;
    }
    default: write_packed_generic(reg, q); break;
    }
}

void write_packed(std::uint32_t reg, const Reg128 &q) {
    if (g_gsseq) [[unlikely]] {
        write_packed_generic(reg, q);
        return;
    }
    packed_one(reg, q);
}

// `count` qwords of PACKED data in a row, the first for descriptor `reg` of `regs` (`nreg` of them): the same writes in the same order as
// write_packed for each one, but one call for the run instead of one per qword. On the God of War ship (about 53,000 small triangles a
// frame, nine qwords each) the calls, the trace check and the reloads around them took about 0.3 ms of the drawing thread a frame.
void write_packed_run(const std::uint8_t *data, std::uint32_t count, std::uint64_t regs, std::uint32_t nreg, std::uint32_t reg) {
    for (std::uint32_t k = 0; k < count; ++k) {
        Reg128 q;
        std::memcpy(&q, data + static_cast<std::size_t>(k) * 16, 16);
        const std::uint32_t r = static_cast<std::uint32_t>(regs >> (reg * 4)) & 0xFu;
        if (g_gsseq) [[unlikely]] write_packed_generic(r, q);
        else packed_one(r, q);
        if (++reg >= nreg) reg = 0;
    }
}

static void write_packed_generic(std::uint32_t reg, const Reg128 &q) {
    State &s = g_state;
    static const char *const seq = std::getenv("PS2_TRACE_GSSEQ");
    if (seq) [[unlikely]] {
        static std::uint64_t n = 0, start = std::strtoull(seq, nullptr, 10);
        if (++n >= start && n < start + 100000) std::fprintf(stderr, "[gs] w %02X %016llX\n", reg, static_cast<unsigned long long>(q.d[0]));
    }
    switch (reg) {
    case 0x0: write(0x00, q.d[0] & 0x7FFu); break;
    case 0x1: {
        std::uint32_t qbits;
        std::memcpy(&qbits, &s.q, 4);
        s.rgbaq = (q.w[0] & 0xFFu) | ((q.w[1] & 0xFFu) << 8) | ((q.w[2] & 0xFFu) << 16) | ((q.w[3] & 0xFFu) << 24) |
                  (static_cast<std::uint64_t>(qbits) << 32);
        break;
    }
    case 0x2:
        s.st = q.d[0];
        std::memcpy(&s.q, &q.w[2], 4);
        break;
    case 0x3: s.uv = (q.w[0] & 0x3FFFu) | ((q.w[1] & 0x3FFFu) << 16); break;
    case 0x4: {
        const std::uint64_t v = (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) |
                                (static_cast<std::uint64_t>((q.w[2] >> 4) & 0xFFFFFFu) << 32) |
                                (static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56);
        write(((q.d[1] >> 47) & 1u) ? 0x0C : 0x04, v);
        break;
    }
    case 0x5: {
        const std::uint64_t v = (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) | (static_cast<std::uint64_t>(q.w[2]) << 32);
        write(((q.d[1] >> 47) & 1u) ? 0x0D : 0x05, v);
        break;
    }
    case 0xA: s.fog = static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56; break;
    case 0xC: write(0x0C, (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) |
                              (static_cast<std::uint64_t>((q.w[2] >> 4) & 0xFFFFFFu) << 32) |
                              (static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56)); break;
    case 0xD: write(0x0D, (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) | (static_cast<std::uint64_t>(q.w[2]) << 32)); break;
    case 0xE: write(static_cast<std::uint32_t>(q.d[1] & 0xFFu), q.d[0]); break;
    case 0xF: break;
    default: write(reg, q.d[0]); break;
    }
}

void write_image(const std::uint8_t *data, std::uint32_t qwords) { feed_image(data, static_cast<std::size_t>(qwords) * 16); }

std::atomic<std::uint32_t> g_downloads{0};

// The depth round trip (issue #122). Digital Devil Saga reads its whole depth buffer back every frame and later
// writes the same bytes back, never looking at them on the EE; waiting for the drawing thread for that was half of its emulation
// thread's time. Here such a download does not wait: the drawing thread copies the depth (every sample) where the download stands in
// the drawing order, and main memory is left as it was under a page guard. Exact for every game, because no one sees the missing bytes:
//  - any touch of the guarded pages (a load or store of the game, a DMA, the IOP, a save state; any thread, any code) stops in the
//    guard handler, which waits for the real bytes, writes them and drops the guard, before the access goes on;
//  - a GIF upload whose data are exactly those bytes (same address, same length, still guarded, so unchanged since the download) is
//    sent as a ticket; the drawing thread puts the saved depth back when that upload is the download's rectangle and format and has
//    had no data yet, and otherwise uploads the real bytes, read from the copy.
// Only rectangles that are whole pages of PSMZ32, PSMZ16 or PSMZ16S, downloaded in one piece into main memory, on the compute path,
// where page guards exist (Windows). Off by default until a game that does depth round trips confirms it: PS2_DEPTH_TRIP=1 turns it on (otherwise every depth download waits, as before); PS2_DEPTH_TRIP_LOG=1
// prints what it did once in a while.
namespace {
namespace trip {
#ifdef PS2_GPU
constexpr std::uint32_t kSlots = gpu::kTripSlots;

bool enabled() {
    static const bool on = [] {
        const char *v = std::getenv("PS2_DEPTH_TRIP");
        return v && std::atoi(v) != 0;
    }();
    return on;
}

bool log_on() {
    static const bool on = [] {
        const char *v = std::getenv("PS2_DEPTH_TRIP_LOG");
        return v && std::atoi(v) != 0;
    }();
    return on;
}

// The download's rectangle as whole pages: first byte and length in graphics memory (equal to the bytes the download gives).
bool shape(std::uint64_t buf, std::uint64_t pos, std::uint64_t reg, std::uint32_t &first, std::uint32_t &bytes) {
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (spsm != PSMZ32 && spsm != PSMZ16 && spsm != PSMZ16S) return false;
    const std::uint32_t ph = spsm == PSMZ32 ? 32u : 64u;  // a page is 64 pixels wide in all three
    if (!sbw || sbp % 32u || ssax || rrw != sbw * 64u || rrw > 2048 || !rrh || ssay % ph || rrh % ph || ssay + rrh > 2048) return false;
    const std::uint64_t at = static_cast<std::uint64_t>(sbp) * 256 + static_cast<std::uint64_t>(ssay / ph) * sbw * 8192;
    const std::uint64_t size = static_cast<std::uint64_t>(rrh / ph) * sbw * 8192;
    if (at + size > kMemorySize) return false;
    first = static_cast<std::uint32_t>(at);
    bytes = static_cast<std::uint32_t>(size);
    return true;
}

// What a download of this rectangle gives, read from g_memory (16- and 32-bit formats: the pixels one after another).
void decode_rect(std::uint64_t buf, std::uint64_t pos, std::uint64_t reg, std::uint8_t *out, std::uint32_t bytes) {
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu;
    const std::uint32_t step = bits_per_pixel(spsm) / 8;
    for (std::uint32_t i = 0; (i + 1) * step <= bytes; ++i) {
        const std::uint32_t v = read_pixel(spsm, sbp, sbw, (ssax + i % rrw) & 0x7FFu, (ssay + i / rrw) & 0x7FFu);
        std::memcpy(out + static_cast<std::size_t>(i) * step, &v, step);
    }
}

struct Payload {
    std::uint64_t buf, pos, reg;
    std::uint32_t slot, id;
};

// The drawing thread's side, one per slot.
struct Slot {
    std::uint32_t id = 0;
    bool saved = false, have_real = false;
    std::uint64_t buf = 0, pos = 0, reg = 0;
    std::uint32_t first = 0, bytes = 0;
    std::vector<std::uint8_t> real;
    std::atomic<std::uint32_t> wanted{0}, ready{0};
};
Slot g_slots[kSlots];
std::atomic<std::uint32_t> g_wants{0};
std::uint32_t g_served = 0;

// The emulation side: downloads whose bytes are not in main memory yet.
struct Armed {
    bool on = false;
    std::uint32_t id = 0;
    std::uint8_t *lo = nullptr, *hi = nullptr;            // the bytes the download wrote
    std::uint8_t *page_lo = nullptr, *page_hi = nullptr;  // the guarded pages around them
};
std::recursive_mutex g_mutex;
Armed g_armed[kSlots];
std::atomic<std::uint32_t> g_armed_count{0};
std::uint32_t g_next_id = 0;

struct Counts {
    std::atomic<std::uint32_t> kept{0}, restored{0}, uploaded{0}, resolved{0}, touches{0};
} g_counts;

bool log_every() {  // PS2_DEPTH_TRIP_LOG=2: after every event (tests/depth_trip.py)
    static const bool on = [] {
        const char *v = std::getenv("PS2_DEPTH_TRIP_LOG");
        return v && std::atoi(v) >= 2;
    }();
    return on;
}

void report() {
    if (!log_on()) return;
    static std::atomic<std::uint32_t> last{0};
    const std::uint32_t kept = g_counts.kept.load();
    if (kept - last.load() < 300 && kept != 1 && !log_every()) return;
    last = kept;
    std::fprintf(stderr, "[depth-trip] frame %llu: %u depth downloads not waited for, %u uploads put back from the copy, %u uploads from its bytes, %u times the game touched them first (%u guard stops)\n",
                 static_cast<unsigned long long>(frame_count()), kept, g_counts.restored.load(), g_counts.uploaded.load(), g_counts.resolved.load(), g_counts.touches.load());
}

// Drawing thread: the real bytes of slot k, from its copy.
void decode(std::uint32_t k) {
    Slot &s = g_slots[k];
    std::vector<std::uint8_t> pages(s.bytes), keep(g_memory + s.first, g_memory + s.first + s.bytes);
    gpu::trip_read(k, s.bytes, pages.data());
    std::memcpy(g_memory + s.first, pages.data(), s.bytes);
    s.real.assign(s.bytes, 0);
    decode_rect(s.buf, s.pos, s.reg, s.real.data(), s.bytes);
    std::memcpy(g_memory + s.first, keep.data(), s.bytes);
    s.have_real = true;
}

void serve(std::uint32_t k) {
    Slot &s = g_slots[k];
    const std::uint32_t want = s.wanted.load(std::memory_order_acquire);
    if (!want || want != s.id || s.ready.load(std::memory_order_acquire) == want || !(s.saved || s.have_real)) return;
    if (!s.have_real) decode(k);
    s.ready.store(want, std::memory_order_release);
    queue::notify(s.ready);
}

void serve_all() {
    const std::uint32_t w = g_wants.load(std::memory_order_acquire);
    if (w == g_served) return;
    g_served = w;
    for (std::uint32_t k = 0; k < kSlots; ++k) serve(k);
}

// Drawing thread, at the download's place in the drawing order.
void on_download(const Payload &p, std::uint32_t qwords) {
    Slot &s = g_slots[p.slot % kSlots];
    s.id = p.id;
    s.saved = s.have_real = false;
    s.buf = p.buf, s.pos = p.pos, s.reg = p.reg;
    if (!shape(p.buf, p.pos, p.reg, s.first, s.bytes)) s.bytes = qwords * 16;
    const bool same = g_transfer.active && (g_state.trxdir & 3u) == 1 && g_state.bitbltbuf == p.buf && g_state.trxpos == p.pos && g_state.trxreg == p.reg &&
                      g_transfer.x == 0 && g_transfer.y == 0 && s.bytes == qwords * 16;
    if (same && gpu_on() && !cpu_raster() && gpu::trip_supported()) {
        g_transfer_stale = false;  // the download started by download_source is not needed
        gpu::trip_save(p.slot % kSlots, s.first, s.bytes);
        s.saved = true;
        g_transfer.active = false;
    } else {  // not the transfer the emulation side saw (never expected): read it as kDownload does, and keep that
        exact_download();
        s.real.assign(static_cast<std::size_t>(qwords) * 16, 0);
        render_read_image(s.real.data(), qwords);
        s.have_real = true;
    }
    serve(p.slot % kSlots);
}

// Any thread but the drawing one: the real bytes of the trip in slot k, id; waits for the drawing thread to reach the download.
std::vector<std::uint8_t> fetch(std::uint32_t k, std::uint32_t id) {
    Slot &s = g_slots[k];
    if (queue::role() == queue::Role::Render) {  // the drawing thread touched the memory itself: it cannot wait for itself
        if (s.id == id && (s.saved || s.have_real)) {
            if (!s.have_real) decode(k);
            return s.real;
        }
        std::fprintf(stderr, "[depth-trip] the drawing thread touched a download it has not reached yet\n");
        return {};
    }
    if (queue::role() == queue::Role::Vu) queue::outbox().flush();  // its held batch may hold the download
    s.wanted.store(id, std::memory_order_release);
    g_wants.fetch_add(1, std::memory_order_acq_rel);
    queue::render().wake();
    for (std::uint32_t r = s.ready.load(std::memory_order_acquire); r != id; r = s.ready.load(std::memory_order_acquire)) queue::wait(s.ready, r);
    return s.real;
}

// Puts the real bytes of every armed trip into main memory and drops the guards. g_mutex held.
void resolve_all() {
    for (std::uint32_t k = 0; k < kSlots; ++k) {
        Armed &a = g_armed[k];
        if (!a.on) continue;
        const std::vector<std::uint8_t> real = fetch(k, a.id);
        queue::guard(a.page_lo, static_cast<std::size_t>(a.page_hi - a.page_lo), false);
        if (real.size() == static_cast<std::size_t>(a.hi - a.lo)) std::memcpy(a.lo, real.data(), real.size());
        a.on = false;
        g_armed_count.fetch_sub(1);
        g_counts.resolved.fetch_add(1);
    }
    report();
}

std::uint8_t *page_down(std::uint8_t *p) { return reinterpret_cast<std::uint8_t *>(reinterpret_cast<std::uintptr_t>(p) & ~(queue::guard_page() - 1)); }
std::uint8_t *page_up(std::uint8_t *p) { return page_down(p + queue::guard_page() - 1); }

bool on_fault(std::uintptr_t address) {
    const std::uintptr_t ram = reinterpret_cast<std::uintptr_t>(g_ram);
    if (address < ram || address >= ram + kRamSize) return false;
    std::lock_guard lock(g_mutex);
    g_counts.touches.fetch_add(1);
    for (const Armed &a : g_armed)
        if (a.on && address >= reinterpret_cast<std::uintptr_t>(a.page_lo) && address < reinterpret_cast<std::uintptr_t>(a.page_hi)) {
            resolve_all();
            return true;
        }
    // Nothing armed there (any more): another thread made it right meanwhile. Nothing else guards main memory, so open the page.
    queue::guard(page_down(reinterpret_cast<std::uint8_t *>(address)), queue::guard_page(), false);
    return true;
}

// Emulation side: any armed trip whose pages meet these bytes is made right first (a download into that memory).
void touch(const std::uint8_t *data, std::size_t bytes) {
    if (!g_armed_count.load(std::memory_order_acquire)) return;
    std::lock_guard lock(g_mutex);
    for (const Armed &a : g_armed)
        if (a.on && a.page_lo < data + bytes && data < a.page_hi) {
            resolve_all();
            return;
        }
}

// Emulation side, for a depth download: true when it was left to the drawing thread.
bool arm(const DownloadKey &key, std::uint8_t *data, std::uint32_t qwords) {
    const std::size_t bytes = static_cast<std::size_t>(qwords) * 16;
    std::uint32_t first = 0, size = 0;
    if (!enabled() || key.offset || !shape(key.buf, key.pos, key.reg, first, size) || size != bytes || !gpu::trip_supported()) return false;
    std::uint8_t *lo = data, *hi = data + bytes, *page_lo = page_down(lo), *page_hi = page_up(hi);
    if (page_lo < g_ram || page_hi > g_ram + kRamSize) return false;
    static const bool handler = (queue::on_guard_fault(on_fault), true);
    (void)handler;
    std::lock_guard lock(g_mutex);
    for (Armed &a : g_armed) {
        if (!a.on || a.page_hi <= page_lo || page_hi <= a.page_lo) continue;
        if (a.lo == lo && a.hi == hi) {  // the same bytes again: the new download overwrites all of them, so the old ones are never seen
            a.on = false;
            g_armed_count.fetch_sub(1);
            continue;
        }
        resolve_all();
        break;
    }
    std::uint32_t slot = kSlots;
    for (std::uint32_t k = 0; k < kSlots && slot == kSlots; ++k)
        if (!g_armed[k].on) slot = k;
    if (slot == kSlots) {
        resolve_all();
        slot = 0;
    }
    if (!queue::guard(page_lo, static_cast<std::size_t>(page_hi - page_lo), true)) return false;
    if (!++g_next_id) ++g_next_id;
    g_armed[slot] = Armed{true, g_next_id, lo, hi, page_lo, page_hi};
    g_armed_count.fetch_add(1);
    const Payload p{key.buf, key.pos, key.reg, slot, g_next_id};
    queue::post(queue::kDownloadTrip, qwords, 0, &p, sizeof p);
    g_counts.kept.fetch_add(1);
    report();
    return true;
}
#else
void serve_all() {}
void touch(const std::uint8_t *, std::size_t) {}
bool arm(const DownloadKey &, std::uint8_t *, std::uint32_t) { return false; }
#endif
}  // namespace trip
}  // namespace

bool trip_match(const std::uint8_t *data, std::uint32_t qwc, TripTicket &ticket) {
#ifdef PS2_GPU
    if (!trip::g_armed_count.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(trip::g_mutex);
    for (std::uint32_t k = 0; k < trip::kSlots; ++k) {
        const trip::Armed &a = trip::g_armed[k];
        if (a.on && a.lo == data && a.hi == data + static_cast<std::size_t>(qwc) * 16) {
            ticket = TripTicket{k, a.id};
            return true;
        }
    }
#else
    (void)data, (void)qwc, (void)ticket;
#endif
    return false;
}

std::vector<std::uint8_t> trip_fetch(const TripTicket &ticket) {
#ifdef PS2_GPU
    return trip::fetch(ticket.slot % trip::kSlots, ticket.id);
#else
    (void)ticket;
    return {};
#endif
}

bool trip_restore(const TripTicket &ticket, std::uint32_t qwc) {
#ifdef PS2_GPU
    trip::Slot &s = trip::g_slots[ticket.slot % trip::kSlots];
    if (s.id != ticket.id || !s.saved || static_cast<std::size_t>(qwc) * 16 != s.bytes) return false;
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const bool same = g_transfer.active && (g_state.trxdir & 3u) == 0 && ((buf >> 32) & 0x3FFFu) == (s.buf & 0x3FFFu) && ((buf >> 48) & 0x3Fu) == ((s.buf >> 16) & 0x3Fu) &&
                      ((buf >> 56) & 0x3Fu) == ((s.buf >> 24) & 0x3Fu) && ((pos >> 32) & 0x7FFu) == (s.pos & 0x7FFu) && ((pos >> 48) & 0x7FFu) == ((s.pos >> 16) & 0x7FFu) &&
                      (reg & 0xFFFu) == (s.reg & 0xFFFu) && ((reg >> 32) & 0xFFFu) == ((s.reg >> 32) & 0xFFFu);
    if (!same || !gpu::trip_restore(ticket.slot % trip::kSlots, s.first, s.bytes)) return false;
    g_transfer.active = false;
    trip::g_counts.restored.fetch_add(1);
    trip::report();
    return true;
#else
    (void)ticket, (void)qwc;
    return false;
#endif
}

const std::vector<std::uint8_t> &trip_bytes(const TripTicket &ticket) {
    static const std::vector<std::uint8_t> none;
#ifdef PS2_GPU
    trip::Slot &s = trip::g_slots[ticket.slot % trip::kSlots];
    if (s.id != ticket.id || !(s.saved || s.have_real)) {
        std::fprintf(stderr, "[depth-trip] an upload ticket for a download the drawing thread does not have\n");
        return none;
    }
    if (!s.have_real) trip::decode(ticket.slot % trip::kSlots);
    trip::g_counts.uploaded.fetch_add(1);
    trip::report();
    return s.real;
#else
    (void)ticket;
    return none;
#endif
}

void read_image(std::uint8_t *data, std::uint32_t qwords) {
    if (!queue::active()) {
        render_read_image(data, qwords);
        return;
    }
    DownloadKey key = g_shadow;
    key.qwords = qwords;
    g_shadow.offset += qwords * 16;
    const std::size_t bytes = static_cast<std::size_t>(qwords) * 16;
    const std::uint32_t kind = static_cast<std::uint32_t>(key.buf >> 24) & 0x3Fu;
    if ((kind == PSMZ32 || kind == PSMZ16 || kind == PSMZ16S) && trip::arm(key, data, qwords)) return;
    trip::touch(data, bytes);  // a download into memory a depth trip still holds: that one is made right first
    // A depth buffer is always read as it is now: a game that reads its depth and writes it back (Digital Devil Saga does it in
    // every frame) would otherwise put the depth of the frame before back and draw against it (lights that are tested against
    // the ceiling go missing while the camera moves).
    const std::uint32_t spsm = static_cast<std::uint32_t>(key.buf >> 24) & 0x3Fu;
    const bool depth = spsm == PSMZ32 || spsm == PSMZ24 || spsm == PSMZ16 || spsm == PSMZ16S;
    // Full-screen depth round-trips (e.g. Digital Devil Saga) must stay exact; tiny read-only depth probes (e.g. SO3 battle's
    // 16x16 = 768 B PSMZ24 sun/flare occlusion check every frame) can safely run 1-frame-async via g_download_cache without stalling the GPU!
    const bool small_depth_probe = depth && bytes <= 4096u;
    const bool exact_depth_only = depth && !small_depth_probe;
    static const bool rb_log = std::getenv("PS2_READBACK_LOG") != nullptr;
    auto log_rb = [&](const char *how) {
        static unsigned shown = 0;
        if ((rb_log && (shown < 25 || shown % 50 == 0)) || shown < 6 || shown % 100 == 0) {
            const std::uint32_t sbp = static_cast<std::uint32_t>(key.buf) & 0x3FFFu;
            const std::uint32_t ssax = static_cast<std::uint32_t>(key.pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(key.pos >> 16) & 0x7FFu;
            const std::uint32_t rrw = static_cast<std::uint32_t>(key.reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(key.reg >> 32) & 0xFFFu;
            std::fprintf(stderr, "[readback-gs] #%u f%llu %s spsm=%u sbp=%u @%u,%u %ux%u bytes=%zu depth=%d\n",
                         shown + 1u, static_cast<unsigned long long>(frame_count()), how, spsm, sbp, ssax, ssay, rrw, rrh, bytes, depth ? 1 : 0);
        }
        ++shown;
    };
    if (!exact_depth_only) {
        std::lock_guard lock(g_cache_mutex);
        auto it = std::find_if(g_download_cache.begin(), g_download_cache.end(), [&](const CachedDownload &c) { return c.key == key; });
        if (it == g_download_cache.end() && small_depth_probe) {
            // Sun/lens-flare depth probes shift (ssax, ssay) as the camera pans: reuse the previous frame's probe and refresh async.
            it = std::find_if(g_download_cache.begin(), g_download_cache.end(), [&](const CachedDownload &c) {
                return c.key.buf == key.buf && c.key.reg == key.reg && c.key.offset == key.offset && c.key.qwords == key.qwords;
            });
        }
        if (it != g_download_cache.end() && it->data.size() == bytes && frames_run() - it->frame <= kCacheFrames) {
            std::memcpy(data, it->data.data(), bytes);
            it->key = key;
            it->used = ++g_cache_clock;
            it->frame = frames_run();
            log_rb("cache-async");
            queue::post(queue::kDownloadAsync, qwords, 0, &key, sizeof key);
            return;
        }
    }
    log_rb("sync-wait");
    const std::uint32_t seen = g_downloads.load();
    const std::uintptr_t target = reinterpret_cast<std::uintptr_t>(data);
    queue::post(queue::kDownload, qwords, 0, &target, sizeof target);
    while (g_downloads.load() == seen) queue::wait(g_downloads, seen);
    remember(key, data, bytes);
}

void note_transfer(std::uint32_t reg, std::uint64_t value) {
    switch (reg) {
    case 0x50: g_shadow.buf = value; break;
    case 0x51: g_shadow.pos = value; break;
    case 0x52: g_shadow.reg = value; break;
    default: g_shadow.offset = 0; break;
    }
}

void render_read_image(std::uint8_t *data, std::uint32_t qwords) {
    const std::size_t bytes = static_cast<std::size_t>(qwords) * 16;
    std::memset(data, 0, bytes);
    if (!g_transfer.active || (g_state.trxdir & 3u) != 1) return;
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    const std::uint32_t bits = bits_per_pixel(spsm);
    auto next = [&]() {
        const std::uint32_t v = read_pixel(spsm, sbp, sbw, (ssax + g_transfer.x) & 0x7FFu, (ssay + g_transfer.y) & 0x7FFu);
        if (++g_transfer.x >= rrw) {
            g_transfer.x = 0;
            if (++g_transfer.y >= rrh) g_transfer.active = false;
        }
        return v;
    };
    if (bits == 24) {
        for (std::size_t i = 0; i < bytes && (g_transfer.active || g_carried); ++i) {
            if (!g_carried) {
                const std::uint32_t v = next();
                g_carry[0] = static_cast<std::uint8_t>(v);
                g_carry[1] = static_cast<std::uint8_t>(v >> 8);
                g_carry[2] = static_cast<std::uint8_t>(v >> 16);
                g_carried = 3;
            }
            data[i] = g_carry[3 - g_carried--];
        }
        return;
    }
    for (std::size_t bit = 0; bit + bits <= bytes * 8 && g_transfer.active; bit += bits) {
        const std::uint32_t v = next();
        if (bits == 4) data[bit / 8] |= static_cast<std::uint8_t>((v & 15u) << (bit & 4));
        else std::memcpy(data + bit / 8, &v, bits / 8);
    }
}

std::uint64_t read_privileged(std::uint32_t address) {
    switch (address & 0x1FFFu) {
    case 0x1000: return g_csr | (g_odd_field ? 0x2000u : 0u);
    case 0x1010: return g_imr;
    case 0x1040: return g_busdir;
    case 0x1080: return g_siglblid;
    default: return 0;
    }
}

void write_privileged(std::uint32_t address, std::uint64_t value) {
    switch (address & 0x1FF0u) {
    case 0x0000:
        if (trace_display() && value != g_pmode) std::fprintf(stderr, "[gs] pmode 0x%llX\n", static_cast<unsigned long long>(value));
        g_pmode = value;
        break;
    case 0x0010: g_smode1 = value; break;
    case 0x0020:
        if (trace_display() && value != g_smode2) std::fprintf(stderr, "[gs] smode2 0x%llX\n", static_cast<unsigned long long>(value));
        g_smode2 = value;
        break;
    case 0x0030: g_srfsh = value; break;
    case 0x0040: g_synch1 = value; break;
    case 0x0050: g_synch2 = value; break;
    case 0x0060: g_syncv = value; break;
    case 0x0070:
        if (value != g_dispfb[0]) {
            if (trace_display()) std::fprintf(stderr, "[gs] dispfb1 0x%llX f%llu\n", static_cast<unsigned long long>(value), static_cast<unsigned long long>(frame_count()));
            kernel::pace_picture();  // a new picture shown (the end-of-run count; the hold of a game with a picture pace)
        }
        g_dispfb[0] = value;
        break;
    case 0x0080:
        if (trace_display() && value != g_display[0]) std::fprintf(stderr, "[gs] display1 0x%llX\n", static_cast<unsigned long long>(value));
        g_display[0] = value;
        break;
    case 0x0090:
        if (value != g_dispfb[1]) {
            if (trace_display()) std::fprintf(stderr, "[gs] dispfb2 0x%llX f%llu\n", static_cast<unsigned long long>(value), static_cast<unsigned long long>(frame_count()));
            kernel::pace_picture();  // a new picture shown (the end-of-run count; the hold of a game with a picture pace)
        }
        g_dispfb[1] = value;
        break;
    case 0x00A0:
        if (trace_display() && value != g_display[1]) std::fprintf(stderr, "[gs] display2 0x%llX\n", static_cast<unsigned long long>(value));
        g_display[1] = value;
        break;
    case 0x00B0: g_extbuf = value; break;
    case 0x00C0: g_extdata = value; break;
    case 0x00D0: g_extwrite = value; break;
    case 0x00E0: g_bgcolor = value; break;
    case 0x1000:
        if (trace_finish()) std::fprintf(stderr, "[gs] CSR write %llX f%llu csr %llX pending %u\n", static_cast<unsigned long long>(value),
                                         static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(g_csr), g_finish_pending);
        g_csr &= ~(value & 0x1Fu);
        if ((value & 2u) && g_finish_pending) {
            --g_finish_pending;
            raise(2);
        }
        if (value & 0x200u) {
            g_finish_pending = 0;
            g_finish_queued = 0;
            g_csr = 0x551B4000ull;
            if (queue::active()) queue::post(queue::kSoftReset, 0, 0, nullptr, 0);
            else soft_reset();
        }
        break;
    case 0x1010:
        g_imr = value;
        if (g_csr & ~(g_imr >> 8) & 0x1Fu) hw::intc_raise(0);
        break;
    case 0x1040: g_busdir = value; break;
    case 0x1080: g_siglblid = value; break;
    default: break;
    }
}

void vblank(bool start) {
    if (start) {
        g_odd_field = !g_odd_field;
        raise(8);
        if (queue::active()) queue::post(queue::kVblank, static_cast<std::uint32_t>(frame_count()), 0, nullptr, 0);
        else {
            trace::frame_start(frame_count());
#ifdef PS2_GPU
            if (gpu_on()) gpu::flush();
#endif
        }
    }
}

bool interlaced_odd_field() { return g_odd_field; }

bool attach_window(int kind, void *display, std::uint64_t window, void *surface, const char *selector, std::uint32_t width, std::uint32_t height) {
#ifdef PS2_GPU
    if (gpu::mode() != gpu::Mode::primary) return false;
    const gpu::SurfaceTarget target{static_cast<gpu::SurfaceTarget::Kind>(kind), display, window, surface, selector, width, height};
    return gpu::attach_surface(target);
#else
    (void)kind, (void)display, (void)window, (void)surface, (void)selector, (void)width, (void)height;
    return false;
#endif
}

void resize_window(std::uint32_t width, std::uint32_t height) {
#ifdef PS2_GPU
    gpu::resize_surface(width, height);
#else
    (void)width, (void)height;
#endif
}

double gpu_busy_ms() {
#ifdef PS2_GPU
    return gpu::busy_ms();
#else
    return 0.0;
#endif
}

DisplayRegs display_regs() { return DisplayRegs{g_pmode, g_smode2, {g_dispfb[0], g_dispfb[1]}, {g_display[0], g_display[1]}}; }

bool present() { return present(display_regs()); }

bool present(const DisplayRegs &r) {
#ifdef PS2_GPU
    if (!gpu::has_surface()) return false;
    const int circuit = (r.pmode & 2u) ? 1 : (r.pmode & 1u) ? 0 : -1;
    if (circuit < 0) return true;
    const std::uint64_t fb = r.dispfb[circuit], disp = r.display[circuit];
    const std::uint32_t magh = (static_cast<std::uint32_t>(disp >> 23) & 0xFu) + 1;
    const std::uint32_t width = ((static_cast<std::uint32_t>(disp >> 32) & 0xFFFu) + 1) / magh, height = display_height(disp, r.smode2);
    if (!width || !height || width > 2048 || height > 2048) return true;
    const gpu::DisplaySource src{(static_cast<std::uint32_t>(fb) & 0x1FFu) * 32, static_cast<std::uint32_t>(fb >> 9) & 0x3Fu, static_cast<std::uint32_t>(fb >> 15) & 0x1Fu,
                                 static_cast<std::uint32_t>(fb >> 32) & 0x7FFu, static_cast<std::uint32_t>(fb >> 43) & 0x7FFu, width, height, (r.smode2 & 3u) == 3u, g_odd_field, display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1])};
    return gpu::present(src);
#else
    return false;
#endif
}

bool display(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return display(display_regs(), rgba, width, height); }

bool display(const DisplayRegs &r, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    const int circuit = (r.pmode & 2u) ? 1 : (r.pmode & 1u) ? 0 : -1;
    if (circuit < 0) return false;
    const std::uint64_t fb = r.dispfb[circuit], disp = r.display[circuit];
    const std::uint32_t fbp = static_cast<std::uint32_t>(fb) & 0x1FFu, fbw = static_cast<std::uint32_t>(fb >> 9) & 0x3Fu;
    const std::uint32_t psm = static_cast<std::uint32_t>(fb >> 15) & 0x1Fu;
    const std::uint32_t dbx = static_cast<std::uint32_t>(fb >> 32) & 0x7FFu, dby = static_cast<std::uint32_t>(fb >> 43) & 0x7FFu;
    const std::uint32_t magh = (static_cast<std::uint32_t>(disp >> 23) & 0xFu) + 1;
    const std::uint32_t dw = (static_cast<std::uint32_t>(disp >> 32) & 0xFFFu) + 1;
    width = dw / magh;
    height = display_height(disp, r.smode2);
    if (!width || !height || width > 2048 || height > 2048) return false;
    const bool halved = (r.smode2 & 3u) == 3u;
#ifdef PS2_GPU
    if (gpu_on()) {
        const gpu::DisplaySource src{fbp * 32, fbw, psm, dbx, dby, width, height, halved, g_odd_field, display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1])};
        if (!cpu_raster()) return gpu::display(src, rgba, width, height);
        static const bool compare = std::getenv("PS2_GS_COMPARE") != nullptr;
        std::uint32_t gw = 0, gh = 0;
        if (compare) g_gpu_frame.clear(), gpu::display(src, g_gpu_frame, gw, gh);
    }
#endif
    rgba.resize(static_cast<std::size_t>(width) * height);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint32_t c = read_pixel(psm, fbp * 32, fbw, dbx + x, dby + (halved ? y / 2 : y));
            if (psm == PSMCT16 || psm == PSMCT16S)
                c = ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9) | 0xFF000000u;
            rgba[static_cast<std::size_t>(y) * width + x] = c | 0xFF000000u;
        }
    if (const DisplayOverlay o = display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1]); o.active) {
        const std::uint32_t ofbp = o.fbp, ofbw = o.fbw, opsm = o.psm;
        for (std::uint32_t y = 0; y < o.height; ++y) {
            const std::int32_t py = o.y + static_cast<std::int32_t>(y);
            if (py < 0 || py >= static_cast<std::int32_t>(height)) continue;
            for (std::uint32_t x = 0; x < o.width; ++x) {
                const std::int32_t px = o.x + static_cast<std::int32_t>(x);
                if (px < 0 || px >= static_cast<std::int32_t>(width)) continue;
                std::uint32_t c = read_pixel(opsm, ofbp, ofbw, o.dbx + x, o.dby + (halved ? y / 2 : y));
                if (opsm == PSMCT16 || opsm == PSMCT16S) c = ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9);
                rgba[static_cast<std::size_t>(py) * width + static_cast<std::uint32_t>(px)] = c | 0xFF000000u;
            }
        }
    }
#ifdef PS2_GPU
    if (!g_gpu_frame.empty() && g_gpu_frame.size() == rgba.size()) {
        std::size_t differ = 0;
        int worst = 0;
        for (std::size_t i = 0; i < rgba.size(); ++i) {
            int delta = 0;
            for (int ch = 0; ch < 24; ch += 8)
                delta = std::max(delta, std::abs(static_cast<int>((rgba[i] >> ch) & 0xFFu) - static_cast<int>((g_gpu_frame[i] >> ch) & 0xFFu)));
            if (delta > 2) ++differ;
            worst = std::max(worst, delta);
        }
        std::fprintf(stderr, "[gs] gpu differs in %zu of %zu pixels (max %d)\n", differ, rgba.size(), worst);
        if (std::strcmp(std::getenv("PS2_GS_COMPARE"), "show") == 0) rgba.swap(g_gpu_frame);
    }
#endif
    return true;
}

bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return copy_frame(display_regs(), rgba, width, height); }

bool copy_frame(const DisplayRegs &r, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    static std::vector<std::uint32_t> previous;
    bool got = false;
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster()) {
        const int circuit = (r.pmode & 2u) ? 1 : (r.pmode & 1u) ? 0 : -1;
        if (circuit < 0) return false;
        const std::uint64_t fb = r.dispfb[circuit], disp = r.display[circuit];
        const std::uint32_t magh = (static_cast<std::uint32_t>(disp >> 23) & 0xFu) + 1;
        const std::uint32_t w = ((static_cast<std::uint32_t>(disp >> 32) & 0xFFFu) + 1) / magh, h = display_height(disp, r.smode2);
        if (!w || !h || w > 2048 || h > 2048) return false;
        const gpu::DisplaySource src{(static_cast<std::uint32_t>(fb) & 0x1FFu) * 32, static_cast<std::uint32_t>(fb >> 9) & 0x3Fu, static_cast<std::uint32_t>(fb >> 15) & 0x1Fu,
                                     static_cast<std::uint32_t>(fb >> 32) & 0x7FFu, static_cast<std::uint32_t>(fb >> 43) & 0x7FFu, w, h, (r.smode2 & 3u) == 3u, g_odd_field, display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1])};
        got = gpu::display_async(src, rgba, width, height);
    } else
#endif
        got = display(r, rgba, width, height);
    if (!got) return false;
    if (previous.size() != rgba.size()) {
        previous = rgba;
        return true;
    }
    static const bool weave_off = std::getenv("PS2_NO_DEINTERLACE") != nullptr;
    const bool blend = (r.smode2 & 3u) == 3u && !weave_off;
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        const std::uint32_t c = rgba[i];
        if (blend) rgba[i] = (c & previous[i]) + (((c ^ previous[i]) & 0xFEFEFEFEu) >> 1);
        previous[i] = c;
    }
    return true;
}

std::atomic<std::uint32_t> g_presented{0};
std::uint32_t g_posted_presents = 0;

void flush_and_wait() {
#ifdef PS2_GPU
    if (gpu_on()) gpu::wait_idle();
#endif
}

// The drawing thread's ring, 8 MiB: the largest message seen in nine games is 256 KiB, anything over
// 2 MiB goes through a heap copy (queue.cpp), and a smaller ring keeps the copy in the cache (Silent Hill 2 6 % faster than with 32 MiB).
// PS2_GS_RING_MB=<n> sets another size (a power of two is taken).
void start_thread() {
    const char *mb = std::getenv("PS2_GS_RING_MB");
    queue::render().start((mb && std::atoi(mb) > 0 ? static_cast<std::size_t>(std::atoi(mb)) : 8u) << 20);
}

std::uint32_t g_present_frame = 0;

std::uint32_t present_frame() { return g_present_frame; }

void post_present() {
    const DisplayRegs regs = display_regs();
    queue::post(queue::kPresent, static_cast<std::uint32_t>(frame_count()), 0, &regs, sizeof regs);
    ++g_posted_presents;
    for (std::uint32_t done = g_presented.load(); g_posted_presents - done > 2; done = g_presented.load()) queue::wait(g_presented, done);
}

Rendered render_pending(const std::function<void(const DisplayRegs &)> &on_present, double budget_ms) {
    queue::role() = queue::Role::Render;
    queue::Header h;
    const std::uint8_t *payload = nullptr;
    const auto start = std::chrono::steady_clock::now();
    // PS2_HITCH_LOG=<ms>: per picture, how long the window thread worked on each kind of message (wall clock and its own CPU time), and any
    // single message that took longer than the limit (docs/hitches.md). The picture's lines are printed when it is handed to the screen.
    static double busy[16] = {};
    static std::uint32_t messages[16] = {}, last_frame = 0;
    static double cpu_at_start = 0;
    const bool hitch_on = hitch::on();
    trip::serve_all();
    for (std::uint32_t n = 1; queue::render().peek(h, payload); ++n) {
        trip::serve_all();  // a thread that touched a depth download's memory waits for its bytes
        if (!(n & 7u) && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() > budget_ms) return Rendered::busy;
        bool presented = false;
        hitch::Clock::time_point step_start{};
        double step_cpu = 0;
        if (hitch_on) {
            step_start = hitch::Clock::now();
            step_cpu = hitch::thread_cpu_ms();
            if (!cpu_at_start) cpu_at_start = step_cpu;
        }
        switch (h.type) {
        case queue::kGif: gif::render(static_cast<int>(h.arg0), payload, h.arg1); break;
        case queue::kGifReset: gif::render_reset(); break;
        case queue::kReset: render_reset(); break;
        case queue::kSoftReset: soft_reset(); break;
        case queue::kVblank:
            trace::frame_start(h.arg0);
#ifdef PS2_GPU
            trace::texdump::fismatch::drain_ready();
            if (gpu_on()) gpu::flush();
#endif
            break;
        case queue::kPresent: {
            DisplayRegs regs;
            std::memcpy(&regs, payload, sizeof regs);
            g_present_frame = h.arg0;
            on_present(regs);
            presented = true;
            break;
        }
        case queue::kState: serve_state(payload); break;
        case queue::kDownload: {
            std::uintptr_t target;
            std::memcpy(&target, payload, sizeof target);
            exact_download();
            render_read_image(reinterpret_cast<std::uint8_t *>(target), h.arg0);
            g_downloads.fetch_add(1);
            queue::notify(g_downloads);
            break;
        }
        case queue::kDownloadTrip: {
#ifdef PS2_GPU
            trip::Payload p;
            std::memcpy(&p, payload, sizeof p);
            trip::on_download(p, h.arg0);
#endif
            break;
        }
        case queue::kDownloadAsync: {
            DownloadKey key;
            std::memcpy(&key, payload, sizeof key);
            std::vector<std::uint8_t> fresh(static_cast<std::size_t>(h.arg0) * 16);
            render_read_image(fresh.data(), h.arg0);
            if (key.buf == g_state.bitbltbuf && key.pos == g_state.trxpos && key.reg == g_state.trxreg) remember(key, fresh.data(), fresh.size());
            else forget(key);
            break;
        }
        default: break;
        }
        if (hitch_on) {
            const double ms = hitch::ms_since(step_start);
            const unsigned kind = h.type < 16 ? h.type : 15;
            busy[kind] += ms;
            ++messages[kind];
            if (h.type == queue::kVblank) last_frame = h.arg0;
            if (ms > hitch::threshold_ms())
                std::fprintf(stderr, "[hitch] window thread: one message of kind %u (arg %u, %u bytes) took %.1f ms (its CPU time %.1f ms), around frame %u\n", h.type, h.arg0, h.arg1, ms,
                             hitch::thread_cpu_ms() - step_cpu, last_frame);
            if (presented) {
                double total = 0;
                for (const double b : busy) total += b;
                static std::FILE *const table = [] {  // PS2_HITCH_PICTURES=<file>: one line per picture
                    const std::string path = os::env("PS2_HITCH_PICTURES");
                    std::FILE *f = path.empty() ? nullptr : os::open(path.c_str(), "w");
                    if (f) std::fprintf(f, "frame gap_ms gif_msgs gif_ms other_ms flush_ms acquire_ms submit_ms present_ms\n");
                    return f;
                }();
                if (table) {
                    static hitch::Clock::time_point last_picture = hitch::Clock::now();
                    const auto now = hitch::Clock::now();
                    const hitch::PictureTimes &pt = hitch::picture_times();
                    std::fprintf(table, "%u %.2f %u %.2f %.2f %.2f %.2f %.2f %.2f\n", last_frame, std::chrono::duration<double, std::milli>(now - last_picture).count(), messages[queue::kGif],
                                 busy[queue::kGif], total - busy[queue::kGif] - busy[queue::kPresent], pt.flush, pt.acquire, pt.submit, pt.present);
                    last_picture = now;
                }
                if (total > hitch::threshold_ms()) {
                    std::fprintf(stderr, "[hitch] window thread, picture after frame %u: %.1f ms busy (CPU %.1f ms):", last_frame, total, hitch::thread_cpu_ms() - cpu_at_start);
                    static const char *const names[] = {"wrap", "gif", "gif-reset", "reset", "soft-reset", "vblank", "present", "download", "vif1", "vif1-write", "vu-reset", "state", "vu-fence", "download-async", "path3-idle"};
                    for (unsigned k = 0; k < 16; ++k)
                        if (messages[k]) std::fprintf(stderr, " %s %u msgs %.1f ms;", k < sizeof names / sizeof *names ? names[k] : "other", messages[k], busy[k]);
                    std::fprintf(stderr, "\n");
                }
                for (unsigned k = 0; k < 16; ++k) busy[k] = 0, messages[k] = 0;
                cpu_at_start = 0;
            }
        }
        queue::render().pop(h);
        if (presented) {
            g_presented.fetch_add(1);
            queue::notify(g_presented);
            return Rendered::presented;
        }
    }
    return Rendered::idle;
}

std::uint64_t primitives_drawn() { return g_primitives; }

void dump_region(const char *spec) {
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster()) gpu::download(g_memory);
#endif
    unsigned bp = 0, bw = 0, psm = 0, w = 0, h = 0;
    char path[256] = {};
    if (std::sscanf(spec, "%x,%u,%u,%u,%u,%255s", &bp, &bw, &psm, &w, &h, path) != 6) return;
    std::FILE *f = os::open(path, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            const std::uint32_t c = read_pixel(psm, bp, bw, x, y);
            const std::uint8_t px[3] = {static_cast<std::uint8_t>(c), static_cast<std::uint8_t>(c >> 8), static_cast<std::uint8_t>(c >> 16)};
            std::fwrite(px, 1, 3, f);
        }
    std::fclose(f);
}

// PS2_DUMP_VRAM_RAW=<path>: the 4 MB of graphics memory as the program ends, and its hash on the log.
void dump_raw(const char *path) {
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster()) gpu::download(g_memory);
#endif
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint32_t i = 0; i < kMemorySize; ++i) h = (h ^ g_memory[i]) * 1099511628211ull;
    std::fprintf(stderr, "[gs] graphics memory hash %016llx\n", static_cast<unsigned long long>(h));
    if (std::FILE *f = os::open(path, "wb")) {
        std::fwrite(g_memory, 1, kMemorySize, f);
        std::fclose(f);
    }
}

void stats() {
    if (const std::string spec = os::env("PS2_DUMP_VRAM"); !spec.empty()) dump_region(spec.c_str());
    if (const std::string raw = os::env("PS2_DUMP_VRAM_RAW"); !raw.empty()) dump_raw(raw.c_str());
#ifdef PS2_GPU
    gpu::stats();
#endif
    if (texhd::g_profile) {
        std::fprintf(stderr, "[texprof] feed=%.1fms (%llu) mat=%.1fms texhash=%.1fms (%llu miss) bandhash=%.1fms (%llu miss) copy=%.1fms (cpu=%llu skip=%llu) def(q=%llu drop=%llu mat=%llu hit=%llu)\n",
                     texhd::g_prof.feed_ns / 1e6, static_cast<unsigned long long>(texhd::g_prof.feed_calls),
                     texhd::g_prof.mat_ns / 1e6,
                     texhd::g_prof.texhash_ns / 1e6, static_cast<unsigned long long>(texhd::g_prof.texhash_miss),
                     texhd::g_prof.bandhash_ns / 1e6, static_cast<unsigned long long>(texhd::g_prof.bandhash_miss),
                     texhd::g_prof.copy_ns / 1e6, static_cast<unsigned long long>(texhd::g_prof.copy_cpu),
                     static_cast<unsigned long long>(texhd::g_prof.copy_skip),
                     static_cast<unsigned long long>(texhd::g_prof.def_queued),
                     static_cast<unsigned long long>(texhd::g_prof.def_dropped),
                     static_cast<unsigned long long>(texhd::g_prof.def_mat),
                     static_cast<unsigned long long>(texhd::g_prof.def_hit));
    }
    std::fprintf(stderr, "[gs] %llu primitives drawn, register writes:", static_cast<unsigned long long>(g_primitives));
    for (int r = 0; r < 128; ++r)
        if (g_writes[r]) std::fprintf(stderr, " %02X:%llu", r, static_cast<unsigned long long>(g_writes[r]));
    std::fprintf(stderr, "\n");
}

}

namespace ps2::gs {

namespace {

std::atomic<std::uint32_t> g_state_done{0};
std::string g_state_error;

void render_state(ps2::state::Stream &s) {
    flush_and_wait();
    if (s.loading()) {
        // What was read back from the picture memory of the program that has run on is not the picture memory that is loaded now: the
        // copies kept to answer the next read (and the ranges that are read a frame late) start again, as in a program that was
        // started to load the state.
        {
            std::lock_guard lock(g_cache_mutex);
            g_download_cache.clear();
        }
#ifdef PS2_GPU
        g_seen_ranges.clear();
        g_transfer_stale = false;
#endif
    }
    s.pod(g_state);
    ++g_setup_generation;
    s.pod(g_pmode);
    s.pod(g_smode1);
    s.pod(g_smode2);
    s.pod(g_srfsh);
    s.pod(g_synch1);
    s.pod(g_synch2);
    s.pod(g_syncv);
    s.pod(g_dispfb);
    s.pod(g_display);
    s.pod(g_extbuf);
    s.pod(g_extdata);
    s.pod(g_extwrite);
    s.pod(g_bgcolor);
    s.pod(g_csr);
    s.pod(g_imr);
    s.pod(g_busdir);
    s.pod(g_siglblid);
    if (s.version() >= 9) s.pod(g_finish_pending);
    else g_finish_pending = 0;
    if (s.loading()) g_finish_queued = 0;   // a state keeps the event that is on its way, not the ones queued behind it
    s.pod(g_primitives);
    s.pod(g_odd_field);
    s.pod(g_transfer);
    s.pod(g_carry);
    s.size(g_carried);
    std::vector<std::uint32_t> vram, clut;
    std::uint32_t scale = 1;
#ifdef PS2_GPU
    if (s.saving() && gpu_on()) {
        gpu::download(g_memory);
        gpu::read_state(vram, scale, clut);
    }
#endif
    s.bytes(g_memory, kMemorySize);
    s.pod(scale);
    s.vec(vram);
    s.vec(clut);
#ifdef PS2_GPU
    if (s.loading() && gpu_on()) {
        if (vram.empty()) {
            vram.resize(kMemorySize / 4);
            std::memcpy(vram.data(), g_memory, kMemorySize);
            clut.assign(g_state.clut, g_state.clut + 512);
            scale = 1;
        }
        gpu::write_state(vram, scale, clut);
    }
#endif
}

}

void serve_state(const void *payload) {
    std::uintptr_t target;
    std::memcpy(&target, payload, sizeof target);
    try {
        render_state(*reinterpret_cast<ps2::state::Stream *>(target));
    } catch (const std::exception &e) {
        g_state_error = e.what();
    }
    g_state_done.fetch_add(1);
    queue::notify(g_state_done);
}

void state(ps2::state::Stream &s) {
    s.tag("gs");
    if (!queue::active()) {
        render_state(s);
        return;
    }
    g_state_error.clear();
    const std::uint32_t seen = g_state_done.load();
    const std::uintptr_t target = reinterpret_cast<std::uintptr_t>(&s);
    queue::post(queue::kState, 0, 0, &target, sizeof target);
    while (g_state_done.load() == seen) queue::wait(g_state_done, seen);
    if (!g_state_error.empty()) throw std::runtime_error(g_state_error);
}

}
