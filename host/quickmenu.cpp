#include "quickmenu.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace quickmenu {
namespace {

// The baked Bahnschrift font (4 sizes, anti-aliased alpha) and the icon masks (20 and 36 pixels; the pointing hand among them), made by
// tools/gen_quickmenu_assets.py.
#include "quickmenu_font.inc"
#include "quickmenu_icons.inc"

constexpr int kEntries = 13;
constexpr Command kCommands[kEntries] = {Command::resume,   Command::save,       Command::load, Command::cheats, Command::quests, Command::disc, Command::look,
                                         Command::scale,    Command::sharp_2d,   Command::fullscreen, Command::keys, Command::change_keys, Command::quit};
constexpr Icon kEntryIcons[kEntries] = {Icon::play,       Icon::save,          Icon::load,  Icon::cheats,  Icon::quests,  Icon::disc,  Icon::look,
                                        Icon::scale,      Icon::sharp,         Icon::fullscreen, Icon::keys, Icon::change_keys, Icon::quit};
// the program's key for the same thing, shown as small dim text at the right end of the entry
constexpr const char *kKeys[kEntries] = {"F1", "F5", "F8", "PgDn", "PgUp", "", "F2", "", "", "F11", "", "", ""};
constexpr int kCheatEntries = 24;
constexpr Command kCheatCommands[kCheatEntries] = {Command::cheat_fol_100k,     Command::cheat_fol_1m,          Command::cheat_fol_max,
                                                   Command::cheat_fol_lock,     Command::cheat_refill_hp_mp,    Command::cheat_max_hp_mp,
                                                   Command::cheat_exp_100k,     Command::cheat_max_level,       Command::cheat_max_sp,
                                                   Command::cheat_max_cp,       Command::cheat_boost_items,     Command::cheat_give_items,      Command::cheat_trophies,
                                                   Command::cheat_inf_hp_mp,    Command::cheat_inf_fury,        Command::cheat_fury_99,         Command::cheat_max_bonus_gauge,
                                                   Command::cheat_bonus_on_battle, Command::cheat_code_0,  Command::cheat_code_1,  Command::cheat_code_2,
                                                   Command::cheat_code_3,       Command::cheat_code_4,          Command::none};
constexpr Icon kCheatIcons[kCheatEntries] = {Icon::coins,   Icon::coins,  Icon::coins,  Icon::wallet, Icon::heart,    Icon::shield,
                                             Icon::crown,   Icon::crown,  Icon::zap,    Icon::zap,    Icon::backpack, Icon::gift,     Icon::trophy,
                                             Icon::heart,   Icon::flame,  Icon::flame,  Icon::gauge,  Icon::gauge,
                                             Icon::save,    Icon::swords, Icon::coins,  Icon::crown,  Icon::backpack, Icon::back};
// the cheats page's section headers: not lines of their own (the highlight and kCheatCommands skip them), only room above a line
constexpr int kCheatSections = 5;
constexpr int kSectionStart[kCheatSections] = {0, 4, 10, 13, 18};
constexpr const char *kSectionNames[kCheatSections] = {"MONEY", "PARTY", "ITEMS & TROPHIES", "BATTLE", "GAME HACKS"};
bool cheat_toggle(Command c) {
    return c == Command::cheat_inf_hp_mp || c == Command::cheat_inf_fury || c == Command::cheat_fury_99 || c == Command::cheat_max_bonus_gauge ||
           c == Command::cheat_fol_lock || c == Command::cheat_bonus_on_battle || c == Command::cheat_code_0 || c == Command::cheat_code_1 ||
           c == Command::cheat_code_2 || c == Command::cheat_code_3 || c == Command::cheat_code_4;
}
int section_rows(int sec) { return (sec + 1 < kCheatSections ? kSectionStart[sec + 1] : kCheatEntries - 1) - kSectionStart[sec]; }
constexpr int kVisibleRows = 11;  // lines of the keys page shown at once; the page scrolls
constexpr int kQuestVisibleRows = 12;
constexpr int kTwoColumnsFrom = 800;  // narrower windows get the cheats and quests pages in one column

// ---------------------------------------------------------------------------------------------------------------------------------------
// Colours (Star Ocean 3's menus): straight RGBA, red in the low byte.
constexpr std::uint32_t rgba(int r, int g, int b, int a) {
    return static_cast<std::uint32_t>(r) | static_cast<std::uint32_t>(g) << 8 | static_cast<std::uint32_t>(b) << 16 | static_cast<std::uint32_t>(a) << 24;
}
constexpr std::uint32_t with_alpha(std::uint32_t c, int a) { return (c & 0x00FFFFFFu) | static_cast<std::uint32_t>(a) << 24; }
// the emerald-teal card body, its brushed silver frame and the grey corner tab
constexpr std::uint32_t kTealTop = rgba(0x01, 0x51, 0x52, 242), kTealMid = rgba(0x01, 0x37, 0x37, 244), kTealBot = rgba(0x00, 0x05, 0x05, 246);
constexpr std::uint32_t kSilverHi = rgba(0xE6, 0xE4, 0xE3, 255), kSilverMid = rgba(0xC2, 0xBE, 0xBF, 255), kSilverLo = rgba(0x9A, 0x99, 0x94, 255),
                        kBladeHi = rgba(0xF2, 0xEE, 0xED, 255), kOutline = rgba(0x4A, 0x4C, 0x4E, 255), kTealLine = rgba(0x11, 0x52, 0x4E, 255),
                        kTab = rgba(0xAD, 0xAD, 0xAD, 255);
// the highlight: luminous yellow-lime text over a golden underline
constexpr std::uint32_t kLime = rgba(0xEA, 0xFF, 0x76, 255), kGoldLine = rgba(0xE4, 0xE5, 0x4B, 255);
// the orange submenu triangles and NOW plates
constexpr std::uint32_t kOrange = rgba(0xDC, 0x6E, 0x23, 255), kOrangeHi = rgba(0xE8, 0x8D, 0x56, 255), kOrangeLo = rgba(0xA8, 0x4C, 0x12, 255),
                        kOrangeEdge = rgba(0x3A, 0x1A, 0x08, 255);
// the slanted gauges: their slab, the Fury green, the MP blue-green and the battle HUD cyan
constexpr std::uint32_t kSlab = rgba(0x07, 0x1A, 0x1A, 255), kFury0 = rgba(0x35, 0xA7, 0x1C, 255), kFury1 = rgba(0x86, 0xBB, 0x35, 255),
                        kFury2 = rgba(0xD5, 0xD4, 0x2E, 255), kMp0 = rgba(0x32, 0x5D, 0xBC, 255), kMp1 = rgba(0x7D, 0xA2, 0x9B, 255),
                        kMp2 = rgba(0xC5, 0xDB, 0x9A, 255), kCyan0 = rgba(0x0E, 0xBC, 0xC7, 255), kCyan1 = rgba(0x0D, 0x98, 0x9B, 255);
// text
constexpr std::uint32_t kWhite = rgba(255, 255, 255, 255), kText = rgba(0xF7, 0xF7, 0xF2, 255), kMuted = rgba(0xB2, 0xC4, 0xC0, 255),
                        kDim = rgba(0x8C, 0xAA, 0xA6, 255), kInk = rgba(0x14, 0x1E, 0x1E, 255), kDanger = rgba(0xF2, 0x6B, 0x55, 255),
                        kDangerHi = rgba(0xFF, 0xA8, 0x90, 255), kClear = rgba(0, 0, 0, 0);

float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
float smooth(float e0, float e1, float x) {
    const float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t) {
    std::uint32_t o = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const float va = static_cast<float>((a >> sh) & 0xFFu), vb = static_cast<float>((b >> sh) & 0xFFu);
        o |= static_cast<std::uint32_t>(va + (vb - va) * t + 0.5f) << sh;
    }
    return o;
}
// distance from a point to a rounded rectangle (centre cx, cy, half sizes hx, hy, corner radius r): negative inside
float sdf_rrect(float px, float py, float cx, float cy, float hx, float hy, float r) {
    const float qx = std::fabs(px - cx) - (hx - r), qy = std::fabs(py - cy) - (hy - r);
    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

// How a shape is filled: a gradient of two or three stops, top to bottom or left to right.
struct Fill {
    std::uint32_t top = kClear, bot = kClear, mid = kClear;
    float mid_at = -1.0f;  // < 0: no middle stop
    bool horizontal = false;
};
Fill solid(std::uint32_t c) {
    Fill f;
    f.top = f.bot = c;
    return f;
}
Fill grad(std::uint32_t top, std::uint32_t bot) {
    Fill f;
    f.top = top;
    f.bot = bot;
    return f;
}
Fill grad3(std::uint32_t a, std::uint32_t b, std::uint32_t c, bool horizontal = false, float mid_at = 0.5f) {
    Fill f;
    f.top = a;
    f.mid = b;
    f.bot = c;
    f.mid_at = mid_at;
    f.horizontal = horizontal;
    return f;
}
std::uint32_t fill_at(const Fill &f, float t) {
    if (f.mid_at < 0.0f) return mix(f.top, f.bot, t);
    return t < f.mid_at ? mix(f.top, f.mid, t / f.mid_at) : mix(f.mid, f.bot, (t - f.mid_at) / (1.0f - f.mid_at));
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The font and the icons.
int cap_h(const BakedFont &f) { return -f.glyphs['H' - 32].yoff; }
const Glyph &glyph(const BakedFont &f, unsigned char ch) { return f.glyphs[(ch >= 32 && ch <= 126 ? ch : '?') - 32]; }
int measure(const BakedFont &f, const std::string &s, int track = 0) {
    int w = 0;
    for (unsigned char ch : s) w += glyph(f, ch).adv + track;
    return s.empty() ? 0 : w - track;
}
std::string ellipsize(const BakedFont &f, const std::string &s, int max_w) {
    if (measure(f, s) <= max_w) return s;
    std::string t = s;
    while (!t.empty() && measure(f, t + "...") > max_w) t.pop_back();
    while (!t.empty() && (t.back() == ' ' || t.back() == ',' || t.back() == '-')) t.pop_back();
    return t + "...";
}
// word wrap into at most max_lines lines of max_w pixels; what does not fit ends the last line with "..."
std::vector<std::string> wrap(const BakedFont &f, const std::string &s, int max_w, int max_lines) {
    std::vector<std::string> words, lines;
    if (max_lines <= 0) return lines;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') ++i;
        const std::size_t j = s.find(' ', i);
        if (i < s.size()) words.push_back(s.substr(i, j == std::string::npos ? std::string::npos : j - i));
        i = j == std::string::npos ? s.size() : j;
    }
    std::string cur;
    for (const std::string &w : words) {
        const std::string cand = cur.empty() ? w : cur + " " + w;
        if (cur.empty() || measure(f, cand) <= max_w) {
            cur = cand;
        } else {
            lines.push_back(cur);
            cur = w;
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    if (static_cast<int>(lines.size()) > max_lines) {
        std::string last = lines[static_cast<std::size_t>(max_lines - 1)];
        for (std::size_t k = static_cast<std::size_t>(max_lines); k < lines.size(); ++k) last += " " + lines[k];
        lines.resize(static_cast<std::size_t>(max_lines));
        lines.back() = last + "\x01";  // force the "..." even when the cut lands on a word end
    }
    for (std::string &l : lines) {
        if (!l.empty() && l.back() == '\x01') {
            l.pop_back();
            std::string t = l;
            while (!t.empty() && measure(f, t + "...") > max_w) t.pop_back();
            while (!t.empty() && (t.back() == ' ' || t.back() == ',')) t.pop_back();
            l = t + "...";
        } else {
            l = ellipsize(f, l, max_w);
        }
    }
    return lines;
}

struct IconSet {
    const std::uint8_t *data;
    int size;
};
// the 36 pixel masks from 1400 lines up, the 20 pixel ones below
IconSet icon_set(int window_height) {
    return window_height >= 1400 ? IconSet{&kIconsLg[0][0], kIconSizeLg} : IconSet{&kIconsSm[0][0], kIconSizeSm};
}

// Sizes for one window height: the fonts (title, body, small), the icons, and a scale for every spacing.
struct Style {
    const BakedFont *title, *body, *small;
    IconSet icons;
    float k;
    int pad, row_h, margin, bev, gap;
    int px(float v) const { return static_cast<int>(std::lround(v * k)); }
};
Style style_for(int window_height) {
    Style s{&kFont_lg, &kFont_md, &kFont_sm, icon_set(window_height), 1.0f, 0, 0, 0, 0, 0};
    if (window_height > 1400) {
        s.title = &kFont_xl;
        s.body = &kFont_lg;
        s.small = &kFont_md;
        s.k = 1.6f;
    } else if (window_height < 800) {
        s.title = &kFont_md;
        s.body = &kFont_sm;
        s.small = &kFont_sm;
        s.k = 0.75f;
    }
    s.pad = s.px(18);
    s.row_h = std::max(s.body->line_h, s.icons.size) + 2 * s.px(7);
    s.margin = s.px(30);           // room around the panel for its shadow and the corner tabs
    s.bev = std::max(4, s.px(7));  // the silver frame's width
    s.gap = std::max(10, s.px(14));  // between two framed cards
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
struct Pt {
    float x, y;
};
struct Canvas {
    Picture &p;
    // straight-alpha "over": colour c (its own alpha times `cover`) on top of the pixel
    void over(int x, int y, std::uint32_t c, float cover) {
        if (x < 0 || y < 0 || x >= p.width || y >= p.height) return;
        const float a = std::min(1.0f, cover * static_cast<float>(c >> 24) / 255.0f);
        if (a <= 0.002f) return;
        std::uint32_t &d = p.rgba[static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width) + static_cast<std::size_t>(x)];
        const float da = static_cast<float>(d >> 24) / 255.0f;
        const float wd = da * (1.0f - a);
        const float oa = a + wd;
        std::uint32_t o = 0;
        for (int sh = 0; sh < 24; sh += 8) {
            const float v = (static_cast<float>((c >> sh) & 0xFFu) * a + static_cast<float>((d >> sh) & 0xFFu) * wd) / oa;
            o |= static_cast<std::uint32_t>(std::min(255.0f, v + 0.5f)) << sh;
        }
        d = o | static_cast<std::uint32_t>(std::min(255.0f, oa * 255.0f + 0.5f)) << 24;
    }
    void bounds(float x0, float y0, float x1, float y1, int &ix0, int &iy0, int &ix1, int &iy1) const {
        ix0 = std::max(0, static_cast<int>(std::floor(x0)));
        iy0 = std::max(0, static_cast<int>(std::floor(y0)));
        ix1 = std::min(p.width, static_cast<int>(std::ceil(x1)));
        iy1 = std::min(p.height, static_cast<int>(std::ceil(y1)));
    }
    // anti-aliased rounded rectangle
    void rrect(float x, float y, float w, float h, float r, const Fill &f) {
        if (w <= 0.0f || h <= 0.0f) return;
        r = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
        const float cx = x + w * 0.5f, cy = y + h * 0.5f, hx = w * 0.5f, hy = h * 0.5f;
        int x0, y0, x1, y1;
        bounds(x, y, x + w, y + h, x0, y0, x1, y1);
        for (int j = y0; j < y1; ++j) {
            const float py = static_cast<float>(j) + 0.5f;
            const std::uint32_t row = fill_at(f, clamp01((py - y) / h));
            for (int i = x0; i < x1; ++i) {
                const float px = static_cast<float>(i) + 0.5f;
                const float cov = clamp01(0.5f - sdf_rrect(px, py, cx, cy, hx, hy, r));
                if (cov <= 0.0f) continue;
                over(i, j, f.horizontal ? fill_at(f, clamp01((px - x) / w)) : row, cov);
            }
        }
    }
    // the band th pixels wide just inside a rounded rectangle's edge (the gradient runs over the whole rectangle)
    void ring(float x, float y, float w, float h, float r, float th, const Fill &f) {
        if (w <= 0.0f || h <= 0.0f || th <= 0.0f) return;
        r = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
        const float cx = x + w * 0.5f, cy = y + h * 0.5f, hx = w * 0.5f, hy = h * 0.5f, ri = std::max(0.0f, r - th);
        int x0, y0, x1, y1;
        bounds(x, y, x + w, y + h, x0, y0, x1, y1);
        for (int j = y0; j < y1; ++j) {
            const float py = static_cast<float>(j) + 0.5f;
            const std::uint32_t row = fill_at(f, clamp01((py - y) / h));
            for (int i = x0; i < x1; ++i) {
                const float px = static_cast<float>(i) + 0.5f;
                const float d = sdf_rrect(px, py, cx, cy, hx, hy, r);
                if (d >= 0.5f) continue;
                const float di = sdf_rrect(px, py, cx, cy, hx - th, hy - th, ri);
                const float cov = clamp01(0.5f - d) * clamp01(0.5f + di);
                if (cov > 0.0f) over(i, j, row, cov);
            }
        }
    }
    // soft shadow of a rounded rectangle
    void shadow(float x, float y, float w, float h, float r, float blur, std::uint32_t c) {
        r = std::min(r, std::min(w, h) * 0.5f);
        const float cx = x + w * 0.5f, cy = y + h * 0.5f;
        int x0, y0, x1, y1;
        bounds(x - blur, y - blur, x + w + blur, y + h + blur, x0, y0, x1, y1);
        for (int j = y0; j < y1; ++j)
            for (int i = x0; i < x1; ++i) {
                const float d = sdf_rrect(static_cast<float>(i) + 0.5f, static_cast<float>(j) + 0.5f, cx, cy, w * 0.5f, h * 0.5f, r);
                over(i, j, c, 1.0f - smooth(-blur * 0.5f, blur, d));
            }
    }
    // anti-aliased line from a to b, th pixels thick (round ends)
    void segment(float ax, float ay, float bx, float by, float th, std::uint32_t c) {
        int x0, y0, x1, y1;
        bounds(std::min(ax, bx) - th, std::min(ay, by) - th, std::max(ax, bx) + th, std::max(ay, by) + th, x0, y0, x1, y1);
        const float vx = bx - ax, vy = by - ay, len2 = std::max(vx * vx + vy * vy, 1e-4f);
        for (int j = y0; j < y1; ++j)
            for (int i = x0; i < x1; ++i) {
                const float px = static_cast<float>(i) + 0.5f - ax, py = static_cast<float>(j) + 0.5f - ay;
                const float t = clamp01((px * vx + py * vy) / len2);
                const float dx = px - vx * t, dy = py - vy * t;
                over(i, j, c, clamp01(th * 0.5f + 0.5f - std::sqrt(dx * dx + dy * dy)));
            }
    }
    // anti-aliased polygon (any shape, even-odd), its gradient spread over the box gx0, gy0 - gx1, gy1
    void poly(const std::vector<Pt> &pts, const Fill &f, float gx0, float gy0, float gx1, float gy1) {
        if (pts.size() < 3) return;
        float bx0 = pts[0].x, by0 = pts[0].y, bx1 = bx0, by1 = by0;
        for (const Pt &q : pts) {
            bx0 = std::min(bx0, q.x);
            by0 = std::min(by0, q.y);
            bx1 = std::max(bx1, q.x);
            by1 = std::max(by1, q.y);
        }
        int x0, y0, x1, y1;
        bounds(bx0 - 1.0f, by0 - 1.0f, bx1 + 1.0f, by1 + 1.0f, x0, y0, x1, y1);
        const std::size_t n = pts.size();
        for (int j = y0; j < y1; ++j) {
            const float py = static_cast<float>(j) + 0.5f;
            for (int i = x0; i < x1; ++i) {
                const float px = static_cast<float>(i) + 0.5f;
                bool in = false;
                float dm = 1e9f;
                for (std::size_t a = 0, b = n - 1; a < n; b = a++) {
                    const Pt &A = pts[a], &B = pts[b];
                    if ((A.y > py) != (B.y > py) && px < (B.x - A.x) * (py - A.y) / (B.y - A.y) + A.x) in = !in;
                    const float vx = B.x - A.x, vy = B.y - A.y, wx = px - A.x, wy = py - A.y;
                    const float t = clamp01((wx * vx + wy * vy) / std::max(vx * vx + vy * vy, 1e-6f));
                    const float dx = wx - vx * t, dy = wy - vy * t;
                    dm = std::min(dm, dx * dx + dy * dy);
                }
                const float cov = clamp01(0.5f + (in ? 1.0f : -1.0f) * std::sqrt(dm));
                if (cov <= 0.0f) continue;
                const float t = f.horizontal ? (px - gx0) / std::max(gx1 - gx0, 1.0f) : (py - gy0) / std::max(gy1 - gy0, 1.0f);
                over(i, j, fill_at(f, clamp01(t)), cov);
            }
        }
    }
    void poly(const std::vector<Pt> &pts, const Fill &f) {
        float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
        for (const Pt &q : pts) {
            bx0 = std::min(bx0, q.x);
            by0 = std::min(by0, q.y);
            bx1 = std::max(bx1, q.x);
            by1 = std::max(by1, q.y);
        }
        poly(pts, f, bx0, by0, bx1, by1);
    }
    // a horizontal hairline whose alpha goes from a0 to a1, with soft ends
    void hline(int x, int y, int w, int th, std::uint32_t c, float a0, float a1) {
        if (w <= 0) return;
        const float soft = std::min(12.0f, static_cast<float>(w) * 0.2f);
        for (int i = 0; i < w; ++i) {
            const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(w);
            const float ends = std::min({1.0f, (static_cast<float>(i) + 0.5f) / soft, (static_cast<float>(w - i) - 0.5f) / soft});
            for (int j = 0; j < th; ++j) over(x + i, y + j, c, (a0 + (a1 - a0) * t) * ends);
        }
    }
    // text with its baseline at `base`; returns the pen's end
    int text(const BakedFont &f, int x, int base, const std::string &s, std::uint32_t c, int track = 0) {
        for (unsigned char ch : s) {
            const Glyph &g = glyph(f, ch);
            const std::uint8_t *a = f.alpha + g.off;
            for (int yy = 0; yy < g.h; ++yy)
                for (int xx = 0; xx < g.w; ++xx) {
                    const std::uint8_t v = a[yy * g.w + xx];
                    if (v) over(x + g.xoff + xx, base + g.yoff + yy, c, static_cast<float>(v) / 255.0f);
                }
            x += g.adv + track;
        }
        return x;
    }
    void icon(const IconSet &set, int x, int y, Icon ic, std::uint32_t c) {
        const int idx = static_cast<int>(ic);
        if (idx < 0 || idx >= static_cast<int>(Icon::count)) return;
        const std::uint8_t *src = set.data + static_cast<std::size_t>(idx) * static_cast<std::size_t>(set.size * set.size);
        for (int dy = 0; dy < set.size; ++dy)
            for (int dx = 0; dx < set.size; ++dx) {
                const std::uint8_t v = src[dy * set.size + dx];
                if (v) over(x + dx, y + dy, c, std::min(1.0f, static_cast<float>(v) * 1.08f / 255.0f));
            }
    }
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// Pieces of the panels.

// Sizes the picture for a panel of w x h whose top-left is at (wx, wy) in the window, with room around it for the shadow; ox, oy: the
// panel's top-left inside the picture.
void begin(Picture &out, const Style &s, int window_width, int window_height, int wx, int wy, int w, int h, int &ox, int &oy) {
    const int m = s.margin;
    out.x = std::max(0, wx - m);
    out.y = std::max(0, wy - m);
    ox = wx - out.x;
    oy = wy - out.y;
    out.width = std::max(1, std::min(ox + w + m, window_width - out.x));
    out.height = std::max(1, std::min(oy + h + m, window_height - out.y));
    out.rgba.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height), kClear);
}

// the top of a page h pixels high: centred, but low enough for the top card's corner tab when the window has the room
int place_y(const Style &s, int window_height, int h) {
    const int room = window_height - h;
    return std::max(0, std::max(room / 2, std::min(room, std::max(4, s.px(9)))));
}

// baseline that centres a font's capitals on cy
int base_for(const BakedFont &f, int cy) { return cy + cap_h(f) / 2; }
int shadow_off(const Style &s) { return std::max(1, s.px(1.5f)); }
// text and icons with the dark drop shadow every Star Ocean 3 menu label has; text returns the pen's end
int stext(Canvas &c, const Style &s, const BakedFont &f, int x, int base, const std::string &t, std::uint32_t col, int track = 0) {
    const int o = shadow_off(s);
    c.text(f, x + o, base + o, t, rgba(0, 0, 0, static_cast<int>(col >> 24) * 210 / 255), track);
    return c.text(f, x, base, t, col, track);
}
void sicon(Canvas &c, const Style &s, int x, int y, Icon ic, std::uint32_t col) {
    const int o = shadow_off(s);
    c.icon(s.icons, x + o, y + o, ic, rgba(0, 0, 0, 190));
    c.icon(s.icons, x, y, ic, col);
}

// the grey tab on a card's top-left corner
void corner_tab(Canvas &c, const Style &s, int x, int y) {
    const float th = std::max(4.0f, 7.0f * s.k), sl = th * 0.9f, x0 = static_cast<float>(x + s.px(12)), tw = static_cast<float>(s.px(54));
    const float top = static_cast<float>(y) - th, foot = static_cast<float>(y) + static_cast<float>(s.bev) * 0.6f;
    c.poly({{x0 - sl - 1.3f, foot}, {x0 - 0.8f, top - 1.2f}, {x0 + tw + 0.8f, top - 1.2f}, {x0 + tw + sl + 1.3f, foot}}, solid(kOutline));
    c.poly({{x0 - sl, foot}, {x0, top}, {x0 + tw, top}, {x0 + tw + sl, foot}}, grad3(rgba(0xD8, 0xD7, 0xD5, 255), kTab, rgba(0x86, 0x86, 0x84, 255)));
    c.segment(x0 + 1.0f, top + 0.9f, x0 + tw - 1.0f, top + 0.9f, 1.0f, rgba(255, 255, 255, 170));
}

// A framed card: its shadow, the emerald-teal body, the thin teal line inside the frame, the brushed silver bevel (a light outer ridge
// over a darker inner one, lit from above), the dark outline and, when asked, the corner tab.
void frame(Canvas &c, const Style &s, int x, int y, int w, int h, bool tab = true) {
    const float X = static_cast<float>(x), Y = static_cast<float>(y), W = static_cast<float>(w), H = static_cast<float>(h);
    const float r = std::max(2.0f, 3.0f * s.k), b = static_cast<float>(s.bev);
    c.shadow(X + static_cast<float>(s.px(3)), Y + static_cast<float>(s.px(7)), W, H, r, static_cast<float>(s.px(16)), rgba(0, 0, 0, 150));
    c.rrect(X + b - 1.0f, Y + b - 1.0f, W - 2.0f * b + 2.0f, H - 2.0f * b + 2.0f, 1.0f, grad3(kTealTop, kTealMid, kTealBot, false, 0.5f));
    // a soft light on the body's upper part
    c.rrect(X + b, Y + b, W - 2.0f * b, std::min(H * 0.4f, static_cast<float>(s.px(90))), 1.0f, grad(rgba(0x4F, 0xB8, 0xB0, 30), rgba(0x4F, 0xB8, 0xB0, 0)));
    c.ring(X + b - 1.0f, Y + b - 1.0f, W - 2.0f * b + 2.0f, H - 2.0f * b + 2.0f, 1.0f, std::max(1.0f, 1.5f * s.k), solid(kTealLine));
    const float outer = std::max(1.0f, std::round((b - 1.0f) * 0.5f));
    c.ring(X + 1.0f, Y + 1.0f, W - 2.0f, H - 2.0f, r - 1.0f, outer, grad3(kBladeHi, kSilverHi, kSilverMid, false, 0.3f));
    c.ring(X + 1.0f + outer, Y + 1.0f + outer, W - 2.0f - 2.0f * outer, H - 2.0f - 2.0f * outer, std::max(0.0f, r - 1.0f - outer), b - 1.0f - outer,
           grad3(kSilverLo, rgba(0x80, 0x80, 0x7C, 255), rgba(0x5C, 0x5E, 0x5E, 255), false, 0.5f));
    c.ring(X, Y, W, H, r, 1.0f, solid(kOutline));
    c.hline(x + 2, y + 1, w - 4, 1, kWhite, 0.75f, 0.35f);
    if (tab) corner_tab(c, s, x, y);
}

// the header: a white drop-shadowed title over the sweeping white-silver blade, which curls up on its left end
int blade_h(const Style &s) { return std::max(4, s.px(7)); }
int curl_r(const Style &s) { return std::max(7, s.px(12)); }
int header_h(const Style &s) { return s.bev + s.pad + cap_h(*s.title) + s.px(9) + blade_h(s) + s.px(12); }
int title_x(const Style &s, int ox) { return ox + s.bev + s.px(10) + curl_r(s) + s.px(6); }
int header_need(const Style &s, const std::string &title, const std::string &right) {
    return title_x(s, 0) + measure(*s.title, title) + s.px(40) + measure(*s.small, right) + s.px(16) + s.bev;
}
int title_cy(const Style &s, int oy) { return oy + s.bev + s.pad + cap_h(*s.title) / 2; }
void header(Canvas &c, const Style &s, int ox, int oy, int w, const std::string &title, const std::string &right) {
    const float R = static_cast<float>(curl_r(s)), bh = static_cast<float>(blade_h(s));
    const float bx0 = static_cast<float>(title_x(s, ox) - s.px(6)), by0 = static_cast<float>(oy + s.bev + s.pad + cap_h(*s.title) + s.px(9));
    const float bx1 = static_cast<float>(ox) + static_cast<float>(w) * 0.78f, tipy = by0 + bh * 0.30f;
    const float u = std::max(1.0f, 1.5f * s.k);  // the darker underside shows this far below
    // the curl: from the blade's left end down, round to the left and up
    const float ccx = bx0, ccy = by0 + bh * 0.5f - R;
    constexpr int kSteps = 28;
    for (int pass = 0; pass < 2; ++pass) {
        float lx = 0.0f, ly = 0.0f;
        for (int k = 0; k <= kSteps; ++k) {
            const float t = static_cast<float>(k) / kSteps, a = (90.0f + 185.0f * t) * 3.14159265f / 180.0f;
            const float x = ccx + R * std::cos(a), y = ccy + R * std::sin(a);
            const float th = bh * (1.0f - 0.82f * t);
            if (k > 0) {
                if (pass == 0) c.segment(lx, ly + u, x, y + u, th, kSilverLo);
                else c.segment(lx, ly, x, y, th, mix(kBladeHi, kSilverHi, t));
            }
            lx = x;
            ly = y;
        }
    }
    c.poly({{bx0, by0 + u}, {bx1, tipy + u}, {bx0, by0 + bh + u}}, solid(kSilverLo));
    c.poly({{bx0 - 0.5f, by0}, {bx1, tipy}, {bx0 - 0.5f, by0 + bh}}, grad(kBladeHi, kSilverHi));
    // a hairline carries the blade on to the right edge
    const int hx = static_cast<int>(bx1) - s.px(40);
    c.hline(hx, static_cast<int>(tipy), ox + w - s.bev - s.px(14) - hx, 1, kSilverHi, 0.55f, 0.0f);
    const int cy = title_cy(s, oy);
    const int o = std::max(2, s.px(2));
    c.text(*s.title, title_x(s, ox) + o, base_for(*s.title, cy) + o, title, rgba(0, 0, 0, 200));
    c.text(*s.title, title_x(s, ox), base_for(*s.title, cy), title, kWhite);
    if (!right.empty()) {
        const int rx = ox + w - s.bev - s.px(16) - measure(*s.small, right);
        stext(c, s, *s.small, rx, base_for(*s.small, cy), right, kSilverMid);
    }
}

// the white pointing hand on the left of the highlighted line
int cursor_w(const Style &s) { return s.icons.size + s.px(6); }
void hand(Canvas &c, const Style &s, int x, int cy) { sicon(c, s, x - s.px(2), cy - s.icons.size / 2, Icon::cursor_hand, kWhite); }

// a line's label: white, or (highlighted) yellow-lime over a golden underline with its dark shadow line; returns the text's end
int label(Canvas &c, const Style &s, const BakedFont &f, int x, int cy, const std::string &t, bool lit, std::uint32_t col,
          std::uint32_t lit_col = kLime) {
    const int base = base_for(f, cy);
    const int end = stext(c, s, f, x, base, t, lit ? lit_col : col);
    if (lit && end > x) {
        const int th = std::max(2, s.px(2)), uy = base + std::max(3, s.px(4));
        c.rrect(static_cast<float>(x + 1), static_cast<float>(uy + th), static_cast<float>(end - x), static_cast<float>(std::max(1, s.px(1.5f))), 0.0f,
                solid(rgba(0, 0, 0, 190)));
        c.rrect(static_cast<float>(x), static_cast<float>(uy), static_cast<float>(end - x), static_cast<float>(th), 0.0f, solid(lit_col == kLime ? kGoldLine : lit_col));
    }
    return end;
}

// the bevelled orange triangle of an entry that opens a page or does something at once, its tip on `right`
int tri_w(const Style &s) { return std::max(7, s.px(10)); }
void tri(Canvas &c, const Style &s, int right, int cy) {
    const float w = static_cast<float>(tri_w(s)), h = std::max(9.0f, 13.0f * s.k), R = static_cast<float>(right), C = static_cast<float>(cy) + 0.5f;
    c.poly({{R - w + 1.0f, C - h * 0.5f + 1.5f}, {R + 2.5f, C + 1.5f}, {R - w + 1.0f, C + h * 0.5f + 1.5f}}, solid(rgba(0, 0, 0, 150)));
    c.poly({{R - w - 1.3f, C - h * 0.5f - 1.8f}, {R + 1.9f, C}, {R - w - 1.3f, C + h * 0.5f + 1.8f}}, solid(kOrangeEdge));
    c.poly({{R - w, C - h * 0.5f}, {R, C}, {R - w, C + h * 0.5f}}, grad3(kOrangeHi, kOrange, kOrangeLo, false, 0.45f));
    c.segment(R - w + 0.6f, C - h * 0.5f + 0.9f, R - 1.2f, C - 0.4f, 1.0f, rgba(0xF8, 0xC8, 0xA0, 210));
}
// a small filled arrow (the "< value >" option's ends)
void arrow(Canvas &c, float cx, float cy, float hw, float hh, bool right, std::uint32_t col) {
    const float tip = right ? cx + hw : cx - hw, back = right ? cx - hw : cx + hw;
    c.poly({{back + 1.0f, cy - hh + 1.0f}, {tip + 1.0f, cy + 1.0f}, {back + 1.0f, cy + hh + 1.0f}}, solid(rgba(0, 0, 0, 160)));
    c.poly({{back, cy - hh}, {tip, cy}, {back, cy + hh}}, solid(col));
}

// a parallelogram leaning right, x..x+w at its bottom-left / top-right
std::vector<Pt> slant(float x, float y, float w, float h, float sk) { return {{x + sk, y}, {x + w, y}, {x + w - sk, y + h}, {x, y + h}}; }
// a slanted gauge on its dark slab: `frac` of it filled with `fill` (a left-to-right gradient over the whole gauge)
void sbar(Canvas &c, const Style &s, int x, int y, int w, int h, float frac, Fill fill) {
    const float X = static_cast<float>(x), Y = static_cast<float>(y), W = static_cast<float>(w), H = static_cast<float>(h), sk = H * 0.7f;
    const float d = static_cast<float>(std::max(1, s.px(2)));
    c.poly(slant(X + d, Y + d, W, H, sk), solid(with_alpha(kSlab, 235)));
    c.poly(slant(X - 1.0f, Y - 1.0f, W + 2.0f, H + 2.0f, sk), solid(rgba(0, 0, 0, 200)));
    c.poly(slant(X, Y, W, H, sk), solid(rgba(0x03, 0x14, 0x14, 255)));
    frac = clamp01(frac);
    if (frac <= 0.0f) return;
    const float fw = std::max(sk * 1.8f, W * frac);
    fill.horizontal = true;
    c.poly(slant(X, Y, fw, H, sk), fill, X, Y, X + W, Y + H);
    c.poly(slant(X + 1.0f, Y, fw - 1.0f, std::max(1.0f, H * 0.35f), sk * 0.35f), solid(rgba(255, 255, 255, 70)));
}
Fill fury_fill() { return grad3(kFury0, kFury1, kFury2, true); }
Fill mp_fill() { return grad3(kMp0, kMp1, kMp2, true); }

// ON / OFF: the word, then a short Fury-green slanted bar when on (an empty slab when off)
int toggle_bar_w(const Style &s) { return s.px(44); }
int toggle_w(const Style &s) { return measure(*s.small, "OFF") + s.px(8) + toggle_bar_w(s); }
void toggle(Canvas &c, const Style &s, int right, int cy, bool on) {
    const int bw = toggle_bar_w(s), bh = std::max(6, s.px(10));
    sbar(c, s, right - bw, cy - bh / 2, bw, bh, on ? 1.0f : 0.0f, fury_fill());
    const std::string t = on ? "ON" : "OFF";
    stext(c, s, *s.small, right - bw - s.px(8) - measure(*s.small, t), base_for(*s.small, cy), t, on ? kText : kDim);
}

// a "< value >" option on a dark slanted slab
int option_w(const Style &s, const std::string &t, bool arrows) {
    return measure(*s.body, t) + 2 * s.px(14) + (arrows ? 2 * (s.px(6) + s.px(8)) : 0);
}
void option(Canvas &c, const Style &s, int right, int cy, const std::string &t, bool lit, bool arrows) {
    const int w = option_w(s, t, arrows), h = cap_h(*s.body) + 2 * s.px(7), x = right - w, y = cy - h / 2;
    const float sk = static_cast<float>(h) * 0.3f;
    const float X = static_cast<float>(x), Y = static_cast<float>(y), W = static_cast<float>(w), H = static_cast<float>(h);
    c.poly(slant(X + 2.0f, Y + 2.0f, W, H, sk), solid(with_alpha(kSlab, 200)));
    c.poly(slant(X, Y, W, H, sk), grad(rgba(0x0A, 0x2E, 0x2E, 230), rgba(0x02, 0x10, 0x10, 230)));
    c.segment(X + sk + 1.0f, Y + 0.5f, X + W - 1.0f, Y + 0.5f, 1.0f, with_alpha(kSilverMid, lit ? 150 : 80));
    int tx = x + s.px(14);
    if (arrows) {
        const std::uint32_t col = lit ? kLime : kSilverMid;
        const float hw = std::max(2.5f, 3.5f * s.k), hh = std::max(4.0f, 5.5f * s.k);
        arrow(c, static_cast<float>(x + s.px(14)) + hw, static_cast<float>(cy), hw, hh, false, col);
        arrow(c, static_cast<float>(x + w - s.px(14)) - hw, static_cast<float>(cy), hw, hh, true, col);
        tx += s.px(6) + s.px(8);
    }
    stext(c, s, *s.body, tx, base_for(*s.body, cy), t, kText);
}

// small bevelled plates: silver (DISC 1, key caps), orange (NOW), cyan (NEXT), red (a boss)
enum class Plate { silver, orange, cyan, red };
int plate_h(const Style &s) { return cap_h(*s.small) + 2 * s.px(5); }
int plate_w(const Style &s, const std::string &t, int track = 1) { return measure(*s.small, t, track) + 2 * s.px(7); }
int plate(Canvas &c, const Style &s, int x, int cy, const std::string &t, Plate kind, int track = 1) {
    const int w = plate_w(s, t, track), h = plate_h(s), y = cy - h / 2;
    const float r = std::max(1.5f, 2.0f * s.k), X = static_cast<float>(x), Y = static_cast<float>(y), W = static_cast<float>(w), H = static_cast<float>(h);
    Fill f = grad3(kBladeHi, kSilverMid, kSilverLo);
    std::uint32_t edge = kOutline, ink = kInk;
    bool light_text = false;
    switch (kind) {
    case Plate::silver: break;
    case Plate::orange: f = grad3(kOrangeHi, kOrange, kOrangeLo); edge = kOrangeEdge; light_text = true; break;
    case Plate::cyan: f = grad(kCyan0, kCyan1); edge = rgba(0x03, 0x30, 0x34, 255); light_text = true; break;
    case Plate::red: f = grad3(rgba(0xF0, 0x7A, 0x62, 255), rgba(0xC8, 0x3C, 0x2C, 255), rgba(0x86, 0x20, 0x16, 255)); edge = rgba(0x3A, 0x0C, 0x08, 255); light_text = true; break;
    }
    c.rrect(X + 1.0f, Y + 1.5f, W, H, r, solid(rgba(0, 0, 0, 120)));
    c.rrect(X, Y, W, H, r, solid(edge));
    c.rrect(X + 1.0f, Y + 1.0f, W - 2.0f, H - 2.0f, std::max(0.0f, r - 1.0f), f);
    c.hline(x + 2, y + 1, w - 4, 1, kWhite, light_text ? 0.45f : 0.8f, light_text ? 0.2f : 0.5f);
    const int base = base_for(*s.small, cy);
    if (light_text) stext(c, s, *s.small, x + s.px(7), base, t, kWhite, track);
    else c.text(*s.small, x + s.px(7), base, t, ink, track);
    return w;
}

// a section title in tracked silver capitals with a fading silver line after it
void section(Canvas &c, const Style &s, int x, int right, int cy, const std::string &name) {
    const int end = stext(c, s, *s.small, x, base_for(*s.small, cy), name, kSilverMid, std::max(1, s.px(2)));
    c.hline(end + s.px(10), cy, right - end - s.px(10), 1, kSilverMid, 0.5f, 0.0f);
}

// a thin silver scroll bar for a list of `total` lines showing `shown` from `top`
int scroll_w(const Style &s) { return std::max(3, s.px(5)); }
void scrollbar(Canvas &c, const Style &s, int x, int y, int h, int top, int shown, int total) {
    if (total <= shown || total <= 0) return;
    const float w = static_cast<float>(scroll_w(s));
    c.rrect(static_cast<float>(x), static_cast<float>(y), w, static_cast<float>(h), 1.0f, solid(with_alpha(kSlab, 230)));
    const float th = std::max(static_cast<float>(s.px(24)), static_cast<float>(h) * static_cast<float>(shown) / static_cast<float>(total));
    const float ty = static_cast<float>(y) + (static_cast<float>(h) - th) * static_cast<float>(top) / static_cast<float>(total - shown);
    c.rrect(static_cast<float>(x), ty, w, th, 1.0f, grad3(kBladeHi, kSilverMid, kSilverLo, true));
}

// "27,006 FOL" -> "27,006"; empty when the text holds no number ("Load a save first")
std::string fol_number(const std::string &t) {
    const std::size_t i = t.find_first_of("0123456789");
    if (i == std::string::npos) return {};
    std::size_t j = i;
    while (j < t.size() && ((t[j] >= '0' && t[j] <= '9') || t[j] == ',')) ++j;
    std::string n = t.substr(i, j - i);
    while (!n.empty() && n.back() == ',') n.pop_back();
    return n;
}

// The framed status bar under a page: the controller and key hints (silver key plates, then what they do) on the left; on the
// right the party's money (coins, the number, FOL) when the window gave it, else a dim note.
struct Hint {
    const char *key, *what;
};
int hints_w(const Style &s, const std::vector<Hint> &hs) {
    int w = 0;
    for (const Hint &h : hs) w += plate_w(s, h.key, 0) + s.px(7) + measure(*s.small, h.what) + s.px(20);
    return hs.empty() ? 0 : w - s.px(20);
}
int status_h(const Style &s) { return 2 * s.bev + 2 * s.px(9) + std::max(plate_h(s), cap_h(*s.body) + s.px(4)); }
int fol_w(const Style &s, const std::string &num) {
    return num.empty() ? 0 : s.icons.size + s.px(8) + measure(*s.body, num) + s.px(6) + measure(*s.small, "FOL");
}
int status_need(const Style &s, const std::vector<Hint> &hs, const std::string &fol_text) {
    const std::string num = fol_number(fol_text);
    const int right = num.empty() ? (fol_text.empty() ? 0 : measure(*s.small, fol_text)) : fol_w(s, num);
    return 2 * s.bev + 2 * s.px(16) + hints_w(s, hs) + (right ? s.px(30) + right : 0);
}
void status_bar(Canvas &c, const Style &s, int x, int y, int w, const std::vector<Hint> &hs, const std::string &fol_text, const std::string &note = {}) {
    const int h = status_h(s), cy = y + h / 2;
    frame(c, s, x, y, w, h, true);
    int hx = x + s.bev + s.px(16);
    for (const Hint &hi : hs) {
        hx += plate(c, s, hx, cy, hi.key, Plate::silver, 0) + s.px(7);
        hx = stext(c, s, *s.small, hx, base_for(*s.small, cy), hi.what, kMuted) + s.px(20);
    }
    const int right = x + w - s.bev - s.px(16);
    const std::string num = fol_number(fol_text);
    if (!num.empty()) {
        int fx = right - measure(*s.small, "FOL");
        stext(c, s, *s.small, fx, base_for(*s.small, cy), "FOL", kSilverMid, 1);
        fx -= s.px(6) + measure(*s.body, num);
        stext(c, s, *s.body, fx, base_for(*s.body, cy), num, kText);
        sicon(c, s, fx - s.px(8) - s.icons.size, cy - s.icons.size / 2, Icon::coins, kGoldLine);
        return;
    }
    const std::string &t = fol_text.empty() ? note : fol_text;
    if (t.empty()) return;
    const std::string e = ellipsize(*s.small, t, right - hx - s.px(10));
    stext(c, s, *s.small, right - measure(*s.small, e), base_for(*s.small, cy), e, kDim);
}

// a slim framed strip with a message (the last cheat's or key change's) in yellow-lime
int note_h(const Style &s) { return 2 * s.bev + s.body->line_h + s.px(10); }
void note_strip(Canvas &c, const Style &s, int x, int y, int w, const std::string &t) {
    if (t.empty()) return;
    const int h = note_h(s), cy = y + h / 2;
    frame(c, s, x, y, w, h, false);
    const int ix = x + s.bev + s.px(14);
    sicon(c, s, ix, cy - s.icons.size / 2, Icon::checked, kLime);
    const int tx = ix + s.icons.size + s.px(10);
    stext(c, s, *s.body, tx, base_for(*s.body, cy), ellipsize(*s.body, t, x + w - s.bev - s.px(14) - tx), kLime);
}

// "Main Story (19/85)  Now: Arias" -> done 19, total 85, rest "Now: Arias"; "Side Quests  (3/40 done)" -> 3, 40, ""
bool parse_progress(const std::string &h, int &done, int &total, std::string &rest) {
    for (std::size_t i = 0; i < h.size(); ++i) {
        if (h[i] != '(') continue;
        int d = 0, t = 0, used = 0;
        if (std::sscanf(h.c_str() + i, "(%d/%d%n", &d, &t, &used) == 2 && used > 0) {
            done = d;
            total = t;
            std::size_t close = h.find(')', i);
            rest = close == std::string::npos ? std::string() : h.substr(close + 1);
            while (!rest.empty() && rest.front() == ' ') rest.erase(rest.begin());
            if (rest.size() >= 2 && rest.front() == '(' && rest.back() == ')') rest = rest.substr(1, rest.size() - 2);
            return true;
        }
    }
    return false;
}

// "18. [D1] Kirlsa Caverns" -> "18. Kirlsa Caverns" and "D1"
std::string strip_disc(const std::string &t, std::string &disc) {
    const std::size_t i = t.find("[D");
    if (i == std::string::npos) return t;
    const std::size_t j = t.find(']', i);
    if (j == std::string::npos || j - i > 4) return t;
    disc = t.substr(i + 1, j - i - 1);
    std::size_t end = j + 1;
    while (end < t.size() && t[end] == ' ') ++end;
    return t.substr(0, i) + t.substr(end);
}

const std::string kTagline = "Star Ocean  Till the End of Time";

}  // namespace

int Menu::count() const {
    if (page_ == Page::keys) return key_rows_ + 2;
    if (page_ == Page::cheats) return kCheatEntries;
    if (page_ == Page::quests) return quest_rows_ + 1;
    return kEntries;
}

void Menu::fit() {
    const int total = page_ == Page::quests ? quest_rows_ : key_rows_;
    const int cap = page_ == Page::quests ? quest_cap_ : kVisibleRows;
    const int shown = std::min(total, cap);
    if (selected_ < total) {
        if (selected_ < top_) top_ = selected_;
        if (selected_ >= top_ + shown) top_ = selected_ - shown + 1;
    }
    top_ = std::clamp(top_, 0, std::max(0, total - shown));
}

void Menu::set_quest_rows(int count, int focus_row) {
    quest_rows_ = std::max(0, count);
    if (focus_row >= 0) {
        selected_ = std::clamp(focus_row, 0, quest_rows_);
        const int shown = std::min(quest_rows_, quest_cap_);
        top_ = std::clamp(selected_ - shown / 3, 0, std::max(0, quest_rows_ - shown));
    } else {
        selected_ = std::clamp(selected_, 0, quest_rows_);
        fit();
    }
}

bool Menu::scroll_detail(int lines) {
    if (page_ != Page::quests) return false;
    const int was = detail_scroll_;
    detail_scroll_ = std::clamp(detail_scroll_ + lines, 0, detail_max_);
    return detail_scroll_ != was;
}

bool Menu::back() {
    if (page_ == Page::main) return false;
    page_ = Page::main;
    selected_ = main_selected_;
    capturing_ = false;
    defaults_armed_ = false;
    return true;
}

void Menu::open() {
    open_ = true;
    quit_armed_ = false;
    page_ = Page::main;
    capturing_ = false;
    defaults_armed_ = false;
    top_ = 0;
    selected_ = 0;  // always starts on Resume, so a second press of the key that opened it gives the game back
}

void Menu::open_cheats() {
    open();
    for (int i = 0; i < kEntries; ++i)
        if (kCommands[i] == Command::cheats) main_selected_ = i;
    page_ = Page::cheats;
}

void Menu::open_quests(int focus_row) {
    open();
    for (int i = 0; i < kEntries; ++i)
        if (kCommands[i] == Command::quests) main_selected_ = i;
    page_ = Page::quests;
    selected_ = std::max(0, focus_row);
    top_ = 0;
}

void Menu::move(int delta) {
    quit_armed_ = false;
    defaults_armed_ = false;
    const int n = count();
    if (n <= 0) return;
    selected_ = (selected_ + delta % n + n) % n;
    if (page_ == Page::keys || page_ == Page::quests) fit();
}

Command Menu::choose() {
    if (page_ == Page::keys) {
        if (selected_ < key_rows_) {
            capturing_ = true;
            return Command::key_edit;
        }
        if (selected_ == key_rows_) {
            if (!defaults_armed_) {
                defaults_armed_ = true;  // asks once
                return Command::none;
            }
            defaults_armed_ = false;
            return Command::key_defaults;
        }
        back();
        return Command::none;
    }
    if (page_ == Page::cheats) {
        if (selected_ == kCheatEntries - 1) {
            back();
            return Command::none;
        }
        return kCheatCommands[selected_];
    }
    if (page_ == Page::quests) {
        if (selected_ >= quest_rows_) {
            back();
            return Command::none;
        }
        return Command::quest_toggle;
    }
    const Command c = kCommands[selected_];
    if (c == Command::cheats) {
        main_selected_ = selected_;
        page_ = Page::cheats;
        selected_ = 0;
        return c;
    }
    if (c == Command::quests) {
        main_selected_ = selected_;
        page_ = Page::quests;
        selected_ = 0;
        top_ = 0;
        return c;
    }
    if (c == Command::change_keys) {
        main_selected_ = selected_;
        page_ = Page::keys;
        selected_ = 0;
        top_ = 0;
        capturing_ = false;
        defaults_armed_ = false;
        return c;
    }
    if (c != Command::quit) return c;
    if (quit_armed_) return c;
    quit_armed_ = true;  // asks once
    return Command::none;
}

Command Menu::side() const {
    if (page_ == Page::keys) return Command::none;
    if (page_ == Page::quests) return Command::quest_tab;
    if (page_ == Page::cheats) {
        const Command c = kCheatCommands[selected_];
        return cheat_toggle(c) ? c : Command::none;
    }
    const Command c = kCommands[selected_];
    return c == Command::look || c == Command::scale || c == Command::sharp_2d || c == Command::fullscreen ? c : Command::none;
}

bool Menu::select_at(int x, int y) {
    // the boxes of the last drawing, if it showed this page; a key being captured keeps its line
    if (hits_page_ != page_ || (page_ == Page::keys && capturing_)) return false;
    for (const Hit &h : hits_) {
        if (x < h.x || x >= h.x + h.w || y < h.y || y >= h.y + h.h) continue;
        const int now = h.scrolled ? top_ + h.index : h.index;
        if (now < 0 || now >= count()) return false;
        if (now != selected_) {
            quit_armed_ = false;
            defaults_armed_ = false;
        }
        selected_ = now;
        return true;
    }
    return false;
}


// ---------------------------------------------------------------------------------------------------------------------------------------
// The main page.

namespace {
enum class Value { none, option, toggle, text };
struct MainRow {
    std::string label, value, note, key;
    Value kind = Value::none;
    bool on = false, danger = false, arrows = true;
};
MainRow main_row(int i, const Values &v, bool quit_armed) {
    MainRow r;
    r.key = kKeys[i];
    switch (kCommands[i]) {
    case Command::resume: r.label = "Resume"; break;
    case Command::save: r.label = "Quick save"; break;
    case Command::load: r.label = "Quick load"; break;
    case Command::cheats: r.label = "Cheats"; break;
    case Command::quests: r.label = "Quests & Story Guide"; break;
    case Command::disc: {
        // "Change disc (no second disc: --disc2)": the reason goes to the right, dim
        const std::size_t p = v.disc.find(" (");
        r.label = p == std::string::npos ? v.disc : v.disc.substr(0, p);
        if (p != std::string::npos) {
            r.value = v.disc.substr(p + 2);
            if (!r.value.empty() && r.value.back() == ')') r.value.pop_back();
            r.kind = Value::text;
        }
        break;
    }
    case Command::look:
        r.label = "Picture look";
        r.value = v.look;
        r.kind = Value::option;
        break;
    case Command::scale:
        r.label = "Resolution";
        r.value = v.scale_next == 1 ? "1x  640x448" : v.scale_next == 2 ? "2x  1280x896" : v.scale_next == 3 ? "3x  1920x1344" : "4x  2560x1792";
        r.kind = Value::option;
        if (v.scale_locked) {
            r.value += "  (PS2_SCALE)";
            r.arrows = false;
        } else if (v.scale_next != v.scale_now) {
            r.note = "next start";
        }
        break;
    case Command::sharp_2d: {
        static const char *const kNames[] = {"Soft", "Sharp", "Sharpest"};
        const auto name = [](int n) { return kNames[n >= 0 && n <= 2 ? n : 1]; };
        r.label = "Text and menus";
        r.kind = Value::option;
        if (v.sharp_locked) {
            r.value = std::string(name(v.sharp_now)) + "  (PS2_SHARP_2D)";
            r.arrows = false;
        } else {
            r.value = name(v.sharp_next);
            if (v.sharp_next != v.sharp_now) r.note = "next start";
        }
        break;
    }
    case Command::fullscreen:
        r.label = "Full screen";
        r.kind = Value::toggle;
        r.on = v.fullscreen;
        break;
    case Command::keys: r.label = "Show keys"; break;
    case Command::change_keys: r.label = "Change keys"; break;
    case Command::quit:
        r.danger = true;
        r.label = quit_armed ? "Really quit?" : "Quit the game";
        if (quit_armed) {
            r.value = "Enter / Cross again";
            r.kind = Value::text;
        }
        break;
    default: break;
    }
    return r;
}
int value_w(const Style &s, const MainRow &r) {
    int w = 0;
    switch (r.kind) {
    case Value::option: w = option_w(s, r.value, r.arrows); break;
    case Value::toggle: w = toggle_w(s); break;
    case Value::text: w = measure(*s.small, r.value); break;
    case Value::none: break;
    }
    if (!r.note.empty()) w += measure(*s.small, r.note) + s.px(10);
    return w;
}
}  // namespace

void Menu::draw(int window_width, int window_height, const Values &values, Picture &out) {
    hits_.clear();
    hits_page_ = page_;
    if (page_ == Page::keys) {
        draw_keys(window_width, window_height, values, out);
        return;
    }
    if (page_ == Page::cheats) {
        draw_cheats(window_width, window_height, values, out);
        return;
    }
    if (page_ == Page::quests) {
        draw_quests(window_width, window_height, values, out);
        return;
    }
    const Style s = style_for(window_height);
    static const std::string kTitleText = "Quick Menu";
    static const std::vector<Hint> kHints = {{"Enter / Cross", "OK"}, {"Left / Right", "change"}, {"F1 / Esc / Circle", "back"}};
    MainRow rows[kEntries];
    int key_col = 0;
    for (int i = 0; i < kEntries; ++i) {
        rows[i] = main_row(i, values, quit_armed_);
        if (!rows[i].key.empty()) key_col = std::max(key_col, measure(*s.small, rows[i].key));
    }
    const int lead = s.bev + s.px(10) + cursor_w(s) + s.icons.size + s.px(10);  // the line's left edge to its label
    const int tri_col = tri_w(s) + s.px(14);
    const int key_gap = s.px(14);
    int need = std::max(header_need(s, kTitleText, kTagline), status_need(s, kHints, values.fol_text));
    for (const MainRow &r : rows) {
        const int vw = value_w(s, r);
        need = std::max(need, lead + measure(*s.body, r.label) + s.px(28) + vw + (vw ? key_gap : 0) + key_col + key_gap + tri_col + s.px(14) + s.bev);
    }
    const int w = std::min(std::max(need, s.px(620)), window_width - 8);
    const int hh = header_h(s);
    const int rows_top = hh + s.px(4);
    const int card_h = rows_top + kEntries * s.row_h + s.px(12) + s.bev;
    const int sh = status_h(s);
    const int h = card_h + s.gap + sh;
    const int wx = std::max(0, (window_width - w) / 2), wy = place_y(s, window_height, h);
    int ox = 0, oy = 0;
    begin(out, s, window_width, window_height, wx, wy, w, h, ox, oy);
    Canvas c{out};
    frame(c, s, ox, oy, w, card_h);
    header(c, s, ox, oy, w, kTitleText, kTagline);
    const int rr = ox + w - s.bev - s.px(14);  // the triangles' tips
    const int key_right = rr - tri_col;
    const int value_right = key_right - (key_col ? key_col + key_gap : 0);
    for (int i = 0; i < kEntries; ++i) {
        const MainRow &r = rows[i];
        const bool lit = i == selected_;
        const int ry = oy + rows_top + i * s.row_h, cy = ry + s.row_h / 2;
        hits_.push_back({out.x + ox + s.bev, out.y + ry, w - 2 * s.bev, s.row_h, i, false});
        const int hx = ox + s.bev + s.px(10);
        if (lit) hand(c, s, hx, cy);
        const int ix = hx + cursor_w(s);
        sicon(c, s, ix, cy - s.icons.size / 2, kEntryIcons[i], r.danger ? kDanger : (lit ? kLime : kSilverMid));
        const int tx = ix + s.icons.size + s.px(10);
        const Command cmd = kCommands[i];
        if (cmd == Command::cheats || cmd == Command::quests || cmd == Command::change_keys) tri(c, s, rr, cy);
        if (!r.key.empty())
            stext(c, s, *s.small, key_right - measure(*s.small, r.key), base_for(*s.small, cy), r.key, lit ? kMuted : with_alpha(kDim, 210));
        int vx = value_right;
        switch (r.kind) {
        case Value::option:
            option(c, s, value_right, cy, r.value, lit, r.arrows);
            vx = value_right - option_w(s, r.value, r.arrows);
            break;
        case Value::toggle:
            toggle(c, s, value_right, cy, r.on);
            vx = value_right - toggle_w(s);
            break;
        case Value::text: {
            vx = value_right - measure(*s.small, r.value);
            stext(c, s, *s.small, vx, base_for(*s.small, cy), r.value, r.danger ? kDangerHi : kDim);
            break;
        }
        case Value::none: break;
        }
        if (!r.note.empty()) {
            vx -= s.px(10) + measure(*s.small, r.note);
            stext(c, s, *s.small, vx, base_for(*s.small, cy), r.note, kOrangeHi);
        }
        const int label_right = r.kind == Value::none && r.note.empty() ? (r.key.empty() ? key_right : key_right - key_col - key_gap) : vx - s.px(14);
        label(c, s, *s.body, tx, cy, ellipsize(*s.body, r.label, label_right - tx), lit, r.danger ? kDanger : kText, r.danger ? kDangerHi : kLime);
    }
    status_bar(c, s, ox, oy + card_h + s.gap, w, kHints, values.fol_text);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The cheats page: two framed columns (money, party, items and trophies; battle, game hacks and Back), or one on a narrow window.

void Menu::draw_cheats(int window_width, int window_height, const Values &values, Picture &out) {
    const Style s = style_for(window_height);
    static const std::string kTitleText = "Cheats";
    static const std::vector<Hint> kHints = {{"Enter / Cross", "apply"}, {"Left / Right", "switch"}, {"Esc / Circle", "back"}};
    static const char *const kLabels[kCheatEntries] = {
        "Add +100,000 FOL",           "Add +1,000,000 FOL",          "Max FOL (99,999,999)",       "Lock FOL at max",
        "Refill party HP & MP",       "Max HP 99,999 / MP 9,999",    "Add +100,000 EXP (all party)", "Level 255 (after next battle)",
        "Max Skill Points (9,999 SP)", "Max CP (15)",                "Boost owned items (max 20)", "Give one of every item",
        "Unlock all battle trophies", "Infinite HP & MP",            "Infinite Fury (100%)",       "Fury stays at 99% (no guard)", "Max Bonus Gauge (always)",
        "Bonus Gauge each battle",    "Save anywhere",               "Enemies start with 1 HP",    "Shop items cost 1 FOL",
        "Full EXP for every member",  "Infinite items in battle",    "Back"};
    const auto is_on = [&](Command cmd) {
        switch (cmd) {
        case Command::cheat_fol_lock: return values.fol_lock;
        case Command::cheat_inf_hp_mp: return values.inf_hp_mp;
        case Command::cheat_inf_fury: return values.inf_fury;
        case Command::cheat_fury_99: return values.fury_99;
        case Command::cheat_max_bonus_gauge: return values.max_bonus_gauge;
        case Command::cheat_bonus_on_battle: return values.bonus_on_battle;
        case Command::cheat_code_0: return values.code_cheats[0];
        case Command::cheat_code_1: return values.code_cheats[1];
        case Command::cheat_code_2: return values.code_cheats[2];
        case Command::cheat_code_3: return values.code_cheats[3];
        case Command::cheat_code_4: return values.code_cheats[4];
        default: return false;
        }
    };
    const int lead = s.bev + s.px(10) + cursor_w(s) + s.icons.size + s.px(10);
    const int trail = std::max(toggle_w(s), tri_w(s)) + s.px(14) + s.bev;
    int label_need = 0;
    for (const char *l : kLabels) label_need = std::max(label_need, measure(*s.body, l));
    const int col_need = std::max(lead + label_need + s.px(24) + trail, s.px(380));
    const int top_need = std::max(header_need(s, kTitleText, kTagline), status_need(s, kHints, values.fol_text));
    const bool two = window_width >= kTwoColumnsFrom && std::max(2 * col_need + s.gap, top_need) <= window_width - 8;
    const int w = std::min(two ? std::max(2 * col_need + s.gap, top_need) : std::max(col_need, top_need), window_width - 8);
    const int col_w = two ? (w - s.gap) / 2 : w;
    const int hh = header_h(s), sh = status_h(s), nh = note_h(s);
    // the lines get tighter on short windows until the page fits
    int row_h = s.row_h - s.px(2), sec_h = s.small->line_h + s.px(12);
    const auto col_h = [&](int s0, int s1, bool back) {
        int y = 0;
        for (int sec = s0; sec < s1; ++sec) y += sec_h + section_rows(sec) * row_h;
        if (back) y += sec_h / 2 + row_h;
        return y;
    };
    const int list_pad = s.px(4), list_end = s.px(10) + s.bev;
    int cards_h = 0, total = 0;
    const auto measure_page = [&] {
        if (two) {
            cards_h = s.bev + list_pad + std::max(col_h(0, 3, false), col_h(3, kCheatSections, true)) + list_end;
            total = hh + s.bev + s.gap + cards_h + s.gap + nh + s.gap + sh;
        } else {
            cards_h = hh + list_pad + col_h(0, kCheatSections, true) + list_end;
            total = cards_h + s.gap + nh + s.gap + sh;
        }
    };
    measure_page();
    while (total > window_height - 4 - s.px(9) && row_h > std::max(s.body->line_h, s.icons.size)) {
        --row_h;
        if (sec_h > s.small->line_h + 2) --sec_h;
        measure_page();
    }
    const int wx = std::max(0, (window_width - w) / 2), wy = place_y(s, window_height, total);
    int ox = 0, oy = 0;
    begin(out, s, window_width, window_height, wx, wy, w, total, ox, oy);
    Canvas c{out};

    const auto row = [&](int i, int x, int cw, int ry) {
        const bool lit = i == selected_;
        const int cy = ry + row_h / 2;
        hits_.push_back({out.x + x + s.bev, out.y + ry, cw - 2 * s.bev, row_h, i, false});
        const int hx = x + s.bev + s.px(10);
        if (lit) hand(c, s, hx, cy);
        const Command cmd = kCheatCommands[i];
        const bool tog = cheat_toggle(cmd), on = tog && is_on(cmd);
        const int ix = hx + cursor_w(s);
        sicon(c, s, ix, cy - s.icons.size / 2, kCheatIcons[i], lit ? kLime : (on ? kFury2 : kSilverMid));
        const int tx = ix + s.icons.size + s.px(10), rr = x + cw - s.bev - s.px(14);
        int label_right = rr;
        if (tog) {
            toggle(c, s, rr, cy, on);
            label_right = rr - toggle_w(s) - s.px(14);
        } else if (cmd != Command::none) {
            tri(c, s, rr, cy);
            label_right = rr - tri_w(s) - s.px(14);
        }
        label(c, s, *s.body, tx, cy, ellipsize(*s.body, kLabels[i], label_right - tx), lit, kText);
    };
    const auto column = [&](int x, int cw, int y, int s0, int s1, bool back) {
        for (int sec = s0; sec < s1; ++sec) {
            section(c, s, x + s.bev + s.px(14), x + cw - s.bev - s.px(14), y + sec_h / 2 + s.px(2), kSectionNames[sec]);
            y += sec_h;
            for (int i = kSectionStart[sec]; i < kSectionStart[sec] + section_rows(sec); ++i) {
                row(i, x, cw, y);
                y += row_h;
            }
        }
        if (back) {
            y += sec_h / 2;
            c.hline(x + s.bev + s.px(14), y - sec_h / 4, cw - 2 * s.bev - 2 * s.px(14), 1, kSilverMid, 0.25f, 0.25f);
            row(kCheatEntries - 1, x, cw, y);
        }
    };
    int y = oy;
    if (two) {
        frame(c, s, ox, y, w, hh + s.bev);
        header(c, s, ox, y, w, kTitleText, kTagline);
        y += hh + s.bev + s.gap;
        const int x2 = ox + col_w + s.gap, w2 = w - col_w - s.gap;
        frame(c, s, ox, y, col_w, cards_h);
        frame(c, s, x2, y, w2, cards_h);
        column(ox, col_w, y + s.bev + list_pad, 0, 3, false);
        column(x2, w2, y + s.bev + list_pad, 3, kCheatSections, true);
    } else {
        frame(c, s, ox, y, w, cards_h);
        header(c, s, ox, y, w, kTitleText, kTagline);
        column(ox, w, y + hh + list_pad, 0, kCheatSections, true);
    }
    y += cards_h + s.gap;
    note_strip(c, s, ox, y, w, values.cheat_note);
    y += nh + s.gap;
    status_bar(c, s, ox, y, w, kHints, values.fol_text);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The keys page.

void Menu::draw_keys(int window_width, int window_height, const Values &values, Picture &out) {
    const Style s = style_for(window_height);
    static const std::string kTitleText = "Change Keys", kFixed = "Not usable: F1 F2 F5 F8 F9 F11 (the program's)",
                             kCapture = "Press a key or mouse button...";
    static const std::vector<Hint> kHints = {{"Enter / click", "change a key"}, {"Esc / Circle", "back"}};
    key_rows_ = static_cast<int>(values.key_rows.size());
    fit();
    const int n = key_rows_, shown = std::min(n, kVisibleRows);
    int label_w = 0;
    for (const Values::KeyRow &r : values.key_rows) label_w = std::max(label_w, measure(*s.body, r.label));
    const int lead = s.bev + s.px(10) + cursor_w(s);
    const int w = std::min(std::max({s.px(720), header_need(s, kTitleText, kTagline), status_need(s, kHints, std::string()) + s.px(260),
                                     lead + label_w + s.px(320)}),
                           window_width - 8);
    const int hh = header_h(s);
    const int rows_top = hh + s.px(4);
    const int foot_top = rows_top + shown * s.row_h + s.px(12);
    const int card_h = foot_top + 2 * s.row_h + s.px(10) + s.bev;
    const int nh = note_h(s), sh = status_h(s);
    const int h = card_h + s.gap + nh + s.gap + sh;
    const int wx = std::max(0, (window_width - w) / 2), wy = place_y(s, window_height, h);
    int ox = 0, oy = 0;
    begin(out, s, window_width, window_height, wx, wy, w, h, ox, oy);
    Canvas c{out};
    frame(c, s, ox, oy, w, card_h);
    header(c, s, ox, oy, w, kTitleText,
           n > shown ? std::to_string(top_ + 1) + "-" + std::to_string(top_ + shown) + " of " + std::to_string(n) : kTagline);
    const bool scrolling = n > shown;
    const int sb_room = scrolling ? scroll_w(s) + s.px(10) : 0;
    const int right = ox + w - s.bev - s.px(14) - sb_room;
    const int hx = ox + s.bev + s.px(10);
    const int label_x = hx + cursor_w(s) + s.px(4);
    const int keys_x = label_x + label_w + s.px(28);
    for (int r = 0; r < shown; ++r) {
        const int index = top_ + r;
        const Values::KeyRow &row = values.key_rows[static_cast<std::size_t>(index)];
        const bool lit = index == selected_;
        const int ry = oy + rows_top + r * s.row_h, cy = ry + s.row_h / 2;
        hits_.push_back({out.x + ox + s.bev, out.y + ry, w - 2 * s.bev - sb_room, s.row_h, r, true});
        if (lit) hand(c, s, hx, cy);
        if (lit && capturing_) {
            label(c, s, *s.body, label_x, cy, kCapture, true, kText);
            const std::string esc = "Esc: cancel";
            plate(c, s, right - plate_w(s, esc, 0), cy, esc, Plate::orange, 0);
            continue;
        }
        label(c, s, *s.body, label_x, cy, ellipsize(*s.body, row.label, keys_x - label_x - s.px(12)), lit, kText);
        // the keys, right-aligned silver plates; what does not fit becomes "+N"
        std::vector<std::string> keys;
        for (std::size_t p = 0; p <= row.keys.size();) {
            const std::size_t q = row.keys.find(", ", p);
            keys.push_back(row.keys.substr(p, q == std::string::npos ? std::string::npos : q - p));
            if (q == std::string::npos) break;
            p = q + 2;
        }
        const int room = right - keys_x, cg = s.px(6);
        int used = 0, fit_n = 0;
        for (std::size_t k = 0; k < keys.size(); ++k) {
            const int more = static_cast<int>(keys.size() - k - 1);
            const int extra = more > 0 ? plate_w(s, "+" + std::to_string(more), 0) + cg : 0;
            const int cw = plate_w(s, keys[k], 0) + (k ? cg : 0);
            if (used + cw + extra > room && k > 0) break;
            used += cw;
            ++fit_n;
        }
        int x = right;
        const int rest = static_cast<int>(keys.size()) - fit_n;
        if (rest > 0) {
            const std::string more = "+" + std::to_string(rest);
            x -= plate_w(s, more, 0);
            plate(c, s, x, cy, more, Plate::cyan, 0);
            x -= cg;
        }
        for (int k = fit_n - 1; k >= 0; --k) {
            const std::string t = ellipsize(*s.small, keys[static_cast<std::size_t>(k)], std::max(s.px(20), room - s.px(16)));
            if (t == "none") {
                x -= measure(*s.small, t);
                stext(c, s, *s.small, x, base_for(*s.small, cy), t, kDim);
            } else {
                x -= plate_w(s, t, 0);
                plate(c, s, x, cy, t, Plate::silver, 0);
            }
            x -= cg;
        }
    }
    scrollbar(c, s, ox + w - s.bev - s.px(8) - scroll_w(s), oy + rows_top + s.px(4), shown * s.row_h - s.px(8), top_, shown, n);
    c.hline(ox + s.bev + s.px(14), oy + foot_top - s.px(6), w - 2 * s.bev - 2 * s.px(14), 1, kSilverMid, 0.3f, 0.3f);
    const auto footer_line = [&](int index, Icon ic, const std::string &text, bool danger, bool action) {
        const bool lit = index == selected_;
        const int ry = oy + foot_top + (index - n) * s.row_h, cy = ry + s.row_h / 2;
        hits_.push_back({out.x + ox + s.bev, out.y + ry, w - 2 * s.bev, s.row_h, index, false});
        if (lit) hand(c, s, hx, cy);
        const int ix = hx + cursor_w(s);
        sicon(c, s, ix, cy - s.icons.size / 2, ic, danger ? kDanger : (lit ? kLime : kSilverMid));
        if (action) tri(c, s, ox + w - s.bev - s.px(14), cy);
        label(c, s, *s.body, ix + s.icons.size + s.px(10), cy, text, lit, danger ? kDanger : kText, danger ? kDangerHi : kLime);
    };
    footer_line(n, Icon::change_keys, defaults_armed_ ? "Really put back the default keys?  Enter / Cross again" : "Put back the default keys", defaults_armed_,
                true);
    footer_line(n + 1, Icon::back, "Back", false, false);
    note_strip(c, s, ox, oy + card_h + s.gap, w, values.key_note);
    status_bar(c, s, ox, oy + card_h + s.gap + nh + s.gap, w, kHints, std::string(), kFixed);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The quests page: a top card (title, progress gauge, tabs), then the checklist and the highlighted line's details side by side (one
// under the other on a narrow window).

void Menu::draw_quests(int window_width, int window_height, const Values &values, Picture &out) {
    const Style s = style_for(window_height);
    static const char *const kTabNames[4] = {"Main Story", "Side Quests", "Inventors", "Post-Game"};
    static const Icon kTabIcons[4] = {Icon::story, Icon::side_quests, Icon::inventors, Icon::postgame};
    static const std::vector<Hint> kHints = {{"Enter / Cross", "check"}, {"Left / Right", "tab"}, {"Esc / Circle", "back"}};
    static const std::string kTitleText = "Quests & Story Guide";
    quest_rows_ = static_cast<int>(values.quest_rows.size());
    selected_ = std::clamp(selected_, 0, quest_rows_);
    const int n = quest_rows_;

    int done = 0, total = 0;
    std::string rest;
    const bool has_progress = parse_progress(values.quest_header, done, total, rest);
    if (!has_progress) rest = values.quest_header;
    std::string now_at;
    if (rest.rfind("Now: ", 0) == 0) now_at = rest.substr(5);

    const int top_need = std::max(header_need(s, kTitleText, "00 / 000") + s.px(40), status_need(s, kHints, std::string()));
    const bool two = window_width >= kTwoColumnsFrom && std::max(s.px(820), top_need) <= window_width - 8;
    // a page whose lines carry a walkthrough is wider, and gives most of that to the detail card
    bool guided = false;
    for (const Values::QuestRow &r : values.quest_rows) guided = guided || !r.guide.empty() || !r.boss_tips.empty() || !r.treasure.empty() || !r.pas.empty();
    const int w = two ? std::min(std::max(s.px(guided ? 1440 : 1100), top_need), window_width - 8)
                      : std::min(std::max(s.px(640), top_need), window_width - 8);
    const int hh = header_h(s);
    const int prog_h = std::max(plate_h(s), cap_h(*s.body)) + s.px(10);
    const int tab_y = hh + prog_h + s.px(10);
    const int tab_h = std::max(s.body->line_h, s.icons.size) + s.px(12);
    const int top_h = tab_y + tab_h + s.px(16) + s.bev;
    const int list_top = s.bev + s.px(8);
    const int lp = s.body->line_h + s.px(3);            // detail card line pitch
    const int lab_h = s.small->line_h + s.px(3);         // a detail label's line
    const int sec_gap = s.px(10);
    const int sh = status_h(s);
    // on a short window the list shows fewer lines (and the detail card under it, on a narrow one, fewer too) until the page fits
    int cap = guided && two ? kQuestVisibleRows + 4 : kQuestVisibleRows, detail_lines = 6;
    int shown = 0, list_rows = 0, back_top = 0, list_h = 0, detail_h = 0, lower_h = 0, h = 0;
    for (;;) {
        shown = std::min(n, cap);
        list_rows = std::max(1, shown);
        back_top = list_top + list_rows * s.row_h + s.px(12);
        list_h = back_top + s.row_h + s.px(10) + s.bev;
        detail_h = two ? list_h : 2 * s.bev + 2 * s.px(14) + 3 * lab_h + detail_lines * lp + 2 * sec_gap;
        lower_h = two ? list_h : list_h + s.gap + detail_h;
        h = top_h + s.gap + lower_h + s.gap + sh;
        if (h <= window_height - 4 - s.px(9)) break;
        if (!two && detail_lines > 4) --detail_lines;
        else if (cap > 3) --cap;
        else break;
    }
    quest_cap_ = cap;
    fit();
    const int wx = std::max(0, (window_width - w) / 2), wy = place_y(s, window_height, h);
    int ox = 0, oy = 0;
    begin(out, s, window_width, window_height, wx, wy, w, h, ox, oy);
    Canvas c{out};

    // --- the top card
    frame(c, s, ox, oy, w, top_h);
    header(c, s, ox, oy, w, kTitleText, std::string());
    const int cl = ox + s.bev + s.px(16), cr = ox + w - s.bev - s.px(16);
    if (has_progress) {
        // "19 / 85" on the right of the title
        const int cy = title_cy(s, oy);
        const std::string d = std::to_string(done), t = " / " + std::to_string(total);
        const int x = stext(c, s, *s.body, cr - measure(*s.body, d) - measure(*s.body, t), base_for(*s.body, cy), d, kText);
        stext(c, s, *s.body, x, base_for(*s.body, cy), t, kSilverMid);
    }
    {
        // NOW: where the story is, then the MP-coloured gauge and the percentage
        const int cy = oy + hh + prog_h / 2;
        std::string pct;
        if (has_progress && total > 0) pct = std::to_string(done * 100 / total) + "%";
        const int pw = measure(*s.body, pct);
        if (!pct.empty()) stext(c, s, *s.body, cr - pw, base_for(*s.body, cy), pct, kLime);
        const int gauge_right = cr - pw - s.px(14);
        const int gauge_w = has_progress && total > 0 ? std::min(s.px(420), (cr - cl) * 45 / 100) : 0;
        const int text_right = gauge_right - gauge_w - s.px(20);
        int x = cl;
        if (!now_at.empty()) {
            x += plate(c, s, x, cy, "NOW", Plate::orange) + s.px(10);
            stext(c, s, *s.body, x, base_for(*s.body, cy), ellipsize(*s.body, now_at, text_right - x), kText);
        } else {
            stext(c, s, *s.small, x, base_for(*s.small, cy), ellipsize(*s.small, rest, text_right - x), kMuted);
        }
        if (gauge_w > 0) {
            const int bh = std::max(6, s.px(10));
            sbar(c, s, gauge_right - gauge_w, cy - bh / 2, gauge_w, bh, static_cast<float>(std::min(done, total)) / static_cast<float>(total), mp_fill());
        }
    }
    {
        // the tabs: slanted silver plates, the shown one in the battle HUD's cyan
        const float tg = static_cast<float>(s.px(8)), th = static_cast<float>(tab_h), sk = th * 0.35f;
        const float seg = (static_cast<float>(cr - cl) - 3.0f * tg) / 4.0f, ty = static_cast<float>(oy + tab_y);
        for (int t = 0; t < 4; ++t) {
            const bool active = t == values.quest_tab;
            const float sx = static_cast<float>(cl) + static_cast<float>(t) * (seg + tg);
            c.poly(slant(sx + 2.0f, ty + 2.0f, seg, th, sk), solid(with_alpha(kSlab, 220)));
            c.poly(slant(sx - 1.0f, ty - 1.0f, seg + 2.0f, th + 2.0f, sk), solid(active ? rgba(0x03, 0x30, 0x34, 255) : kOutline));
            c.poly(slant(sx, ty, seg, th, sk), active ? grad3(rgba(0x5C, 0xE0, 0xE8, 255), kCyan0, kCyan1, false, 0.35f)
                                                      : grad3(kBladeHi, kSilverMid, kSilverLo, false, 0.5f));
            c.segment(sx + sk + 1.0f, ty + 0.8f, sx + seg - 1.5f, ty + 0.8f, 1.0f, rgba(255, 255, 255, active ? 140 : 190));
            // the icon goes first when the name does not fit beside it
            const int room = static_cast<int>(seg - sk) - s.px(12), iw = s.icons.size + s.px(8);
            const bool with_icon = measure(*s.body, kTabNames[t]) + iw <= room;
            const std::string name = ellipsize(*s.body, kTabNames[t], room - (with_icon ? iw : 0));
            const int cw = (with_icon ? iw : 0) + measure(*s.body, name);
            const int x0 = static_cast<int>(sx + (seg - static_cast<float>(cw)) * 0.5f), tx = x0 + (with_icon ? iw : 0);
            const int cy = static_cast<int>(ty + th * 0.5f);
            if (active) {
                if (with_icon) sicon(c, s, x0, cy - s.icons.size / 2, kTabIcons[t], kWhite);
                stext(c, s, *s.body, tx, base_for(*s.body, cy), name, kWhite);
            } else {
                if (with_icon) c.icon(s.icons, x0, cy - s.icons.size / 2, kTabIcons[t], kInk);
                c.text(*s.body, tx, base_for(*s.body, cy), name, kInk);
            }
        }
    }

    // --- the checklist card
    const int ly = oy + top_h + s.gap;
    const int lw = two ? (w - s.gap) * (guided ? 44 : 57) / 100 : w;
    frame(c, s, ox, ly, lw, list_h);
    const bool scrolling = n > shown;
    const int sb_room = scrolling ? scroll_w(s) + s.px(10) : 0;
    const int hx = ox + s.bev + s.px(10);
    const int right = ox + lw - s.bev - s.px(14) - sb_room;
    for (int r = 0; r < shown; ++r) {
        const int idx = top_ + r;
        const Values::QuestRow &row = values.quest_rows[static_cast<std::size_t>(idx)];
        const bool lit = idx == selected_;
        const int ry = ly + list_top + r * s.row_h, cy = ry + s.row_h / 2;
        hits_.push_back({out.x + ox + s.bev, out.y + ry, lw - 2 * s.bev - sb_room, s.row_h, r, true});
        if (lit) hand(c, s, hx, cy);
        const int ix = hx + cursor_w(s);
        const Icon st = row.done ? Icon::checked : (row.current ? Icon::current : Icon::unchecked);
        sicon(c, s, ix, cy - s.icons.size / 2, st, row.done ? kSilverHi : (row.current ? kOrangeHi : with_alpha(kSilverLo, 220)));
        std::string disc;
        const std::string name = strip_disc(row.title, disc);
        int x = right;
        if (!disc.empty()) {
            const std::string d = disc.size() >= 2 && disc[0] == 'D' ? "DISC " + disc.substr(1) : disc;
            x -= plate_w(s, d);
            plate(c, s, x, cy, d, Plate::silver);
            x -= s.px(8);
        }
        if (row.current) {
            x -= plate_w(s, "NOW");
            plate(c, s, x, cy, "NOW", Plate::orange);
            x -= s.px(8);
        }
        const int tx = ix + s.icons.size + s.px(10);
        label(c, s, *s.body, tx, cy, ellipsize(*s.body, name, x - s.px(6) - tx), lit, row.done ? kMuted : kText);
    }
    if (n == 0) stext(c, s, *s.body, hx + cursor_w(s), base_for(*s.body, ly + list_top + s.row_h / 2), "Nothing on this tab yet.", kDim);
    scrollbar(c, s, ox + lw - s.bev - s.px(8) - scroll_w(s), ly + list_top + s.px(4), list_rows * s.row_h - s.px(8), top_, shown, n);
    c.hline(ox + s.bev + s.px(14), ly + back_top - s.px(6), lw - 2 * s.bev - 2 * s.px(14), 1, kSilverMid, 0.3f, 0.3f);
    {
        const bool lit = selected_ == n;
        const int ry = ly + back_top, cy = ry + s.row_h / 2;
        hits_.push_back({out.x + ox + s.bev, out.y + ry, lw - 2 * s.bev, s.row_h, n, false});
        if (lit) hand(c, s, hx, cy);
        const int ix = hx + cursor_w(s);
        sicon(c, s, ix, cy - s.icons.size / 2, Icon::back, lit ? kLime : kSilverMid);
        label(c, s, *s.body, ix + s.icons.size + s.px(10), cy, "Back", lit, kText);
    }

    // --- the detail card: where, the goal and a tip for the highlighted line
    {
        const int dx = two ? ox + lw + s.gap : ox, dy = two ? ly : ly + list_h + s.gap, dw = two ? w - lw - s.gap : w, dh = detail_h;
        frame(c, s, dx, dy, dw, dh);
        const int x = dx + s.bev + s.px(16), vmax = dw - 2 * s.bev - 2 * s.px(16), bottom = dy + dh - s.bev - s.px(12);
        int y = dy + s.bev + s.px(14);
        const int track = std::max(1, s.px(2));
        if (selected_ >= 0 && selected_ < n) {
            const Values::QuestRow &cur = values.quest_rows[static_cast<std::size_t>(selected_)];
            const bool note = !values.quest_note.empty();
            const bool guided = !cur.guide.empty() || !cur.boss_tips.empty() || !cur.missables.empty() || !cur.treasure.empty() || !cur.pas.empty();
            const int room = (bottom - y - 3 * lab_h - 2 * sec_gap) / lp;
            const int where_n = guided ? 1 : room >= 8 ? 2 : 1;
            const int extra_n = cur.extra.empty() ? 0 : 1;
            const int goal_n = guided ? 3 : std::clamp(room - where_n - extra_n - 2, 1, 4);
            const int tip_n = guided ? 2 : std::max(1, room - where_n - extra_n - goal_n);
            const std::vector<std::string> where_l = wrap(*s.body, cur.where.empty() ? std::string("-") : cur.where, vmax, where_n);
            const std::vector<std::string> goal_l = wrap(*s.body, cur.objective.empty() ? std::string("-") : cur.objective, vmax, goal_n);
            const std::vector<std::string> note_l = note ? wrap(*s.body, values.quest_note, vmax, 2) : std::vector<std::string>();
            const std::vector<std::string> tip_l = cur.tip.empty() ? std::vector<std::string>() : wrap(*s.body, cur.tip, vmax, tip_n);
            // the guide's bullets in the body font when the whole card fits that way, else in the small one
            const int ind = s.px(26);
            struct Part { const char *head; const std::vector<std::string> *items; std::uint32_t head_col; bool numbered; };
            const Part parts[] = {{"WALKTHROUGH", &cur.guide, kSilverMid, true},
                                  {"BOSS TIPS", &cur.boss_tips, kDangerHi, false},
                                  {"DON'T MISS", &cur.missables, kOrangeHi, false},
                                  {"TREASURE & SHOPS", &cur.treasure, kLime, false},
                                  {"PRIVATE ACTIONS", &cur.pas, kSilverMid, false}};
            const auto need = [&](const BakedFont &f, int pitch) {
                int t = lab_h + static_cast<int>(where_l.size()) * lp + extra_n * lp + sec_gap + lab_h +
                        static_cast<int>(goal_l.size()) * lp;
                if (note) t += sec_gap + lab_h + static_cast<int>(note_l.size()) * lp;
                for (const Part &p : parts) {
                    if (p.items->empty()) continue;
                    t += sec_gap + lab_h;
                    for (const std::string &b : *p.items) t += static_cast<int>(wrap(f, b, vmax - ind, 3).size()) * pitch;
                }
                if (!tip_l.empty()) t += sec_gap + lab_h + static_cast<int>(tip_l.size()) * lp;
                return t;
            };
            const int small_lp = s.small->line_h + s.px(3);
            const bool big = need(*s.body, lp) <= bottom - y;
            const BakedFont &bf = big ? *s.body : *s.small;
            const int bp = big ? lp : small_lp;
            // when even the small font overflows, the card scrolls (Q / E, L1 / R1, the right stick): the lines above the top are
            // skipped, and while more lies below, the last line says so
            if (detail_row_ != selected_) {
                detail_row_ = selected_;
                detail_scroll_ = 0;
            }
            const int total = need(bf, bp), avail = bottom - y;
            detail_max_ = total > avail ? (total - avail + small_lp + bp - 1) / bp + 1 : 0;
            detail_scroll_ = std::clamp(detail_scroll_, 0, detail_max_);
            const int top = y;
            y -= detail_scroll_ * bp;
            const int stop = detail_scroll_ < detail_max_ ? bottom - small_lp : bottom;
            const auto shown = [&] { return y >= top; };
            bool full = false;
            const auto fits = [&](int hgt) {
                if (!full && y + hgt > stop) full = true;
                return !full;
            };
            const auto lines_c = [&](const std::vector<std::string> &ls, std::uint32_t col) {
                for (const std::string &l : ls) {
                    if (!fits(lp)) return;
                    if (shown()) stext(c, s, *s.body, x, base_for(*s.body, y + lp / 2), l, col);
                    y += lp;
                }
            };
            const auto head_c = [&](const char *t, std::uint32_t col) {
                if (!fits(lab_h + lp)) return false;
                if (shown()) stext(c, s, *s.small, x, base_for(*s.small, y + lab_h / 2), t, col, track);
                y += lab_h;
                return true;
            };
            head_c("WHERE", kSilverMid);
            lines_c(where_l, kLime);
            if (extra_n && fits(lp) && !shown()) {
                y += lp;
            } else if (extra_n && fits(lp)) {
                const bool boss = cur.extra.rfind("Boss", 0) == 0;
                std::string ex = cur.extra;
                int ex_x = x;
                if (boss) {
                    ex = ex.substr(4);
                    while (!ex.empty() && (ex.front() == ':' || ex.front() == ' ')) ex.erase(ex.begin());
                    ex_x += plate(c, s, x, y + lp / 2, "BOSS", Plate::red) + s.px(10);
                }
                stext(c, s, *s.body, ex_x, base_for(*s.body, y + lp / 2), ellipsize(*s.body, ex, x + vmax - ex_x), boss ? kDangerHi : kMuted);
                y += lp;
            }
            y += sec_gap;
            if (head_c("GOAL", kSilverMid)) lines_c(goal_l, kText);
            if (note) {
                y += sec_gap;
                if (head_c("NOTE", kSilverMid)) lines_c(note_l, kLime);
            }
            for (const Part &p : parts) {
                if (p.items->empty() || full) continue;
                y += sec_gap;
                if (!head_c(p.head, p.head_col)) break;
                int num = 0;
                for (const std::string &b : *p.items) {
                    ++num;
                    const std::vector<std::string> bl = wrap(bf, b, vmax - ind, 3);
                    for (std::size_t k = 0; k < bl.size(); ++k) {
                        if (!fits(bp)) break;
                        if (!shown()) {
                            y += bp;
                            continue;
                        }
                        const int cy = y + bp / 2;
                        if (k == 0) {
                            if (p.numbered) {
                                const std::string nb = std::to_string(num) + ".";
                                stext(c, s, bf, x + ind - s.px(8) - measure(bf, nb), base_for(bf, cy), nb, kOrangeHi);
                            } else {
                                tri(c, s, x + ind - s.px(10), cy);
                            }
                        }
                        stext(c, s, bf, x + ind, base_for(bf, cy), bl[k], kText);
                        y += bp;
                    }
                }
            }
            if (!tip_l.empty() && !full) {
                y += sec_gap;
                if (head_c("TIP", kSilverMid)) lines_c(tip_l, kMuted);
            }
            if (full || detail_scroll_ < detail_max_) {
                const std::string more = detail_scroll_ > 0 ? "... more below  (Q / E or L1 / R1 to scroll)" : "... more below  (E or R1 to scroll down)";
                stext(c, s, *s.small, x, base_for(*s.small, bottom - s.small->line_h / 2), ellipsize(*s.small, more, vmax), kDim);
            }
        } else {
            const std::string t = "Return to the main quick menu.";
            stext(c, s, *s.body, dx + (dw - measure(*s.body, t)) / 2, base_for(*s.body, dy + dh / 2), t, kMuted);
        }
    }
    status_bar(c, s, ox, oy + top_h + s.gap + lower_h + s.gap, w, kHints, std::string());
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The note after the menu closes ("Saved", "Loaded") and the story guide (End key).

void Menu::draw_note(int window_width, int window_height, const std::string &text, Picture &out) {
    const Style s = style_for(window_height);
    const int h = 2 * s.bev + s.body->line_h + s.px(16);
    const std::string t = ellipsize(*s.body, text, window_width * 8 / 10);
    const int lead = s.bev + s.px(14) + tri_w(s) + s.px(12);
    const int w = std::min(lead + measure(*s.body, t) + s.px(18) + s.bev, window_width - 8);
    const int wx = std::max(0, (window_width - w) / 2), wy = std::max(0, window_height / 20);
    int ox = 0, oy = 0;
    begin(out, s, window_width, window_height, wx, wy, w, h, ox, oy);
    Canvas c{out};
    frame(c, s, ox, oy, w, h);
    const int cy = oy + h / 2;
    tri(c, s, ox + s.bev + s.px(14) + tri_w(s), cy);
    stext(c, s, *s.body, ox + lead, base_for(*s.body, cy), t, kText);
}

void Menu::draw_lines(int window_width, int window_height, const std::vector<std::string> &lines, Picture &out) {
    const Style s = style_for(window_height);
    const BakedFont &f = *s.body;
    const int lp = f.line_h + s.px(4), blank = s.px(8);
    const int max_w = window_width / 2;
    // the first line is the title: "STORY GUIDE   (End: close)" -> title, and the key as a plate
    std::string head = lines.empty() ? std::string("STORY GUIDE") : lines[0], key;
    if (const std::size_t p = head.find("   ("); p != std::string::npos) {
        key = head.substr(p + 4);
        if (!key.empty() && key.back() == ')') key.pop_back();
        head = head.substr(0, p);
    }
    const int track = std::max(1, s.px(2));
    // tags at the start of a line: NOW, NEXT, Done
    const auto tag_of = [](const std::string &l, std::string &tag) {
        for (const char *t : {"NOW", "NEXT", "Done:"}) {
            if (l.rfind(t, 0) == 0) {
                tag = t;
                if (tag.back() == ':') tag.pop_back();
                std::size_t i = std::strlen(t);
                while (i < l.size() && l[i] == ' ') ++i;
                return l.substr(i);
            }
        }
        tag.clear();
        return l;
    };
    const int pad = s.bev + s.px(16);
    int need = pad + measure(*s.small, head, track) + s.px(30) + (key.empty() ? 0 : plate_w(s, key, 0)) + pad;
    int body_h = 0;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        std::string tag;
        const std::string rest = tag_of(lines[i], tag);
        const int tw = tag.empty() ? 0 : plate_w(s, tag) + s.px(10);
        need = std::max(need, pad * 2 + tw + measure(f, rest));
        body_h += lines[i].empty() ? blank : lp;
    }
    const int w = std::min(need, max_w);
    const int head_h = s.bev + s.px(12) + cap_h(*s.small) + s.px(10);
    const int blade = std::max(3, s.px(4));
    const int h = head_h + blade + s.px(10) + body_h + s.px(12) + s.bev;
    int ox = 0, oy = 0;
    begin(out, s, window_width, window_height, std::max(0, window_width / 40), std::max(0, window_height / 30), w, h, ox, oy);
    Canvas c{out};
    frame(c, s, ox, oy, w, h);
    {
        const int cy = oy + s.bev + s.px(12) + cap_h(*s.small) / 2;
        stext(c, s, *s.small, ox + pad, base_for(*s.small, cy), head, kWhite, track);
        if (!key.empty()) plate(c, s, ox + w - pad - plate_w(s, key, 0), cy, key, Plate::silver, 0);
        // a short tapered blade under the title
        const float by = static_cast<float>(oy + head_h), bx0 = static_cast<float>(ox + pad), bx1 = static_cast<float>(ox) + static_cast<float>(w) * 0.7f;
        const float bh = static_cast<float>(blade);
        c.poly({{bx0, by + 1.0f}, {bx1, by + bh * 0.3f + 1.0f}, {bx0, by + bh + 1.0f}}, solid(kSilverLo));
        c.poly({{bx0, by}, {bx1, by + bh * 0.3f}, {bx0, by + bh}}, grad(kBladeHi, kSilverHi));
    }
    int y = oy + head_h + blade + s.px(10);
    const int lx = ox + pad, lr = ox + w - pad;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const std::string &l = lines[i];
        if (l.empty()) {
            y += blank;
            continue;
        }
        const int cy = y + lp / 2;
        std::string tag;
        std::string rest = tag_of(l, tag);
        int x = lx;
        std::uint32_t col = kText;
        if (!tag.empty()) {
            x += plate(c, s, x, cy, tag, tag == "NOW" ? Plate::orange : (tag == "NEXT" ? Plate::cyan : Plate::silver)) + s.px(10);
            col = tag == "NOW" ? kLime : (tag == "Done" ? kMuted : kText);
        } else {
            std::size_t sp = 0;
            while (sp < rest.size() && rest[sp] == ' ') ++sp;
            if (sp > 0) {
                rest = rest.substr(sp);
                x += s.px(22);
                col = rest.rfind("Boss", 0) == 0                ? kDangerHi
                      : rest.rfind("Don't miss:", 0) == 0       ? kOrangeHi
                      : rest.rfind("Private Action:", 0) == 0   ? kSilverMid
                      : rest.rfind("Tip:", 0) == 0              ? kMuted
                                                                : kText;
            } else {
                col = kSilverMid;  // Location / story flags line
            }
        }
        stext(c, s, f, x, base_for(f, cy), ellipsize(f, rest, lr - x), col);
        y += lp;
    }
}

}  // namespace quickmenu
