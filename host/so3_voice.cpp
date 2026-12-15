// Star Ocean: Till the End of Time (SLUS_204.88) external voice-pack playback & so3mclib 1.80i sync hook.
//
// Reverse-engineered EE RAM structures (SLUS_204.88 + resident overlay 0x003E6880):
//   - _gp = 0x001BDFF0; text_mgr = *(u32*)(_gp - 31348) = *(u32*)(0x001B657C)
//   - text_mgr + 1372 (0x55C): active text/dialog window linked-list head (node->+156 = next)
//   - text_mgr + 1380 (0x564): active window count
//   - CDialogBox is linked at node = dialog + 32; its embedded CTextWindow sits at dialog + 2752
//     (node + 2720) with vtable == 0x00174EB0 and back-pointer *(u32*)(win + 1404) == dialog.
//   - CTextWindow:
//       +112 (0x70): u32 tok_start (array of 32-byte compiled tokens, u16 code at +28, s16 a24 at +24,
//                                   s16 a26 at +26; terminated by code == 0)
//       +116 (0x74): u32 tok_cur   (current typewriter pointer into tok_start)
//       +1328(0x530): float wait_timer (state 1 auto-advance countdown, decremented by text_mgr+1516)
//       +1360(0x550): i32 win_state (0=typing, 1=timed wait, 2=scroll, 3=button wait, 4=ext wait, 5=init, -1=done)
//       +1401(0x579): u8  ext_wait_flag
//       +1404(0x57C): u32 owner_dialog
//   - CDialogBox / CFieldDialogBox:
//       +16  (0x010): u32 vtable16 (0x00151C60 for CFieldDialogBox in field/cutscene overlays)
//       +4160(0x1040): u32 slot_id
//       +4164(0x1044): u32 msg_id
//       +4172(0x104C): i32 dlg_state (2..6 = active/visible)
//       +4180(0x1054): s16 last_voice_bank, +4182: s16 last_voice_clip, +4190: u8 voice_pending
//       +4236(0x108C): float field_wait_timer (cutscene auto-advance timer in CFieldDialogBox)
//       +4252(0x109C): s8  field_voice_handle (>= 0 while vanilla SPU2 voice is active)
//       +4254(0x109E): u16 field_flags (bit 10 / 0x0400 = cutscene auto-advance)
//       +4257(0x10A1): u8  field_sync_bits (bit 2 / 0x04 = waiting on page break 84 80)

#include "so3_voice.hpp"

#include "ps2/memory.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2::so3_voice {
namespace {

// --- EE RAM constants (SLUS_204.88) ---
constexpr std::uint32_t kRamSize = 32u * 1024u * 1024u;
constexpr std::uint32_t kTextMgrPtrAddr = 0x001B657Cu;  // _gp (0x001BDFF0) - 31348
constexpr std::uint32_t kTextMgrListHeadOff = 1372u;
constexpr std::uint32_t kTextMgrListCountOff = 1380u;
constexpr std::uint32_t kNodeNextOff = 156u;
constexpr std::uint32_t kDialogNodeOffset = 32u;
constexpr std::uint32_t kDialogWinOffset = 2752u;
constexpr std::uint32_t kNodeToWinOffset = kDialogWinOffset - kDialogNodeOffset;  // 2720u
constexpr std::uint32_t kDialogWinVtable = 0x00174EB0u;
constexpr std::uint32_t kFieldDialogVt16 = 0x00151C60u;

constexpr std::uint32_t kWinTokStartOff = 112u;
constexpr std::uint32_t kWinTokCurOff = 116u;
constexpr std::uint32_t kWinRawMsgPtrOff = 256u;
constexpr std::uint32_t kWinPendingLoadOff = 273u;
constexpr std::uint32_t kWinWaitTimerOff = 1328u;
constexpr std::uint32_t kWinStateOff = 1360u;
constexpr std::uint32_t kWinOwnerDialogOff = 1404u;

constexpr std::uint32_t kDlgVt16Off = 16u;
constexpr std::uint32_t kDlgSlotIdOff = 4160u;
constexpr std::uint32_t kDlgMsgIdOff = 4164u;
constexpr std::uint32_t kDlgStateOff = 4172u;
constexpr std::uint32_t kDlgVoiceBankOff = 4180u;
constexpr std::uint32_t kDlgVoiceClipOff = 4182u;
constexpr std::uint32_t kDlgVoicePendingOff = 4190u;
constexpr std::uint32_t kDlgFieldWaitTimerOff = 4236u;
constexpr std::uint32_t kDlgFieldVoiceHandleOff = 4252u;
constexpr std::uint32_t kDlgFieldFlagsOff = 4254u;
constexpr std::uint32_t kDlgFieldSyncBitsOff = 4257u;

constexpr std::uint32_t kTokenStride = 32u;
constexpr std::uint32_t kMaxTokens = 1024u;
constexpr std::uint32_t kMaxRawBytes = 4096u;
constexpr std::uint16_t kOpNewline = 0x4000u;     // 80 80
constexpr std::uint16_t kOpPageBreak = 0x4004u;   // 84 80
constexpr std::uint16_t kOpCharName = 0x4013u;    // 93 80 <char_id>
constexpr std::uint16_t kOpVoiceTrigger = 0x401Eu;  // 9E 80 <s16 bank><s16 clip>

// PS2 DualShock 2 button masks (matching host/window.cpp)
constexpr std::uint16_t kBtnStart = 1u << 3;
constexpr std::uint16_t kBtnCircle = 1u << 13;
constexpr std::uint16_t kBtnCross = 1u << 14;
constexpr std::uint16_t kSkipMask = kBtnCross | kBtnCircle | kBtnStart;

// Audio parameters (48 kHz stereo)
constexpr int kOutRate = 48000;
constexpr float kDuckTarget = 0.72f;
constexpr float kDuckStep = (1.0f - kDuckTarget) / 720.0f;  // 15 ms at 48 kHz
constexpr std::size_t kEdgeFadeSamples = 144u;              // 3 ms at 48 kHz
constexpr std::size_t kSkipFadeSamples = 240u;              // 5 ms at 48 kHz
constexpr std::size_t kBreathPadSamples = 7200u;            // 150 ms at 48 kHz
constexpr std::size_t kMaxWavBytes = 32u * 1024u * 1024u;

// --- Safe EE RAM helpers ---
inline bool valid_ram_range(std::uint32_t addr, std::uint32_t bytes) {
    return addr >= 0x00080000u && addr <= kRamSize && bytes <= kRamSize - addr;
}

inline std::uint16_t rd16(const std::uint8_t *ram, std::uint32_t addr) {
    std::uint16_t v = 0;
    std::memcpy(&v, ram + addr, sizeof v);
    return v;
}

inline std::int16_t rds16(const std::uint8_t *ram, std::uint32_t addr) {
    std::int16_t v = 0;
    std::memcpy(&v, ram + addr, sizeof v);
    return v;
}

inline std::uint32_t rd32(const std::uint8_t *ram, std::uint32_t addr) {
    std::uint32_t v = 0;
    std::memcpy(&v, ram + addr, sizeof v);
    return v;
}

inline std::int32_t rds32(const std::uint8_t *ram, std::uint32_t addr) {
    std::int32_t v = 0;
    std::memcpy(&v, ram + addr, sizeof v);
    return v;
}

inline float rdf32(const std::uint8_t *ram, std::uint32_t addr) {
    float v = 0.0f;
    std::memcpy(&v, ram + addr, sizeof v);
    return v;
}

inline void wrf32(std::uint8_t *ram, std::uint32_t addr, float v) {
    std::memcpy(ram + addr, &v, sizeof v);
}

// --- FNV-1a 64-bit hash (matches manifest.tsv line_hash) ---
std::uint64_t fnv1a64(const std::string &s) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : s) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 0x100000001b3ull;
    }
    return h;
}

// --- Exact SLUS_204.88 glyph code -> ASCII mapping (derived from font-hd/cells.tsv + 0x0E8 = ' ') ---
const char *glyph_to_ascii(std::uint16_t code) {
    if (code >= 1u && code <= 65u) {
        static const char *const kBasic[65] = {
            "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "-", ".", "'",
            "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
            "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
            "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
            "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z",
        };
        return kBasic[code - 1u];
    }
    switch (code) {
    case 0x0E8u: return " ";
    case 0x0F0u: case 0x0F1u: return "?";
    case 0x0F2u: case 0x0F3u: return "!";
    case 0x0F4u: case 0x0F5u: return ")";
    case 0x0F6u: case 0x0F7u: return ">";
    case 0x0F8u: case 0x0F9u: return "]";
    case 0x0FAu: case 0x0FBu: return "}";
    case 0x0FFu: return "$";
    case 0x100u: return "%";
    case 0x101u: return "&";
    case 0x102u: return ",";
    case 0x103u: return ":";
    case 0x104u: return ";";
    case 0x105u: return "=";
    case 0x106u: return "|";
    case 0x107u: case 0x108u: return "(";
    case 0x109u: case 0x10Au: return "<";
    case 0x10Bu: case 0x10Cu: return "[";
    case 0x10Du: case 0x10Eu: return "{";
    case 0x112u: return "#";
    case 0x113u: return "@";
    case 0x114u: return "\"";
    case 0x115u: return "*";
    case 0x116u: return "+";
    case 0x117u: return "/";
    case 0x118u: return "^";
    case 0x119u: return "_";
    case 0x11Au: return "`";
    case 0x11Bu: return "~";
    case 0x11Cu: return "...";
    case 0x120u: return "--";
    case 0x127u: return "A";
    case 0x128u: return "T";
    case 0x129u: return "K";
    case 0x12Au: return "D";
    case 0x12Bu: return "E";
    case 0x12Cu: return "F";
    case 0x12Du: return "G";
    case 0x12Eu: return "L";
    case 0x12Fu: return "H";
    case 0x130u: return "I";
    case 0x131u: return "N";
    case 0x133u: return "L";
    case 0x134u: return "v";
    case 0x135u: return "G";
    case 0x136u: return "o";
    case 0x137u: return "l";
    case 0x138u: return "d";
    case 0x139u: return "T";
    case 0x13Au: return "i";
    case 0x13Bu: return "m";
    case 0x13Cu: return "e";
    case 0x13Du: return "H";
    case 0x13Eu: return "p";
    default: return nullptr;
    }
}

std::string collapse_ws_trim(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    bool in_ws = true;
    for (unsigned char c : in) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!in_ws) {
                out.push_back(' ');
                in_ws = true;
            }
        } else {
            out.push_back(static_cast<char>(c));
            in_ws = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string canonical_alnum_lower(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    bool in_ws = true;
    for (unsigned char c : in) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            in_ws = false;
        } else if (!in_ws) {
            out.push_back(' ');
            in_ws = true;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

struct ManifestEntry {
    std::uint64_t line_hash = 0;
    std::string scene_id;
    std::uint32_t msg_id = 0;
    bool has_msg_id = false;
    std::string speaker;
    std::uint32_t duration_ms = 0;
    std::filesystem::path wav_path;
};

struct ActiveDialog {
    std::uint32_t dialog_addr = 0;
    std::uint32_t win_addr = 0;
    std::uint32_t tok_start = 0;
    std::uint32_t page_start_idx = 0;
    std::uint32_t slot_id = 0;
    std::uint32_t msg_id = 0;
    std::int32_t win_state = 0;
    bool is_field_dialog = false;
    bool vanilla_voiced = false;
    std::string vanilla_voice_id;
    std::string speaker;
    std::string text_norm;
    std::uint64_t line_hash = 0;
};

struct PageKey {
    std::uint32_t dialog_addr = 0;
    std::uint32_t tok_start = 0;
    std::uint32_t page_start_idx = 0;
    std::uint64_t line_hash = 0;
    bool valid = false;

    bool operator==(const PageKey &o) const {
        return valid == o.valid && dialog_addr == o.dialog_addr && tok_start == o.tok_start &&
               page_start_idx == o.page_start_idx && line_hash == o.line_hash;
    }
};

// --- Module state ---
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_paused{false};
std::atomic<bool> g_sync_holding{false};  // true while WAV + 150 ms breath pad is active

bool g_debug = false;
std::filesystem::path g_pack_root;
std::unordered_map<std::uint64_t, std::vector<ManifestEntry>> g_manifest;
std::unordered_map<std::uint64_t, std::vector<ManifestEntry>> g_manifest_canon;

// Playback state (guarded by g_mutex; audio thread uses try_to_lock)
std::mutex g_mutex;
std::vector<float> g_pcm;
std::size_t g_pos = 0;
std::size_t g_pad_left = 0;
bool g_playing = false;
bool g_fading_out = false;
std::size_t g_fade_left = 0;
std::size_t g_fade_total = kSkipFadeSamples;
float g_duck_gain = 1.0f;

// Poll-thread-only state
PageKey g_last_page{};
std::uint64_t g_last_frame = 0;
std::uint64_t g_line_start_frame = 0;
std::uint16_t g_prev_pad0 = 0;
bool g_skip_released = false;

// --- WAV loader (48 kHz mono float, with stereo downmix & linear resample fallback) ---
bool load_wav_mono_48k(const std::filesystem::path &path, std::vector<float> &out) {
    out.clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff sz = f.tellg();
    if (sz < 44 || static_cast<std::size_t>(sz) > kMaxWavBytes) return false;
    f.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    if (!f.read(reinterpret_cast<char *>(buf.data()), sz)) return false;

    if (std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0) return false;

    std::uint16_t audio_fmt = 0, channels = 0, bits = 0;
    std::uint32_t sample_rate = 0;
    const std::uint8_t *data_ptr = nullptr;
    std::uint32_t data_size = 0;

    std::size_t off = 12;
    while (off + 8 <= buf.size()) {
        std::uint32_t chunk_sz = 0;
        std::memcpy(&chunk_sz, buf.data() + off + 4, 4);
        const std::size_t body = off + 8;
        if (body > buf.size() || chunk_sz > buf.size() - body) break;
        if (std::memcmp(buf.data() + off, "fmt ", 4) == 0 && chunk_sz >= 16) {
            std::memcpy(&audio_fmt, buf.data() + body + 0, 2);
            std::memcpy(&channels, buf.data() + body + 2, 2);
            std::memcpy(&sample_rate, buf.data() + body + 4, 4);
            std::memcpy(&bits, buf.data() + body + 14, 2);
        } else if (std::memcmp(buf.data() + off, "data", 4) == 0) {
            data_ptr = buf.data() + body;
            data_size = chunk_sz;
        }
        off = body + chunk_sz + (chunk_sz & 1u);
    }

    if (!data_ptr || !data_size || (channels != 1 && channels != 2) || sample_rate == 0) return false;
    const bool is_pcm16 = (audio_fmt == 1 && bits == 16);
    const bool is_flt32 = (audio_fmt == 3 && bits == 32);
    if (!is_pcm16 && !is_flt32) return false;

    const std::size_t bytes_per_sample = is_pcm16 ? 2u : 4u;
    const std::size_t frame_bytes = bytes_per_sample * channels;
    const std::size_t src_frames = data_size / frame_bytes;
    if (src_frames == 0) return false;

    std::vector<float> mono(src_frames);
    for (std::size_t i = 0; i < src_frames; ++i) {
        float acc = 0.0f;
        for (std::uint16_t ch = 0; ch < channels; ++ch) {
            const std::uint8_t *p = data_ptr + i * frame_bytes + ch * bytes_per_sample;
            if (is_pcm16) {
                std::int16_t s = 0;
                std::memcpy(&s, p, 2);
                acc += static_cast<float>(s) / 32768.0f;
            } else {
                float s = 0.0f;
                std::memcpy(&s, p, 4);
                acc += s;
            }
        }
        mono[i] = acc / static_cast<float>(channels);
    }

    if (sample_rate == static_cast<std::uint32_t>(kOutRate)) {
        out = std::move(mono);
        return true;
    }

    const double ratio = static_cast<double>(sample_rate) / static_cast<double>(kOutRate);
    const std::size_t dst_frames = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(static_cast<double>(src_frames) / ratio)));
    out.resize(dst_frames);
    for (std::size_t i = 0; i < dst_frames; ++i) {
        const double src_pos = static_cast<double>(i) * ratio;
        const std::size_t idx = static_cast<std::size_t>(src_pos);
        const float frac = static_cast<float>(src_pos - static_cast<double>(idx));
        const float a = mono[std::min(idx, src_frames - 1)];
        const float b = mono[std::min(idx + 1, src_frames - 1)];
        out[i] = a + (b - a) * frac;
    }
    return true;
}

// --- Playback controls ---
void start_playback(std::vector<float> &&pcm) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pcm = std::move(pcm);
    g_pos = 0;
    g_pad_left = kBreathPadSamples;
    g_playing = !g_pcm.empty();
    g_fading_out = false;
    g_fade_left = 0;
    g_sync_holding.store(g_playing, std::memory_order_release);
}

void trigger_fade_out_5ms() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_playing && !g_fading_out) {
        g_fading_out = true;
        g_fade_total = kSkipFadeSamples;
        g_fade_left = kSkipFadeSamples;
    }
    g_pad_left = 0;
    g_sync_holding.store(false, std::memory_order_release);
}

void stop_immediate() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pcm.clear();
    g_pos = 0;
    g_pad_left = 0;
    g_playing = false;
    g_fading_out = false;
    g_fade_left = 0;
    g_duck_gain = 1.0f;
    g_sync_holding.store(false, std::memory_order_release);
}

// --- Manifest discovery & parsing ---
std::filesystem::path find_pack_root() {
    std::error_code ec;
    const std::string env_dir = ps2::os::env("PS2_SO3_VOICE_PACK");
    if (!env_dir.empty()) {
        std::filesystem::path p = ps2::os::path(env_dir);
        if (std::filesystem::is_regular_file(p / "manifest.tsv", ec)) return p;
        return p;  // preserve explicit path even if manifest.tsv not yet created
    }
    std::vector<std::filesystem::path> candidates;
    if (!ps2::g_options.game_dir.empty()) {
        candidates.push_back(ps2::os::path(ps2::g_options.game_dir) / "voice_pack");
    }
    if (!ps2::g_options.program_path.empty()) {
        const auto prog_dir = ps2::os::path(ps2::g_options.program_path).parent_path();
        candidates.push_back(prog_dir / "voice_pack");
        candidates.push_back(prog_dir.parent_path() / "voice_pack");
        candidates.push_back(prog_dir.parent_path() / "games" / "so3" / "voice_pack");
    }
    candidates.push_back(std::filesystem::path("games") / "so3" / "voice_pack");
    for (const auto &c : candidates) {
        if (std::filesystem::is_regular_file(c / "manifest.tsv", ec)) return c.lexically_normal();
    }
    return {};
}

bool parse_hex64(const std::string &s, std::uint64_t &out) {
    if (s.empty()) return false;
    char *end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, 16);
    if (!end || *end != '\0') return false;
    out = static_cast<std::uint64_t>(v);
    return true;
}

void split_tabs(const std::string &line, std::vector<std::string> &cols) {
    cols.clear();
    std::size_t start = 0;
    for (;;) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            cols.push_back(line.substr(start));
            break;
        }
        cols.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
}

bool load_manifest(const std::filesystem::path &root) {
    const std::filesystem::path mf = root / "manifest.tsv";
    std::ifstream in(mf);
    if (!in) return false;

    std::string line;
    std::vector<std::string> cols;
    std::size_t loaded = 0;
    std::size_t skipped_vanilla = 0;
    bool first = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        split_tabs(line, cols);
        if (first) {
            first = false;
            if (!cols.empty() && cols[0] == "line_hash") continue;
        }
        // Schema: line_hash  scene_id  msg_id  speaker  vanilla_voice_id  duration_ms  wav_relpath  text_norm
        if (cols.size() < 7) continue;
        std::uint64_t h = 0;
        if (!parse_hex64(cols[0], h)) continue;
        const std::string &vv = cols[4];
        if (!vv.empty() && vv != "0" && vv != "-") {
            ++skipped_vanilla;
            continue;
        }
        ManifestEntry e;
        e.line_hash = h;
        e.scene_id = cols[1];
        if (!cols[2].empty() && std::isdigit(static_cast<unsigned char>(cols[2][0]))) {
            e.msg_id = static_cast<std::uint32_t>(std::strtoul(cols[2].c_str(), nullptr, 10));
            e.has_msg_id = true;
        }
        e.speaker = cols[3];
        e.duration_ms = static_cast<std::uint32_t>(std::strtoul(cols[5].c_str(), nullptr, 10));
        e.wav_path = (root / ps2::os::path(cols[6])).lexically_normal();
        if (cols.size() >= 8 && !cols[7].empty()) {
            const std::string canon = canonical_alnum_lower(cols[7]);
            if (!canon.empty()) g_manifest_canon[fnv1a64(canon)].push_back(e);
        }
        g_manifest[h].push_back(std::move(e));
        ++loaded;
    }
    std::fprintf(stderr, "[so3-voice] loaded %zu lines from %s (skipped %zu vanilla-voiced)\n",
                 loaded, ps2::os::utf8(mf).c_str(), skipped_vanilla);
    return loaded > 0;
}

const ManifestEntry *pick_best_entry(const std::vector<ManifestEntry> &vec, std::uint32_t msg_id, const std::string &speaker) {
    if (vec.empty()) return nullptr;
    if (vec.size() == 1) return &vec[0];
    // Disambiguate short repeated lines by (msg_id + speaker), then msg_id, then speaker.
    for (const auto &e : vec) {
        if (e.has_msg_id && e.msg_id == msg_id && !speaker.empty() && e.speaker == speaker) return &e;
    }
    for (const auto &e : vec) {
        if (e.has_msg_id && e.msg_id == msg_id) return &e;
    }
    for (const auto &e : vec) {
        if (!speaker.empty() && e.speaker == speaker) return &e;
    }
    return &vec[0];
}

const ManifestEntry *lookup_manifest(std::uint64_t line_hash, const std::string &text_norm, std::uint32_t msg_id, const std::string &speaker) {
    if (const auto it = g_manifest.find(line_hash); it != g_manifest.end()) {
        if (const ManifestEntry *e = pick_best_entry(it->second, msg_id, speaker)) return e;
    }
    const std::string canon = canonical_alnum_lower(text_norm);
    if (!canon.empty()) {
        if (const auto it = g_manifest_canon.find(fnv1a64(canon)); it != g_manifest_canon.end()) {
            return pick_best_entry(it->second, msg_id, speaker);
        }
    }
    return nullptr;
}

// Ear-verified SLUS_204.88 party character names for opcode 93 80 <char_id>
const char *party_char_name(std::uint8_t cid) {
    switch (cid) {
    case 1u: return "Fayt";
    case 2u: return "Sophia";
    case 3u: return "Maria";
    case 4u: return "Cliff";
    case 5u: return "Nel";
    case 6u: return "Albel";
    case 7u: return "Roger";
    case 8u: return "Peppita";
    case 9u: return "Adray";
    case 10u: return "Mirage";
    default: return nullptr;
    }
}

// Exact L_00465100 opcode argument byte count (for 0x4000..0x4023):
//   -1 = NUL-terminated string, else fixed byte length (0, 1, or 4)
int opcode_arg_bytes(std::uint16_t code) {
    switch (code) {
    case 0x4002u: case 0x4008u: case 0x4012u: case 0x4013u:
    case 0x401Au: case 0x401Du: case 0x4020u: case 0x4021u:
    case 0x4022u: case 0x4023u:
        return 1;
    case 0x4005u: case 0x4006u: case 0x400Au: case 0x400Cu:
    case 0x400Eu: case 0x4014u: case 0x4015u: case 0x401Eu:
        return 4;
    case 0x4011u: case 0x401Cu:
        return -1;
    default:
        return 0;
    }
}

// Decode page `target_page` (split on 84 80 / 0x4004) from raw so3mclib 1.80i bytes in EE RAM.
bool decode_raw_page(const std::uint8_t *ram, std::uint32_t raw_ptr, std::uint32_t target_page,
                     std::string &out_text_norm, std::string &out_speaker,
                     bool &out_vanilla_voice, std::string &out_vv_id) {
    out_text_norm.clear();
    out_speaker.clear();
    out_vanilla_voice = false;
    out_vv_id.clear();
    if (!valid_ram_range(raw_ptr, 2u)) return false;

    const std::uint32_t end_addr = std::min<std::uint32_t>(kRamSize, raw_ptr + kMaxRawBytes);
    std::uint32_t p = raw_ptr;
    std::uint32_t page = 0;
    std::string raw_text;
    std::string first_line;
    bool seen_newline = false;

    while (p < end_addr) {
        const std::uint8_t b0 = ram[p];
        if (b0 == 0u) break;
        ++p;
        std::uint16_t code = b0;
        if (b0 >= 0x80u) {
            if (p >= end_addr) break;
            const std::uint8_t b1 = ram[p++];
            code = static_cast<std::uint16_t>((b0 & 0x7Fu) | (static_cast<std::uint16_t>(b1) << 7));
        }

        if (code & 0x4000u) {
            if (code == kOpPageBreak) {
                if (page == target_page) break;
                ++page;
                continue;
            }
            if (code == kOpNewline) {
                if (page == target_page) {
                    raw_text.push_back(' ');
                    seen_newline = true;
                }
                continue;
            }
            if (code == kOpCharName) {
                if (p >= end_addr) break;
                const std::uint8_t cid = ram[p++];
                if (page == target_page) {
                    if (const char *name = party_char_name(cid)) {
                        raw_text += name;
                        if (!seen_newline) first_line += name;
                    }
                }
                continue;
            }
            if (code == kOpVoiceTrigger) {
                if (p + 4u > end_addr) break;
                const std::int16_t bank = rds16(ram, p);
                const std::int16_t clip = rds16(ram, p + 2u);
                p += 4u;
                if (page == target_page && bank >= 0 && clip >= 0) {
                    out_vanilla_voice = true;
                    char buf[24];
                    std::snprintf(buf, sizeof buf, "%04d:%03d", static_cast<int>(bank), static_cast<int>(clip));
                    out_vv_id = buf;
                }
                continue;
            }
            const int arg = opcode_arg_bytes(code);
            if (arg > 0) {
                if (p + static_cast<std::uint32_t>(arg) > end_addr) break;
                p += static_cast<std::uint32_t>(arg);
            } else if (arg < 0) {
                while (p < end_addr && ram[p] != 0u) ++p;
                if (p < end_addr) ++p;
            }
            continue;
        }

        if (page == target_page) {
            if (const char *s = glyph_to_ascii(code)) {
                raw_text += s;
                if (!seen_newline) first_line += s;
            }
        }
    }

    out_text_norm = collapse_ws_trim(raw_text);
    if (out_text_norm.empty()) return false;
    if (seen_newline) {
        out_speaker = collapse_ws_trim(first_line);
        if (out_speaker.size() > 32u || out_speaker.find('"') != std::string::npos) out_speaker.clear();
    }
    return true;
}

// --- EE RAM dialogue inspection ---
bool find_active_dialog(const std::uint8_t *ram, ActiveDialog &out) {
    if (!ram) return false;
    const std::uint32_t text_mgr = rd32(ram, kTextMgrPtrAddr);
    if (!valid_ram_range(text_mgr, 1540u)) return false;

    const std::int32_t count = rds32(ram, text_mgr + kTextMgrListCountOff);
    if (count <= 0 || count > 256) return false;

    std::uint32_t node = rd32(ram, text_mgr + kTextMgrListHeadOff);
    bool found = false;
    ActiveDialog best{};

    const int limit = std::min<int>(count, 64);
    for (int step = 0; step < limit && node != 0; ++step) {
        if (!valid_ram_range(node, 256u)) break;
        const std::uint32_t next_node = rd32(ram, node + kNodeNextOff);

        if (node >= kDialogNodeOffset) {
            const std::uint32_t dialog = node - kDialogNodeOffset;
            const std::uint32_t win = node + kNodeToWinOffset;
            if (valid_ram_range(dialog, 4264u) &&
                rd32(ram, win) == kDialogWinVtable &&
                rd32(ram, win + kWinOwnerDialogOff) == dialog) {
                const std::int32_t dlg_state = rds32(ram, dialog + kDlgStateOff);
                const std::int32_t win_state = rds32(ram, win + kWinStateOff);
                const std::uint8_t pending_load = ram[win + kWinPendingLoadOff];
                const std::uint32_t raw_msg_ptr = rd32(ram, win + kWinRawMsgPtrOff);
                const std::uint32_t tok_start = rd32(ram, win + kWinTokStartOff);
                const std::uint32_t tok_cur = rd32(ram, win + kWinTokCurOff);

                // Skip 1-frame stale buffers while CTextWindow::SetMessage is pending recompile
                if (pending_load == 0u && dlg_state >= 2 && dlg_state <= 6 && win_state >= 0 &&
                    valid_ram_range(raw_msg_ptr, 2u)) {
                    // Determine current 84 80 page index by counting page breaks strictly before tok_cur[-1]
                    std::uint32_t page_idx = 0;
                    if (valid_ram_range(tok_start, kTokenStride) && (tok_start & 3u) == 0 &&
                        tok_cur > tok_start && tok_cur <= tok_start + kMaxTokens * kTokenStride) {
                        const std::uint32_t cur_idx = (tok_cur - tok_start) / kTokenStride - 1u;
                        for (std::uint32_t i = 0; i < cur_idx && i < kMaxTokens; ++i) {
                            const std::uint32_t tp = tok_start + i * kTokenStride;
                            if (!valid_ram_range(tp, kTokenStride)) break;
                            const std::uint16_t code = rd16(ram, tp + 28u);
                            if (code == 0u) break;
                            if (code == kOpPageBreak) ++page_idx;
                        }
                    }

                    std::string text_norm, speaker, vv_id;
                    bool page_has_vanilla_voice = false;
                    if (decode_raw_page(ram, raw_msg_ptr, page_idx, text_norm, speaker, page_has_vanilla_voice, vv_id)) {
                        const bool is_field = (rd32(ram, dialog + kDlgVt16Off) == kFieldDialogVt16);
                        bool vanilla_active = page_has_vanilla_voice;
                        if (!vanilla_active && is_field) {
                            const std::int8_t vhandle = static_cast<std::int8_t>(ram[dialog + kDlgFieldVoiceHandleOff]);
                            if (vhandle >= 0) {
                                vanilla_active = true;
                                if (vv_id.empty()) vv_id = "active_handle";
                            }
                        }
                        if (!vanilla_active && ram[dialog + kDlgVoicePendingOff] != 0) {
                            const std::int16_t bank = rds16(ram, dialog + kDlgVoiceBankOff);
                            const std::int16_t clip = rds16(ram, dialog + kDlgVoiceClipOff);
                            if (bank >= 0 && clip >= 0) {
                                vanilla_active = true;
                                char buf[24];
                                std::snprintf(buf, sizeof buf, "%04d:%03d", static_cast<int>(bank), static_cast<int>(clip));
                                vv_id = buf;
                            }
                        }

                        best.dialog_addr = dialog;
                        best.win_addr = win;
                        best.tok_start = raw_msg_ptr;
                        best.page_start_idx = page_idx;
                        best.slot_id = rd32(ram, dialog + kDlgSlotIdOff);
                        best.msg_id = rd32(ram, dialog + kDlgMsgIdOff);
                        best.win_state = win_state;
                        best.is_field_dialog = is_field;
                        best.vanilla_voiced = vanilla_active;
                        best.vanilla_voice_id = vanilla_active ? vv_id : "0";
                        best.speaker = std::move(speaker);
                        best.text_norm = std::move(text_norm);
                        best.line_hash = fnv1a64(best.text_norm);
                        found = true;
                    }
                }
            }
        }
        node = next_node;
    }

    if (found) out = std::move(best);
    return found;
}

}  // namespace

void init() {
    g_manifest.clear();
    g_manifest_canon.clear();
    g_last_page = {};
    g_last_frame = 0;
    g_prev_pad0 = 0;
    g_skip_released = false;
    g_paused.store(false, std::memory_order_release);
    stop_immediate();

    const std::string dbg = ps2::os::env("PS2_SO3_VOICE_DEBUG");
    g_debug = (!dbg.empty() && dbg != "0");

    // Only Star Ocean 3 (Disc 1 SLUS_204.88, Disc 2 SLUS_208.91): this hook reads and writes EE RAM at SO3's own addresses, and the
    // window code calls it for every game. Another game built from this tree (e.g. wt/toa, whose games/ folder also holds so3/) must
    // never find SO3's voice pack and start writing into its memory.
    {
        std::string name = ps2::os::utf8(ps2::os::path(ps2::g_options.program_path).filename());
        for (char &c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (name != "SLUS_204.88" && name != "SLUS_208.91") {
            g_enabled.store(false, std::memory_order_release);
            if (g_debug) std::fprintf(stderr, "[so3-voice] off: the program is %s, not Star Ocean 3\n", name.c_str());
            return;
        }
    }

    g_pack_root = find_pack_root();
    const bool has_manifest = !g_pack_root.empty() && load_manifest(g_pack_root);
    const bool active = has_manifest || g_debug;
    g_enabled.store(active, std::memory_order_release);

    if (g_debug && !has_manifest) {
        std::fprintf(stderr, "[so3-voice] debug logging enabled (no manifest.tsv loaded)\n");
    }
}

void set_paused(bool paused) {
    g_paused.store(paused, std::memory_order_release);
}

// reset() is called from the window thread (a quick load) while poll() runs on the emulation thread: it only stops the sound
// (under g_mutex) and asks poll() to forget its page state, which poll() then does on its own thread.
std::atomic<bool> g_reset_request{false};

void clear_page_state() {
    g_last_page = {};
    g_skip_released = false;
    g_prev_pad0 = 0;
}

void reset() {
    g_reset_request.store(true, std::memory_order_release);
    stop_immediate();
}

void stop() {
    g_enabled.store(false, std::memory_order_release);
    reset();
}

void poll(std::uint8_t *ee_ram, std::uint16_t pad0_buttons, bool paused, std::uint64_t frame) {
    if (!g_enabled.load(std::memory_order_relaxed)) return;
    g_paused.store(paused, std::memory_order_release);
    if (g_reset_request.exchange(false, std::memory_order_acq_rel)) clear_page_state();

    // Detect save-state load / frame jump
    if (g_last_frame != 0 && (frame < g_last_frame || frame > g_last_frame + 120u)) {
        if (g_debug) {
            std::fprintf(stderr, "[so3-voice] frame discontinuity (%llu -> %llu): resetting voice state\n",
                         static_cast<unsigned long long>(g_last_frame), static_cast<unsigned long long>(frame));
        }
        stop_immediate();
        clear_page_state();  // this thread: at once, not on the next poll
    }
    g_last_frame = frame;

    if (paused || !ee_ram) {
        g_prev_pad0 = pad0_buttons;
        return;
    }

    ActiveDialog dlg{};
    const bool active = find_active_dialog(ee_ram, dlg);

    if (!active) {
        if (g_last_page.valid) {
            if (g_debug) std::fprintf(stderr, "[so3-voice] dialog closed (f=%llu)\n", static_cast<unsigned long long>(frame));
            trigger_fade_out_5ms();
            g_last_page = {};
            g_skip_released = false;
        }
        g_prev_pad0 = pad0_buttons;
        return;
    }

    const PageKey key{dlg.dialog_addr, dlg.tok_start, dlg.page_start_idx, dlg.line_hash, true};
    const bool new_page = !(key == g_last_page);

    if (new_page) {
        g_last_page = key;
        g_line_start_frame = frame;
        g_skip_released = false;

        const ManifestEntry *entry = dlg.vanilla_voiced ? nullptr : lookup_manifest(dlg.line_hash, dlg.text_norm, dlg.msg_id, dlg.speaker);
        if (g_debug) {
            std::fprintf(stderr,
                         "[so3-voice] f=%llu slot=%u msg_id=%u page=%u spk=\"%s\" vv=%s hash=%016llx match=%s text=\"%s\"\n",
                         static_cast<unsigned long long>(frame), dlg.slot_id, dlg.msg_id, dlg.page_start_idx,
                         dlg.speaker.c_str(), dlg.vanilla_voice_id.c_str(),
                         static_cast<unsigned long long>(dlg.line_hash),
                         dlg.vanilla_voiced ? "SKIP_VANILLA" : (entry ? "HIT" : "MISS"),
                         dlg.text_norm.c_str());
        }

        if (dlg.vanilla_voiced) {
            trigger_fade_out_5ms();
        } else if (entry) {
            std::vector<float> pcm;
            if (load_wav_mono_48k(entry->wav_path, pcm)) {
                if (g_debug) {
                    std::fprintf(stderr, "[so3-voice] playing %s (%.2f s)\n",
                                 ps2::os::utf8(entry->wav_path).c_str(),
                                 static_cast<double>(pcm.size()) / static_cast<double>(kOutRate));
                }
                start_playback(std::move(pcm));
            } else {
                std::fprintf(stderr, "[so3-voice] failed to load WAV: %s\n", ps2::os::utf8(entry->wav_path).c_str());
                trigger_fade_out_5ms();
            }
        } else {
            trigger_fade_out_5ms();
        }
    } else if (dlg.vanilla_voiced && g_sync_holding.load(std::memory_order_acquire)) {
        // Defensive guard: if a vanilla voice handle activated mid-page, stop custom voice immediately.
        trigger_fade_out_5ms();
    }

    // Player skip detection (fresh rising edge on Cross / Circle / Start after 3-frame debounce)
    const bool skip_edge = ((pad0_buttons & kSkipMask) != 0) && ((g_prev_pad0 & kSkipMask) == 0);
    if (skip_edge && frame >= g_line_start_frame + 3u && g_sync_holding.load(std::memory_order_acquire)) {
        if (g_debug) {
            std::fprintf(stderr, "[so3-voice] player skip (pad0=%04X, f=%llu): 5ms fade-out & release timer\n",
                         pad0_buttons, static_cast<unsigned long long>(frame));
        }
        g_skip_released = true;
        trigger_fade_out_5ms();
    }

    // Hold EE auto-advance countdown (>= 2 frames) while custom WAV + 150 ms breath pad plays
    if (!dlg.vanilla_voiced && !g_skip_released && g_sync_holding.load(std::memory_order_acquire)) {
        if (dlg.win_state == 1) {
            const float cur = rdf32(ee_ram, dlg.win_addr + kWinWaitTimerOff);
            if (cur > 0.0f && cur < 3.0f) wrf32(ee_ram, dlg.win_addr + kWinWaitTimerOff, 3.0f);
        } else if (dlg.is_field_dialog && dlg.win_state == 4) {
            const std::uint8_t sync_bits = ee_ram[dlg.dialog_addr + kDlgFieldSyncBitsOff];
            const std::uint16_t field_flags = rd16(ee_ram, dlg.dialog_addr + kDlgFieldFlagsOff);
            if ((sync_bits & 0x04u) != 0 && (field_flags & 0x0400u) != 0) {
                const float cur = rdf32(ee_ram, dlg.dialog_addr + kDlgFieldWaitTimerOff);
                if (cur < 3.0f) wrf32(ee_ram, dlg.dialog_addr + kDlgFieldWaitTimerOff, 3.0f);
            }
        }
    }

    g_prev_pad0 = pad0_buttons;
}

void mix(std::int16_t *stereo_samples, std::size_t frames) {
    if (!g_enabled.load(std::memory_order_relaxed) || !stereo_samples || frames == 0) return;
    if (g_paused.load(std::memory_order_acquire)) return;

    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (!lock.owns_lock()) return;

    // Fast path when completely idle and BGM duck gain is fully restored
    if (!g_playing && g_pad_left == 0 && g_duck_gain >= 0.9999f) return;

    const std::size_t total = g_pcm.size();
    for (std::size_t i = 0; i < frames; ++i) {
        const float target_duck = g_playing ? kDuckTarget : 1.0f;
        if (g_duck_gain > target_duck) {
            g_duck_gain = std::max(target_duck, g_duck_gain - kDuckStep);
        } else if (g_duck_gain < target_duck) {
            g_duck_gain = std::min(target_duck, g_duck_gain + kDuckStep);
        }

        float v = 0.0f;
        if (g_playing) {
            if (g_pos < total) {
                float env = 1.0f;
                // 3 ms fade-in at clip start
                if (g_pos < kEdgeFadeSamples) {
                    env *= static_cast<float>(g_pos) / static_cast<float>(kEdgeFadeSamples);
                }
                // 3 ms fade-out at natural clip end
                const std::size_t rem = total - g_pos;
                if (rem <= kEdgeFadeSamples) {
                    env *= static_cast<float>(rem - 1u) / static_cast<float>(kEdgeFadeSamples);
                }
                // 5 ms fade-out on skip / box close / hash change
                if (g_fading_out) {
                    if (g_fade_left > 0) {
                        env *= static_cast<float>(g_fade_left) / static_cast<float>(g_fade_total);
                        --g_fade_left;
                    } else {
                        env = 0.0f;
                        g_playing = false;
                        g_fading_out = false;
                    }
                }
                v = g_pcm[g_pos] * env;
                ++g_pos;
                if (g_pos >= total) {
                    g_playing = false;
                    g_fading_out = false;
                }
            } else {
                g_playing = false;
                g_fading_out = false;
            }
        } else if (g_pad_left > 0) {
            --g_pad_left;
            if (g_pad_left == 0) {
                g_sync_holding.store(false, std::memory_order_release);
            }
        }

        if (!g_playing && g_pad_left == 0) {
            g_sync_holding.store(false, std::memory_order_release);
        }

        const float voice_s16 = v * 32767.0f;
        for (int ch = 0; ch < 2; ++ch) {
            const float bgm = static_cast<float>(stereo_samples[i * 2 + ch]) * g_duck_gain;
            const float mixed = std::clamp(bgm + voice_s16, -32768.0f, 32767.0f);
            stereo_samples[i * 2 + ch] = static_cast<std::int16_t>(mixed);
        }
    }
}

}  // namespace ps2::so3_voice
