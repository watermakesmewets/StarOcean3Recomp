#pragma once

// The quick menu (F1, or Select then Start / Guide on a controller): a panel drawn over the game picture in the window, while the game
// waits. This file only knows the entries, the highlight and how the panel looks; host/window.cpp opens it, holds the game, feeds it the
// keys and does what an entry asks for. The panel is a picture made here on the CPU (anti-aliased glass shapes, a baked font and icon masks), which the
// window lays over the game's picture: the WebGPU present pass (runtime/src/gs/gpu/overlay.hpp) or the SDL renderer. The game itself,
// its saved pictures and its save states never see it.

#include <cstdint>
#include <string>
#include <vector>

namespace quickmenu {

enum class Command {
    none, resume, save, load, cheats, quests, disc, look, scale, sharp_2d, fullscreen, keys, quit,
    change_keys,   // the main menu's entry that opens the keys page (the menu switches page by itself)
    key_edit,      // keys page: the highlighted line waits for a key (capturing() is true from now on)
    key_defaults,  // keys page: put back the default keys (asked once, like Quit)
    quest_toggle,  // quests page: check/uncheck the highlighted quest
    quest_tab,     // quests page: switch tab with Left/Right
    cheat_fol_100k,
    cheat_fol_1m,
    cheat_fol_max,
    cheat_refill_hp_mp,
    cheat_exp_100k,
    cheat_max_sp,
    cheat_boost_items,
    cheat_inf_hp_mp,
    cheat_inf_fury,
    cheat_fury_99,
    cheat_max_bonus_gauge,
    cheat_fol_lock,
    cheat_max_hp_mp,
    cheat_max_level,
    cheat_max_cp,
    cheat_give_items,
    cheat_trophies,
    cheat_bonus_on_battle,
    cheat_code_0,  // the code cheats of so3_cheats (save anywhere, 1 HP enemies, 1 FOL shops, full EXP, infinite items)
    cheat_code_1,
    cheat_code_2,
    cheat_code_3,
    cheat_code_4
};

// What the entries show; the window fills it in before each drawing.
struct Values {
    std::string look;       // "Sharp + smooth edges"
    std::string disc;       // "Change disc", or with the reason when there is no second disc
    int scale_now = 1;      // the inner resolution the game runs at
    int scale_next = 1;     // the one written in keys.ini for the next start
    bool scale_locked = false;  // PS2_SCALE is set: keys.ini does not count
    int sharp_now = 1, sharp_next = 1;  // the 2D art filter (0 soft, 1 sharp, 2 sharpest): this run's, and keys.ini's for the next start
    bool sharp_locked = false;  // PS2_SHARP_2D is set
    bool fullscreen = false;
    // the keys page: one row per button (label and its keys, in the order of keys.ini) and a message line (what the last change did)
    struct KeyRow {
        std::string label, keys;
    };
    std::vector<KeyRow> key_rows;
    std::string key_note;
    // the cheats page (Star Ocean 3 live memory cheats)
    std::string fol_text;
    bool inf_hp_mp = false;
    bool inf_fury = false;
    bool fury_99 = false;
    bool max_bonus_gauge = false;
    bool fol_lock = false;
    bool bonus_on_battle = false;
    bool code_cheats[5] = {};
    std::string cheat_note;
    // the quests page (Star Ocean 3 interactive story & side-quest checklist)
    struct QuestRow {
        std::string title, where, objective, extra, tip;
        bool done = false;
        bool current = false;
        std::vector<std::string> guide, boss_tips, missables, treasure, pas;  // main story: walkthrough bullets
    };
    int quest_tab = 0;
    std::string quest_header;
    std::vector<QuestRow> quest_rows;
    std::string quest_note;
};

// The panel: straight (not premultiplied) RGBA, one std::uint32_t per pixel with red in the low byte, placed at x, y in window pixels.
struct Picture {
    std::vector<std::uint32_t> rgba;
    int width = 0, height = 0, x = 0, y = 0;
};

class Menu {
public:
    bool is_open() const { return open_; }
    void open();
    void open_cheats();                        // open straight on the cheats page (Page Down); Back returns to the main page
    void open_quests(int focus_row = 0);       // open straight on the quests page (Page Up); Back returns to the main page
    void close() { open_ = false; }
    void move(int delta);                      // up (-1) and down (+1), round at the ends
    Command choose();                          // Enter, Cross, a click: what the highlighted entry does (Quit asks once: the first time it only arms itself)
    Command side() const;                      // left and right: the entries that go through values (look, resolution), else none
    bool quit_armed() const { return quit_armed_; }
    bool select_at(int x, int y);              // the mouse: highlight the entry under the pointer (window pixels); false when none is
    // --- the keys page (Change keys), cheats page (Cheats), and quests page (Quests) ---
    bool on_keys_page() const { return page_ == Page::keys; }
    bool on_cheats_page() const { return page_ == Page::cheats; }
    bool on_quests_page() const { return page_ == Page::quests; }
    void set_key_rows(int count) { key_rows_ = count; }  // how many lines the page has (the window knows)
    void set_quest_rows(int count, int focus_row = -1);
    bool scroll_detail(int lines);                       // quests page: scroll the detail card (+ down); false when it cannot move
    bool capturing() const { return capturing_; }        // a line waits for the next key or mouse button
    int key_row() const { return selected_; }            // the highlighted line (a button of the controller, in the order of keys.ini)
    int quest_row() const { return selected_; }
    void stop_capture() { capturing_ = false; }
    bool back();                                         // from a sub-page to the main page; false when already there
    void draw(int window_width, int window_height, const Values &values, Picture &out);
    // A small panel with one line of text at the top of the window (for a few seconds after the menu is closed: "Saved", "Loaded")
    static void draw_note(int window_width, int window_height, const std::string &text, Picture &out);
    // The story guide (End key): a panel of text lines (the first is the title) in the top-left corner; the game keeps running
    static void draw_lines(int window_width, int window_height, const std::vector<std::string> &lines, Picture &out);

private:
    bool open_ = false;
    int selected_ = 0;
    bool quit_armed_ = false;  // Quit was chosen once; the next Enter ends the game, anything else takes it back
    enum class Page { main, keys, cheats, quests } page_ = Page::main;
    int main_selected_ = 0;    // the main page's highlight while a sub-page is shown
    int key_rows_ = 0, top_ = 0;  // keys/quests page: number of lines, first line shown
    int quest_rows_ = 0;
    int quest_cap_ = 12;
    int detail_scroll_ = 0, detail_max_ = 0, detail_row_ = -1;  // quests page: the detail card's scroll (in its lines), its end, its line       // quests page: lines shown at once (fewer when the window is short)
    bool capturing_ = false;
    bool defaults_armed_ = false;  // "Put back the default keys" was chosen once
    void fit();                // scrolls the keys/quests page so that the highlighted line is shown
    int count() const;         // lines that can be highlighted on the current page
    void draw_keys(int window_width, int window_height, const Values &values, Picture &out);
    void draw_cheats(int window_width, int window_height, const Values &values, Picture &out);
    void draw_quests(int window_width, int window_height, const Values &values, Picture &out);
    // where the last drawing put the lines, for the mouse: one box per line that can be highlighted (section headers, gaps and
    // frames have none). A scrolled list's box holds its place on the screen (index + top_), so it stays right after a scroll.
    struct Hit {
        int x, y, w, h, index;
        bool scrolled;
    };
    std::vector<Hit> hits_;
    Page hits_page_ = Page::main;
};

}  // namespace quickmenu
