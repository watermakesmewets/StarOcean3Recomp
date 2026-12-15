#include "storyguide.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ps2/memory.hpp"
#include "so3_quests.hpp"

namespace storyguide {
namespace {

const Step kSteps[] = {
#include "story_guide_data.inc"
};
constexpr int kCount = static_cast<int>(sizeof(kSteps) / sizeof(kSteps[0]));

// --- Where SO3 (US, both discs) keeps what the guide needs. Found by loading 30+ community saves at known story
// points plus the user's saves and comparing EE memory (docs/story-guide.md, tools/story_flag_search.py):
// * 0x0054F600..0x0054FC80: the story event flags (a bit array). The number of set bits only ever grows as the
//   story moves on, for every player tested (113 at the start ... ~2630 after the ending). This is the progress.
// * 0x0055ED74: u16 id of the current map. 0x0030EF70: the game's map name table, 0x24 bytes per map (Shift-JIS
//   full-width text, e.g. id 261 "Bequerel Mt Path", 236 "Gemity", 1291 entries). Same addresses on disc 2.
// * 0x0062C884: low 16 bits are a scenario counter (logged for reference; it varies more between players).
constexpr std::uint32_t kFlagsBegin = 0x0054F600u, kFlagsEnd = 0x0054FC80u;
constexpr std::uint32_t kMapIdAddr = 0x0055ED74u, kMapTable = 0x0030EF70u, kMapEntry = 0x24u;
constexpr unsigned kMapCount = 1291;
constexpr std::uint32_t kScenarioAddr = 0x0062C884u;

// Calibration: story flags set -> step of docs/story_guide.tsv, from real saves (location + play time decided the
// step). Steps between two points are interpolated, then snapped to a step in the current map's area.
struct Anchor {
    unsigned flags;
    int step;
};
constexpr Anchor kAnchors[] = {
    {0, 1},       {115, 3},     // new game / Evacuation Corridor (3 saves)
    {193, 7},                   // Whipple
    {400, 17},                  // Kirlsa (2 saves: 380, 418)
    {642, 19},    {653, 20},    // Bequerel Mountain Path, Arias (user's saves)
    {1250, 26},                 // Peterny
    {1391, 47},                 // Surferio
    {1632, 58},                 // Castle Aquaria (end of disc 1)
    {1735, 60},                 // Flagship Diplo (start of disc 2)
    {2092, 63},                 // Battleship Aquaelie
    {2179, 69},                 // Gemity
    {2222, 72},                 // Sphere Company
    {2398, 83},                 // Spiral Tower
    {2600, 85},                 // after the ending (clear data: 2625, 2630)
};
constexpr int kAnchorCount = static_cast<int>(sizeof(kAnchors) / sizeof(kAnchors[0]));

unsigned popcount8(unsigned b) {
    unsigned n = 0;
    for (; b; b &= b - 1) ++n;
    return n;
}

int estimate_step(unsigned f) {
    if (f <= kAnchors[0].flags) return kAnchors[0].step;
    for (int i = 1; i < kAnchorCount; ++i)
        if (f <= kAnchors[i].flags) {
            const Anchor &a = kAnchors[i - 1], &b = kAnchors[i];
            return a.step + static_cast<int>(static_cast<long>(f - a.flags) * (b.step - a.step) / static_cast<long>(b.flags - a.flags));
        }
    return kAnchors[kAnchorCount - 1].step;
}

// Shift-JIS full-width text of the map table -> plain ASCII
std::string sjis_to_ascii(std::uint32_t addr, std::size_t max_bytes) {
    std::string out;
    for (std::size_t i = 0; i + 1 < max_bytes;) {
        const unsigned c = ps2::ld8(addr + static_cast<std::uint32_t>(i));
        if (c == 0) break;
        if (c < 0x80) {
            out += static_cast<char>(c);
            ++i;
            continue;
        }
        const unsigned w = c << 8 | ps2::ld8(addr + static_cast<std::uint32_t>(i) + 1);
        i += 2;
        if (w >= 0x8260 && w <= 0x8279) out += static_cast<char>('A' + (w - 0x8260));
        else if (w >= 0x8281 && w <= 0x829A) out += static_cast<char>('a' + (w - 0x8281));
        else if (w >= 0x824F && w <= 0x8258) out += static_cast<char>('0' + (w - 0x824F));
        else if (w == 0x8140) out += ' ';
        else if (w == 0x8165 || w == 0x8166) out += '\'';
        else if (w == 0x8144) out += '.';
        else if (w == 0x815B || w == 0x817C) out += '-';
        else if (w == 0x8194) out += '#';
        else if (w == 0x8169) out += '(';
        else if (w == 0x816A) out += ')';
        else out += '?';
    }
    return out;
}

// "The Diplo" ~ "Flagship Diplo", "Evac Corridor" ~ "Evacuation Corridor", "Bequerel Mt Path" ~ "Bequerel Mountain Path"
std::string key_word(const std::string &name) {
    static const char *const skip[] = {"the", "flagship", "battleship", "transport", "ship", "planet", "sacred", "city", "of", "castle"};
    std::string word, best;
    auto flush = [&] {
        if (word.size() >= 3 && best.empty()) {
            bool s = false;
            for (const char *k : skip) s |= word == k;
            if (!s) best = word;
        }
        word.clear();
    };
    for (char ch : name) {
        if (std::isalpha(static_cast<unsigned char>(ch))) word += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        else flush();
    }
    flush();
    return best.substr(0, 5);
}

bool same_area(const std::string &map, const char *area) {
    const std::string a = key_word(map), b = key_word(area);
    if (a.empty() || b.empty()) return false;
    // Castle Aquaria is in Aquios: its steps count for both
    if ((a == "aquar" && b == "aquio") || (a == "aquio" && b == "aquar")) return true;
    return a == b;
}

std::string fit(const std::string &s, std::size_t n) { return s.size() <= n ? s : s.substr(0, n - 3) + "..."; }

void add_step(std::vector<std::string> &out, const Step &s, const char *tag) {
    char head[160];
    std::snprintf(head, sizeof head, "%s %d/%d  %s - %s", tag, s.step, kCount, s.planet, s.area);
    out.push_back(fit(head, 70));
    out.push_back(fit(std::string("   ") + s.objective, 70));
    if (s.boss && *s.boss) out.push_back(fit(std::string("   Boss: ") + s.boss, 70));
    if (s.notes && *s.notes) out.push_back(fit(std::string("   Tip: ") + s.notes, 70));
    if (s.missables && *s.missables) {
        std::string m = s.missables;
        if (const std::size_t bar = m.find(" | "); bar != std::string::npos) m.erase(bar);
        out.push_back(fit("   Don't miss: " + m, 70));
    }
}

// the bullets of one " | " list, at most max of them
std::vector<std::string> bullets(const char *list, std::size_t max) {
    std::vector<std::string> out;
    if (!list) return out;
    std::string s = list;
    while (!s.empty() && out.size() < max) {
        const std::size_t bar = s.find(" | ");
        out.push_back(s.substr(0, bar));
        s = bar == std::string::npos ? std::string() : s.substr(bar + 3);
    }
    return out;
}

std::string map_name() {
    const unsigned id = ps2::ld16(kMapIdAddr);
    if (id == 0 || id >= kMapCount) return {};
    return sjis_to_ascii(kMapTable + id * kMapEntry, kMapEntry);
}

int current_step(unsigned flags, const std::string &map, bool &snapped) {
    const int est = std::clamp(estimate_step(flags), 1, kCount);
    snapped = false;
    if (map.empty()) return est;
    // the map says where the player is; among the steps in that area take the one nearest the flag estimate
    int best = -1, best_d = 1 << 30;
    for (const Step &s : kSteps) {
        if (!same_area(map, s.area)) continue;
        const int d = std::abs(s.step - est);
        if (d < best_d || (d == best_d && s.step > best)) best = s.step, best_d = d;
    }
    if (best > 0 && best_d <= 12) {
        snapped = true;
        return best;
    }
    return est;
}

}  // namespace

unsigned story_counter() {
    unsigned n = 0;
    for (std::uint32_t a = kFlagsBegin; a < kFlagsEnd; ++a) n += popcount8(ps2::ld8(a));
    return n;
}
unsigned event_counter() { return ps2::ld32(kScenarioAddr) & 0xFFFFu; }

std::vector<std::string> lines() {
    std::vector<std::string> out;
    out.push_back("STORY GUIDE   (End: close)");
    // sanity: SO3's map name table starts with "Starting Map"; anything else is another game or not loaded yet
    if (sjis_to_ascii(kMapTable, kMapEntry).rfind("Starting", 0) != 0) {
        out.push_back("No Star Ocean 3 story data found yet.");
        return out;
    }
    // the same step as the Quests page (host/so3_quests.cpp): the loaded save's map and disc, or where the player marked it
    std::string map;
    const int step = ps2::so3_quests::story_step(map);
    const int cur = std::clamp(step, 1, kCount);
    char info[160];
    std::snprintf(info, sizeof info, "Location: %s", map.empty() ? "-" : map.c_str());
    out.push_back(fit(info, 70));
    out.push_back("");
    if (step > kCount) {
        out.push_back("NOW   Game cleared - the main story is done.");
        out.push_back("   Optional: Urssa Lava Caves, Maze of Tribulations, Sphere 211,");
        out.push_back("   Battle Trophies, Private Actions, item creation.");
        return out;
    }
    if (cur > 1) {
        const Step &p = kSteps[cur - 2];
        out.push_back(fit(std::string("Done:  ") + p.area + " - " + p.objective, 70));
        out.push_back("");
    }
    add_step(out, kSteps[cur - 1], "NOW ");
    for (int i = cur; i < std::min(kCount, cur + 2); ++i) {
        out.push_back("");
        add_step(out, kSteps[i], "NEXT");
    }
    return out;
}

std::vector<std::string> heads_up() {
    static const bool off = [] {
        const char *e = std::getenv("PS2_STORY_HEADSUP");
        return e && *e == '0';
    }();
    static int marked = -1, seen = -1, same = 0;
    std::vector<std::string> out;
    if (off || sjis_to_ascii(kMapTable, kMapEntry).rfind("Starting", 0) != 0) return out;
    std::string map;
    const int step = ps2::so3_quests::story_step(map);
    if (step <= 0) return out;
    // a step must hold for three polls before it counts: the map changes a moment before the flags do
    same = step == seen ? same + 1 : 0;
    seen = step;
    if (same < 2 || step == marked) return out;
    const int was = marked;
    marked = step;
    if (was < 0 || step < was || step > was + 2) {
        std::fprintf(stderr, "[story] heads-up mark set at step %d (no panel: %s)\n", step, was < 0 ? "first look" : "a jump");
        return out;
    }
    if (step > kCount) {
        out.push_back("STORY CLEARED   (Page Up: Quests)");
        out.push_back("The main story is done. Post-Game: Urssa Lava Caves, the Maze,");
        out.push_back("Sphere 211 and Battle Trophies wait on the Quests page.");
        return out;
    }
    const Step &s = kSteps[step - 1];
    char head[160];
    std::snprintf(head, sizeof head, "NEW STEP %d/%d   (Page Up: full card)", s.step, kCount);
    out.push_back(head);
    out.push_back(fit(std::string(s.planet) + " - " + s.area, 70));
    out.push_back(fit(std::string("   ") + s.objective, 70));
    if (s.boss && *s.boss) out.push_back(fit(std::string("   Boss ahead: ") + s.boss, 70));
    for (const std::string &m : bullets(s.missables, 2)) out.push_back(fit("   Don't miss: " + m, 70));
    for (const std::string &p : bullets(s.pas, 1)) out.push_back(fit("   Private Action: " + p, 70));
    std::fprintf(stderr, "[story] heads-up: step %d -> %d\n", was, step);
    return out;
}

void log_changes() {
    static const bool on = std::getenv("PS2_STORY_LOG") != nullptr;
    if (!on) return;
    static unsigned last_f = ~0u, last_e = ~0u;
    static std::string last_m;
    const unsigned f = story_counter(), e = event_counter();
    const std::string m = map_name();
    if (f != last_f || e != last_e || m != last_m) {
        bool snapped = false;
        const int s = current_step(f, m, snapped);
        std::fprintf(stderr, "[story] flags %u scenario %u map \"%s\" -> step %d%s\n", f, e, m.c_str(), s, snapped ? "" : " (approx)");
        last_f = f;
        last_e = e;
        last_m = m;
    }
}

}  // namespace storyguide
