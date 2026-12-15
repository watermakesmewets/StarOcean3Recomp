#pragma once

// Star Ocean: Till the End of Time (SLUS_204.88 / SLUS_208.91) interactive Quest & Story Checklist.
//
// Four tabs inside the quick menu (Page Up, Select + L1, or F1 -> Quests & Story Guide):
//   0: Main Story  — all 85 Disc 1 & Disc 2 story steps. Follows the save that is loaded: its map (read from the save's header on the
//                    memory card as the game loads or writes it), the disc being played and the story flags; checking a step says
//                    "done up to here" for that save slot.
//   1: Side Quests — optional party recruitment locks, Aquatic Gardens, Ring of Disintegration, Gemity, etc.
//   2: Inventors   — 26 recruitable Item Creation inventors with location & Fol/item requirement.
//   3: Post-Game   — Maze of Tribulations, Urssa Cave Temple, and Sphere 211 (Floors 101-211).
//
// Checkmarks persist automatically to <game_dir>/quests_progress.ini.

#include <string>
#include <vector>

namespace ps2::so3_quests {

struct Row {
    std::string id;
    std::string title;
    std::string where;
    std::string objective;
    std::string extra;  // Boss or requirement
    std::string tip;
    bool done = false;
    bool current = false;
    // main story only: the walkthrough, boss tips and missable items, one bullet each
    std::vector<std::string> guide, boss_tips, missables, treasure, pas;
};

struct TabView {
    std::string header;
    int done_count = 0;
    int total_count = 0;
    int current_index = -1;
    std::vector<Row> rows;
};

bool enabled();
void init();
int tab_count();
const char *tab_name(int tab);
TabView view(int tab);
std::string toggle(int tab, int index);
// The Main Story step the player is on (the one the Quests page shows as NOW; count + 1 once the game is cleared, 0 when no save is in
// play yet) and the map it rests on. The story guide (End key) shows the same.
int story_step(std::string &map);

}  // namespace ps2::so3_quests
