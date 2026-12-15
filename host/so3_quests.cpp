#include "so3_quests.hpp"

#include "ps2/memory.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"
#include "storyguide.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace ps2::so3_quests {
namespace {

const storyguide::Step kStorySteps[] = {
#include "story_guide_data.inc"
};
constexpr int kStoryCount = static_cast<int>(sizeof(kStorySteps) / sizeof(kStorySteps[0]));

// a guide column's bullets: the text between " | " separators
std::vector<std::string> bullets(const char *text) {
    std::vector<std::string> out;
    if (!text) return out;
    std::string s = text;
    for (std::size_t at = 0; at <= s.size();) {
        std::size_t end = s.find(" | ", at);
        if (end == std::string::npos) end = s.size();
        std::string b = s.substr(at, end - at);
        if (!b.empty()) out.push_back(std::move(b));
        at = end + 3;
    }
    return out;
}

// Same verified SO3 EE RAM story-progress anchors as host/storyguide.cpp
constexpr std::uint32_t kMapIdAddr = 0x0055ED74u, kMapTable = 0x0030EF70u, kMapEntry = 0x24u;
constexpr unsigned kMapCount = 1291;

struct Anchor {
    unsigned flags;
    int step;
};
constexpr Anchor kAnchors[] = {
    {0, 1},       {115, 3},     {193, 7},     {400, 17},
    {642, 19},    {653, 20},    {1250, 26},   {1391, 47},
    {1632, 58},   {1735, 60},   {2092, 63},   {2179, 69},
    {2222, 72},   {2398, 83},   {2600, 85},
};
constexpr int kAnchorCount = static_cast<int>(sizeof(kAnchors) / sizeof(kAnchors[0]));

struct StaticQuest {
    const char *id;
    const char *title;
    const char *where;
    const char *objective;
    const char *extra;
    const char *tip;
};

constexpr StaticQuest kSideQuests[] = {
    {"sq_bt_init", "Init Battle Trophies (Galaxy+)", "Disc 1 - Grantier Resort Hotel", "Start on Galaxy or higher; enable BTs in the Battle Simulator at the very start.", "Missable!", "Skipping the setup is permanent. BTs save to the memory card and carry across playthroughs."},
    {"sq_bt_bosses", "Early Boss Battle Trophies", "Disc 1 - Norton/Crab/Shelby", "Norton in 30s or no damage; Giant Crab and Shelby in 1 min or no damage.", "Battle Trophies", "Earth Smasher, Buster, Makafy and Tepeki have no BTs."},
    {"sq_hyda_pa", "Grantier Resort Private Actions", "Disc 1 - Grantier Resort Hotel", "PAs 1-12 at hotel, beach and simulator. Required: PA 5, 7, 8, 9.", "Missable!", "Missed PAs can't be repeated. PA 5: \"No, I believe you.\" PA 7: \"Don't worry, I'll protect you.\" PA 9: \"Lets just give up.\""},
    {"sq_pa_evac_helre", "Evacuation & Helre Private Actions", "Disc 1 - Evac. Facility / Helre", "PA 13 east stairs, PA 14 Helre bridge, PA 15 downstairs, PA 16 escape pod. All required.", "Missable!", "PA 13: \"No, thats not true.\" PA 14: \"Tell him it's Type AB.\" PA 16: \"I'm sure it's okay.\""},
    {"sq_pa17_cliff", "PA 17: Cliff at Aqueducts", "Disc 1 - Airyglyph Aqueducts", "Talk to Cliff at the Aqueducts entrance.", "Not required", "Window (?): guides disagree; S1 says before first entering Granah Hills."},
    {"sq_welch_ic", "Unlock Item Creation (Welch)", "Disc 1 - Peterny Guild", "Talk to Welch at the Craftsman's Guild and answer \"Yes, I am.\"", "1000 Fol + Comm.", "Gives 1000 Fol and the Compact Communicator. Set Smithing on Line 1. Unlocks Damda Mooda, Milenya, Mayu."},
    {"sq_welch_scenes", "Welch's Invention Info Scenes", "Any - Invention Info menu", "Open Invention Info to see Welch's 8 unskippable scenes.", "8 scenes", "First two come after 4 hours each, the rest every 8 hours."},
    {"sq_roger_duggus", "Rescue Roger in Duggus Forest", "Disc 1 - Duggus Forest NW", "Save Roger from bandits in the forest cabin. (?)", "Optional Party", "Roger takes priority for the first optional slot if his condition is met."},
    {"sq_roger_books", "Roger's Ancient Book Chain", "Disc 1 - Surferio", "Enter the house opposite the shop in Surferio (PA-46); needs the Ancient Book quest started.", "Optional Party", "Roger can also take the second optional slot via a later side quest."},
    {"sq_ruddle", "Ruddle & Rumina's Shop Quest", "Disc 1 - Arias/Kirlsa/Peterny", "Guide Ruddle to Aquios to open his secret shop. (?)", "Side Quest (?)", "Opens a high-tier shop in Aquios later. (?)"},
    {"sq_albel_inn", "Albel Peterny Inn PA", "Disc 1 - Peterny Inn (?)", "Rest at Peterny Inn after Kaddan; say you don't hate him. (?)", "Missable! (?)", "Albel's condition is checked after Roger's for the first optional slot; Nel is the default."},
    {"sq_aquatic", "Aquatic Gardens -> VS Mode", "Disc 1 - Surferio", "Clear the Aquatic Gardens; Paracelsus' Table (held by Welch) unlocks VS Mode.", "Boss: Guardian (?)", "VS Mode is a Director's Cut addition: check this build has it."},
    {"sq_hauler", "Kirlsa Caverns Hauler Beast", "Disc 1 - Kirlsa Caverns", "Ride the hauler through the shafts for a shortcut.", "Minigame", "Grab hidden chests along the side tracks."},
    {"sq_ring_arias", "Ring of Disint.: Arias/Kirlsa", "Disc 1/2 - Kirlsa Facility (?)", "Break sealed crates/walls after Ruins of Barr. (?)", "Backtracking (?)", "The Ring breaks walls, boulders and boxes."},
    {"sq_ring_duggus", "Ring of Disint.: Duggus Forest", "Disc 1/2 - Duggus Forest (?)", "Break rock barriers to reach hidden chests. (?)", "Backtracking (?)", "Use the Ring of Disintegration on cracked rocks."},
    {"sq_ring_beq", "Ring of Disint.: Bequerel Mine", "Disc 1/2 - Bequerel Mine (?)", "Break boulders for rare ores and inventor Izak. (?)", "Backtracking (?)", "The Ring breaks walls, boulders and boxes."},
    {"sq_ring_kaddan", "Ring of Disint.: Shrine of Kaddan", "Disc 1/2 - Kaddan Sealed Cavern", "Break the breakable walls in the sealed cavern area for treasure.", "Backtracking", "Worth a return trip once you have the Ring."},
    {"sq_ring_urssa", "Ring of Disint.: Urssa Caves", "Disc 1/2 - Urssa Lava Caves (?)", "Break cracked boulders for hidden chests. (?)", "Backtracking (?)", "The Ring breaks walls, boulders and boxes."},
    {"sq_slot7_rule", "First Optional Party Slot", "Disc 1 - fixed story point", "Roger joins if his condition is met, else Albel if met, else Nel by default.", "Permanent!", "Only 2 of Nel, Albel, Roger and Peppita can join per playthrough."},
    {"sq_peppita_lock", "Peppita Recruitment (Slot 8)", "Disc 2 - Incapacitator VRSS", "Peppita joins in the second Incapacitator VRSS battle if she is offered.", "Permanent!", "She takes the second optional slot; otherwise it goes to Roger, Albel or Nel."},
    {"sq_slot8_pick", "Recruit 2nd Optional Member", "Disc 2 - Elicoor II Return", "If Peppita did not join: recruit Roger, Albel or Nel via a later side quest.", "Permanent!", "Albel: joins on the return to Elicoor II after a 1-on-1 fight with Fayt. Roger/Nel routes (?)."},
    {"sq_arena_single", "Gemity Arena: Single Battle", "Disc 2 - Gemity Arena", "Clear ranks D-S. Fees 100/300/500/1000/2000 Fol.", "Arena", "Prizes D-S: Magical Berries, Mallet Charm, Bunny Shoes, Star Guard, Imposing Scroll. Losing only costs the fee."},
    {"sq_arena_team", "Gemity Arena: Team Battle", "Disc 2 - Gemity Arena", "Clear ranks D-S with a 3-person team. Fees 100-2000 Fol.", "Arena", "Prizes D-S: Synthesis Materials, Tri-Emblem, Scumbag Slayer, Star Splash, Ring of Slaughter."},
    {"sq_arena_name", "Arena Team Name (PA 52)", "Disc 2 - Gemity Arena", "Pick a team name at your first signup.", "Affects affection", "The name choice changes Fayt's Emotional Level with the others."},
    {"sq_arena_rank", "Gemity Arena: Ranking #1", "Disc 2 - Gemity Arena", "Start at #51; each win moves you up one rung. Beat the Reigning Champions.", "Victory Trophy", "You climb one rung even if the beaten team was up to 4 rungs higher."},
    {"sq_chess", "Gemity Runic Chess", "Disc 2 - Gemity (Duke Guttarin)", "Beat Levels One-Ten and S. Fees 200-2200 Fol.", "Lezard Flask", "Thief beats Symbologist, Symbologist beats Warrior, Warrior beats Thief. Lv 9 pays 50,000 Fol."},
    {"sq_bunny", "Gemity Bunny Races", "Disc 2 - Gemity", "Earn 1000 bet points for the Bunny Race Trophy (points, not wins).", "Minigame", "Grade A ticket 300 Fol: 3 pts win, 9 perfecta. Lost bets never remove points; claiming keeps them."},
    {"sq_bunny_blade", "Bunny Prize: Bent Mystic Blade", "Disc 2 - Gemity", "Reach 100 Bunny Race points and claim the Bent Mystic Blade.", "Needed for Boyd", "Other prizes: Scumbag Slayer 200, Bunny Shoes 350, Pomello Juice 500."},
    {"sq_clear_save", "Beat Luther & Save Clear Data", "Disc 2 - Final boss", "Beat the final boss and save Clear Data after the credits.", "Unlocks Post-Game", "Opens the Maze. Urssa Temple opens after the Maze; Sphere F101+ after Gabriel."},
};
constexpr int kSideQuestCount = static_cast<int>(sizeof(kSideQuests) / sizeof(kSideQuests[0]));

constexpr StaticQuest kInventors[] = {
    {"inv_grats", "[Smithing] Grats", "Disc 1 - Aquios (?)", "Recruit Grats in Aquios (listed among Aquios inventors).", "Starter (?)", "Available as soon as you join the Guild. (?)"},
    {"inv_lias", "[Smithing] Lias", "Disc 1 - Arias (?)", "Recruit Lias near Arias headquarters. (?)", "Spirit Stone/Fol (?)", "Good early weaponsmith. (?)"},
    {"inv_boyd", "[Smithing] Boyd", "Disc 1/2 - Airyglyph (?)", "Bring the Bent Mystic Blade (100 Bunny Race points).", "Bent Mystic Blade", "Win the blade at the Gemity Bunny Races (100 points) first."},
    {"inv_gustoso", "[Smithing] Gustoso", "Disc 1 - Kirlsa (?)", "Recruit Gustoso in Kirlsa after Kaddan. (?)", "15,000 Fol (?)", "Boosts smithing line quality. (?)"},
    {"inv_santa", "[Shop] Santa", "Post-Game - Maze F3", "Find Santa's shop on Maze of Tribulations Floor 3.", "Up to 9.8M Fol", "Materials 120 Fol. Santa's Boots 5,000,000; Tri-Emblem 6,068,400; Grab Bag 9,800,000 Fol."},
    {"inv_dejison", "[Engineering] Dejison", "Disc 1 - Airyglyph", "South side of Airyglyph, east of the workshop.", "Ultimate Bomb", "Invention King. Early inventors are weak; set them to standby to save Fol."},
    {"inv_vanilla", "[Engineering] Vanilla", "Disc 1 - Kirlsa / Urssa (?)", "Recruit Vanilla (also sells Disint. Ring). (?)", "20,000 Fol (?)", "Bombs and gadgets. (?)"},
    {"inv_izak", "[Engineering] Izak", "Disc 1/2 - Bequerel Mine (?)", "Find Izak deep in Bequerel Mine. (?)", "AI Program/Ring (?)", "May need the Ring of Disintegration. (?)"},
    {"inv_meryl", "[Engineering] Meryl", "Disc 2 - Aquios/Peterny (?)", "Recruit Meryl after returning to Elicoor. (?)", "High Skill (?)", "Engineering inventor."},
    {"inv_stanice", "[Crafting] Stanice", "Disc 1 - Aquios (?)", "Recruit Stanice in Aquios (listed among Aquios inventors).", "5,000 Fol (?)", "Early accessories and crafting. (?)"},
    {"inv_balbados", "[Crafting] Balbados", "Disc 1 - Traum/Airyglyph (?)", "Find Balbados along Traum/Airyglyph. (?)", "12,000 Fol (?)", "Mid-game crafter. (?)"},
    {"inv_aquaevia", "[Crafting] Aqua & Evia", "Disc 1/2 - Aquios (?)", "Recruit the twin crafters in Aquios. (?)", "30,000 Fol (?)", "Accessory line. (?)"},
    {"inv_chilico", "[Crafting] Chilico", "Disc 2 - Surferio (?)", "Recruit Chilico in Surferio on Disc 2. (?)", "55,000 Fol (?)", "Top Crafting inventor. (?)"},
    {"inv_misty", "[Alchemy] Misty Lear", "Disc 1 - Peterny (?)", "Recruit Misty Lear in Peterny. (?)", "Spirit Stone/10k (?)", "Alchemy inventor."},
    {"inv_mackwell", "[Alchemy] Mackwell", "Aquios - castle library", "Recruit Mackwell in the Aquios castle library.", "Book of Prophecies", "Alchemy inventor."},
    {"inv_eliza", "[Alchemy] Eliza", "Aquios", "Recruit Eliza in Aquios.", "10,000 Fol", "Alchemy inventor. Older note said Kirlsa, 40,000 Fol."},
    {"inv_ansala", "[Alchemy] Ansala", "Aquaria Castle", "Show the retired runologist the Philosopher's Stone.", "Philosopher's Stone", "Alchemy inventor. When he becomes available is not verified (?)."},
    {"inv_gossam", "[Compounding] Gossam", "Disc 1 - Peterny (?)", "Recruit Gossam in Peterny early. (?)", "Low Fol (?)", "Starter compounding inventor. (?)"},
    {"inv_puffy", "[Compounding] Puffy", "Post-Game - Maze F5", "Give Puffy the Experimental Remedy found on Maze Floor 2.", "Exp. Remedy", "She replaces the removed Cooking Competition. Her scene on F5 leads to a fight."},
    {"inv_louise", "[Compounding] Louise", "Disc 1/2 - Aquios (?)", "Recruit Louise in Aquios. (?)", "15,000 Fol (?)", "Compounding inventor. (?)"},
    {"inv_damda", "[Cooking] Damda Mooda", "Disc 1 - via Welch", "Unlocked when you join Welch's Craftsman's Guild.", "Cost (?)", "Starter chef. Older note placed him in Airyglyph. (?)"},
    {"inv_mayu", "[Cooking] Mayu", "Disc 1 - via Welch", "Unlocked when you join Welch's Craftsman's Guild.", "5,000 Fol (?)", "Healing food. Older note placed her near Peterny square. (?)"},
    {"inv_milenya", "[?] Milenya", "Disc 1 - via Welch", "Unlocked when you join Welch's Craftsman's Guild.", "Cost (?)", "IC line and cost not verified."},
    {"inv_rigel", "[Cooking] Rigel", "Disc 1/2 - Aquios (?)", "Recruit Rigel in Aquios. (?)", "20,000 Fol (?)", "High-tier buff foods. (?)"},
    {"inv_killerchef", "[Cooking] Killer Chef", "Disc 2 - Airyglyph/Aquios (?)", "Recruit Killer Chef on Disc 2. (?)", "Cost (?)", "Top cooking items. (?)"},
    {"inv_osman", "[Writing] Osman the Sage", "Disc 1 - Aquios (?)", "Recruit Osman in Aquios. (?)", "10,000 Fol (?)", "Writing inventor."},
    {"inv_noppen", "[Writing] Count Noppen", "Airyglyph Castle", "Recruit Count Noppen in Airyglyph Castle.", "25,000 Fol (?)", "Writing inventor."},
    {"inv_mishell", "[Writing] Mishell", "Aquios", "Unlocked by visiting Aquios; hire him there.", "85,000 Fol", "Listed in the Writing inventor pool."},
    {"inv_cornelius", "[Writing] Cornelius", "Airyglyph - weapon shop", "Weapon shop just east of Airyglyph Castle gates.", "Sunrise Dict.", "Recruited with the Sunrise Dictionary."},
};
constexpr int kInventorCount = static_cast<int>(sizeof(kInventors) / sizeof(kInventors[0]));

constexpr StaticQuest kPostGame[] = {
    {"pg_maze_enter", "Enter Maze of Tribulations", "Post-Game - SW Kirlsa", "Load Clear Data; take the once-blocked SW door in Kirlsa to the transporter.", "Clear Data Req.", "Bring the Ring of Disintegration: it clears obstacles and breaks boxes in the Maze."},
    {"pg_maze_f1", "Maze F1: Render", "Maze of Tribulations F1", "Defeat Render (HP 350,000).", "Weak: Fire", "Render drains Water. Chests: Helm of the Dark Eye, Shadow Phase Gun, 60,000 Fol."},
    {"pg_maze_f2", "Maze F2: Succubus", "Maze of Tribulations F2", "Solve the sliding blocks and defeat Succubus (HP 400,000).", "Half: Earth/Wind/Fire", "Chests: Robe of Deception, Reflecting Plate x2, Mystic Chain. Keep the Experimental Remedy for Puffy."},
    {"pg_maze_f3", "Maze F3: Santa & Basilisk King", "Maze of Tribulations F3", "Find Santa's shop; defeat Basilisk King (HP 79,365).", "Santa's Shop", "Basilisk King is immune to Earth and Wind. Santa's Boots 5M, Tri-Emblem 6,068,400 Fol."},
    {"pg_maze_f4", "Maze F4: Earth Dragon", "Maze of Tribulations F4", "Defeat ~10 glowing orbs, then Earth Dragon (HP 420,000).", "Drains Earth", "Half damage from Water, Wind, Fire. Chests: Efreet Cape, 61,000 Fol."},
    {"pg_maze_f5", "Maze F5: Puffy & Alei", "Maze of Tribulations F5", "Puffy's scene, then defeat Alei (HP 182,900).", "Drains Fire", "Alei drops the Secret Room Key. 122,000 Fol here. Half damage from Earth, Water, Wind."},
    {"pg_maze_f4_7", "Maze F6-7: Mighty Vox & Sootie", "Maze of Tribulations F6-7", "Defeat Mighty Vox (HP 455,000) and Sootie (HP 468,000).", "2 Bosses", "Vox is weak to Earth; drop his 1/1 Scale Bunny (slows you). Sootie evades: use Air Raid. Block puzzle: 162,000 Fol."},
    {"pg_gabriel", "Maze F8: Gabriel Celesta", "Maze of Tribulations F8", "Beat the F8 minibosses, then Gabriel Celesta (HP 1,000,000, Lv 114).", "Superboss!", "Save first. Amulet of Freedom vs Lightning Feather paralysis; stand at the edges for Dragon. Opens Sphere F101+."},
    {"pg_urssa_enter", "Enter Urssa Cave Temple", "Post-Game - Urssa Lava Caves", "Post-game entrance: the northeastern room of Crosell's lair.", "Maze clear req.", "Opens only after beating the Maze."},
    {"pg_urssa_boss", "Urssa Temple: Final Boss", "Urssa Cave Temple - north-most room", "Fayt a + Luther 3 after the solo ending; Fayt b after other endings.", "Boss", "Bosses and puzzles here are not verified."},
    {"pg_sphere_101", "Sphere 211: Unlock F101+", "Post-Game - South Gemity", "Beat Gabriel, then talk to the person by the south Gemity save transporter.", "Gabriel Req.", "You can skip straight to F101, but not higher. Floors cycle 8 layouts; cleared floors stay open."},
    {"pg_sph_101", "Sphere F101: Norton Redux", "Sphere 211 Floor 101", "Defeat Norton Redux (HP 500,000).", "Weak: Earth", "Drops Spirit of Lilith (100%)."},
    {"pg_sph_115", "Sphere F115: Enraged Crosell", "Sphere 211 Floor 115", "Defeat Enraged Crosell (HP 700,000).", "No weakness", "Drops Valorous Gauntlets (100%)."},
    {"pg_sph_126", "Sphere F126: Shadow Dragon", "Sphere 211 Floor 126", "Defeat Shadow Dragon (HP 1,000,000).", "Weak: Wind", "Drops Heavenly Spirit (100%)."},
    {"pg_sph_137", "Sphere F137: Vengeful Shelby", "Sphere 211 Floor 137", "Defeat Vengeful Shelby (HP 1,500,000).", "Weak: Fire", "Drops Death Bringers (100%)."},
    {"pg_sphere_110_150", "Sphere F147: Frenzied Biwig", "Sphere 211 Floor 147", "Defeat Frenzied Biwig (HP 2,000,000). Last boss of F101-150.", "Weak: Earth", "Drops Fangs of the Wicked (100%)."},
    {"pg_sph_159", "Sphere F159: Green Mojara", "Sphere 211 Floor 159", "Defeat Green Mojara (HP 2,500,000).", "Weak: Fire", "Drops Hybrid Helm (100%)."},
    {"pg_sph_170", "Sphere F170: Arch Demon", "Sphere 211 Floor 170", "Defeat Arch Demon (HP 3,000,000).", "No weakness", "Drops Dragoon Laser (100%)."},
    {"pg_sph_181", "Sphere F181: Azazer & Belzeber", "Sphere 211 Floor 181", "Defeat Angry Azazer and Raging Belzeber (HP 3,000,000).", "Fire / Earth", "Azazer is weak to Fire, Belzeber to Earth. Azazer drops Valorous Gauntlets (100%)."},
    {"pg_sph_192", "Sphere F192: Furious Berial", "Sphere 211 Floor 192", "Defeat Furious Berial (HP 3,000,000).", "Weak: Wind", "Drops Angelic Cape (100%)."},
    {"pg_sphere_160_200", "Sphere F200: Super Blair", "Sphere 211 Floor 200", "Defeat Super Blair (HP 4,000,000). Last boss of F151-200.", "No weakness", "Drops Levantine (100%)."},
    {"pg_lenneth", "Sphere F210: Lenneth", "Sphere 211 Floor 210", "Defeat Lenneth (HP 7,000,000, Lv 194).", "Superboss!", "Stun her Nibelung Valesti with EM bombs, then attack. Drops Valkyrie Garb (best female armor)."},
    {"pg_ethereal", "Sphere F211: Ethereal Queen", "Sphere 211 Floor 211", "Defeat the Ethereal Queen (HP 10,000,000, Lv 204) at the top.", "Ultimate Boss!", "Save stun bombs for Celestial Star; True Judgement is easy to interrupt. Basil for paralysis."},
};
constexpr int kPostGameCount = static_cast<int>(sizeof(kPostGame) / sizeof(kPostGame[0]));

// Persistent manual marks of the static tabs: id -> true (checked) / false (unchecked)
std::unordered_map<std::string, bool> g_marks;

// --- Which save is in play: seen on the memory card as the game reads or writes it ---
// Every Star Ocean 3 save (BASLUS-20488-000NN) starts with a plain header before its scrambled body: "2003-0819", then at 0x2C the
// words 0x80 and 0x21BF8, at 0x34 the slot number, at 0x38 the play time in seconds and at 0x40 the id of the map it was saved on
// (an index into the game's map name table; checked on 35 saves against their load screens). The load screen reads every header; a
// load reads one header and then the whole file (about 270 pages), a save writes it.
struct SaveInfo {
    bool valid = false;
    std::uint32_t slot = 0, map = 0, seconds = 0;
    unsigned seq = 0;  // goes up with every load or save seen
};
std::mutex g_save_lock;
SaveInfo g_save;  // under g_save_lock
struct Pending {
    bool on = false;
    std::uint32_t slot = 0, map = 0, seconds = 0;
    unsigned pages = 0;
} g_pending;  // the emulation thread's own
constexpr unsigned kLoadPages = 200;  // pages read after a header that make it a load (the file is ~270 pages; its icon only 66)

std::uint32_t le32(const std::uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
bool save_header(const std::uint8_t *d) { return std::memcmp(d, "2003-0819", 9) == 0 && le32(d + 0x2C) == 0x80u && le32(d + 0x30) == 0x21BF8u; }
void commit(const Pending &p, const char *what) {
    {
        std::lock_guard<std::mutex> hold(g_save_lock);
        g_save.valid = true;
        g_save.slot = p.slot;
        g_save.map = p.map;
        g_save.seconds = p.seconds;
        ++g_save.seq;
    }
    std::fprintf(stderr, "[quests] save %s: slot %u, map %u, play time %u:%02u\n", what, p.slot, p.map, p.seconds / 3600, p.seconds / 60 % 60);
}
void card_page(std::uint32_t, const std::uint8_t *d, bool written) {
    if (save_header(d)) {
        const Pending p{true, le32(d + 0x34), le32(d + 0x40), le32(d + 0x38), 0};
        if (written) {
            commit(p, "written");
            g_pending.on = false;
        } else {
            g_pending = p;
        }
        return;
    }
    if (!written && g_pending.on && ++g_pending.pages >= kLoadPages) {
        commit(g_pending, "loaded");
        g_pending.on = false;
    }
}

// --- Where the player stands in the story, per save slot: "story_slot<N>=<step>@<map>" in quests_progress.ini ---
// Checking a Main Story line says "done up to here" (unchecking: "I am here"); it holds for that slot while the save is on the same
// map, so a later save somewhere else goes back to the automatic guess.
struct StoryMark {
    int step = 0;
    std::uint32_t map = 0;
};
std::unordered_map<std::uint32_t, StoryMark> g_story;
bool g_loaded = false;
std::filesystem::path g_save_path;

int estimate_step(unsigned f) {
    if (f <= kAnchors[0].flags) return kAnchors[0].step;
    for (int i = 1; i < kAnchorCount; ++i)
        if (f <= kAnchors[i].flags) {
            const Anchor &a = kAnchors[i - 1], &b = kAnchors[i];
            return a.step + static_cast<int>(static_cast<long>(f - a.flags) * (b.step - a.step) / static_cast<long>(b.flags - a.flags));
        }
    return kAnchors[kAnchorCount - 1].step;
}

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
    if ((a == "aquar" && b == "aquio") || (a == "aquio" && b == "aquar")) return true;
    return a == b;
}

std::string live_map_name(bool &valid_so3_ram) {
    valid_so3_ram = (sjis_to_ascii(kMapTable, kMapEntry).rfind("Starting", 0) == 0);
    if (!valid_so3_ram) return {};
    const unsigned id = ps2::ld16(kMapIdAddr);
    if (id == 0 || id >= kMapCount) return {};
    return sjis_to_ascii(kMapTable + id * kMapEntry, kMapEntry);
}

// the disc being played: Disc 2 runs its own program (SLUS_208.91)
int current_disc() {
    std::string name = ps2::g_options.program_path;
    for (char &c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return name.find("SLUS_208.91") != std::string::npos ? 2 : 1;
}

// The story flag count only roughly follows the story (other unlocks, such as Battle Trophy collections copied onto a card, add to it),
// so it is kept inside the disc being played and only chooses among the steps of the map the player is on.
int live_story_step(unsigned flags, const std::string &map, int disc) {
    int lo = kStoryCount, hi = 1;
    for (const storyguide::Step &s : kStorySteps)
        if (s.disc == disc) lo = std::min(lo, s.step), hi = std::max(hi, s.step);
    if (lo > hi) lo = 1, hi = kStoryCount;
    const int est = std::clamp(estimate_step(flags), lo, hi);
    if (map.empty()) return est;
    int best = -1, best_d = 1 << 30;
    for (const storyguide::Step &s : kStorySteps) {
        if (s.disc != disc || !same_area(map, s.area)) continue;
        const int d = std::abs(s.step - est);
        if (d < best_d || (d == best_d && s.step > best)) best = s.step, best_d = d;
    }
    return best > 0 ? best : est;
}

std::string map_name_of(std::uint32_t id) {
    if (id == 0 || id >= kMapCount) return {};
    return sjis_to_ascii(kMapTable + id * kMapEntry, kMapEntry);
}

std::filesystem::path resolve_save_path() {
    if (!ps2::g_options.game_dir.empty()) return ps2::os::path(ps2::g_options.game_dir) / "quests_progress.ini";
    if (!ps2::g_options.program_path.empty()) return ps2::os::path(ps2::g_options.program_path).parent_path() / "quests_progress.ini";
    return std::filesystem::path("games") / "so3" / "quests_progress.ini";
}

void save_marks() {
    if (g_save_path.empty()) g_save_path = resolve_save_path();
    std::ofstream out(g_save_path, std::ios::trunc);
    if (!out) return;
    out << "# Star Ocean 3 Quest Checklist Progress (auto-saved)\n";
    std::vector<std::pair<std::string, bool>> sorted(g_marks.begin(), g_marks.end());
    std::sort(sorted.begin(), sorted.end());
    for (const auto &kv : sorted) out << kv.first << "=" << (kv.second ? "1" : "0") << "\n";
    std::vector<std::pair<std::uint32_t, StoryMark>> story(g_story.begin(), g_story.end());
    std::sort(story.begin(), story.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &kv : story) out << "story_slot" << kv.first << "=" << kv.second.step << "@" << kv.second.map << "\n";
}

void ensure_loaded() {
    if (g_loaded) return;
    g_loaded = true;
    g_save_path = resolve_save_path();
    std::ifstream in(g_save_path);
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        if (k.rfind("story_slot", 0) == 0) {
            StoryMark m;
            unsigned slot = 0, map = 0;
            if (std::sscanf(k.c_str() + 10, "%u", &slot) == 1 && std::sscanf(v.c_str(), "%d@%u", &m.step, &map) == 2) {
                m.map = map;
                g_story[slot] = m;
            }
            continue;
        }
        // the old per-line Main Story marks held for every save at once; the main story now follows the save that is loaded
        if (k.rfind("story_", 0) == 0) continue;
        if (!k.empty()) g_marks[k] = (v == "1" || v == "true");
    }
}

TabView build_static_tab(const char *name, const StaticQuest *list, int count) {
    TabView tv;
    tv.total_count = count;
    tv.rows.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const StaticQuest &q = list[i];
        const auto it = g_marks.find(q.id);
        const bool done = (it != g_marks.end()) ? it->second : false;
        if (done) ++tv.done_count;
        tv.rows.push_back({q.id, q.title, q.where, q.objective, q.extra, q.tip, done, false});
    }
    char hdr[128];
    std::snprintf(hdr, sizeof hdr, "%s  (%d/%d done)", name, tv.done_count, tv.total_count);
    tv.header = hdr;
    return tv;
}

// where the story stands now: the step (kStoryCount + 1 once the game is cleared), the map, and what that rests on
struct Where {
    bool valid_ram = false, marked = false;
    std::string map;
    int step = 1;
};
Where where_now() {
    Where w;
    w.map = live_map_name(w.valid_ram);
    SaveInfo save;
    {
        std::lock_guard<std::mutex> hold(g_save_lock);
        save = g_save;
    }
    // the save's own map first: the live map id address (kMapIdAddr) reads 0 on the saves checked so far
    if (w.valid_ram && save.valid) {
        if (const std::string m = map_name_of(save.map); !m.empty()) w.map = m;
    }
    const unsigned flags = w.valid_ram ? storyguide::story_counter() : 0u;
    if (w.valid_ram) w.step = live_story_step(flags, w.map, current_disc());
    if (const auto it = g_story.find(save.valid ? save.slot : 0u); it != g_story.end() && (!save.valid || it->second.map == save.map)) {
        w.step = std::clamp(it->second.step, 1, kStoryCount + 1);
        w.marked = true;
    }
    return w;
}

}  // namespace

int story_step(std::string &map) {
    ensure_loaded();
    const Where w = where_now();
    map = w.map;
    return w.valid_ram || w.marked ? w.step : 0;
}

bool enabled() {
    std::string name = ps2::g_options.program_path;
    if (const std::size_t cut = name.find_last_of("\\/:"); cut != std::string::npos) name.erase(0, cut + 1);
    if (const std::size_t semi = name.find(';'); semi != std::string::npos) name.erase(semi);
    for (char &c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return name == "SLUS_204.88" || name == "SLUS_208.91";
}

void init() {
    g_loaded = false;
    g_marks.clear();
    g_story.clear();
    ensure_loaded();
    if (enabled()) ps2::set_card_page_watch(&card_page);
}

int tab_count() { return 4; }

const char *tab_name(int tab) {
    switch (tab) {
    case 0: return "Main Story";
    case 1: return "Side Quests";
    case 2: return "Inventors";
    case 3: return "Post-Game";
    default: return "Quests";
    }
}

TabView view(int tab) {
    ensure_loaded();
    if (tab == 1) return build_static_tab("Side Quests & Party", kSideQuests, kSideQuestCount);
    if (tab == 2) return build_static_tab("Recruitable Inventors", kInventors, kInventorCount);
    if (tab == 3) return build_static_tab("Post-Game Dungeons", kPostGame, kPostGameCount);

    // Tab 0: Main Story: where the loaded save stands (its map, the disc being played, the story flags), or where the player said
    TabView tv;
    tv.total_count = kStoryCount;
    const Where w = where_now();
    const bool valid_ram = w.valid_ram, marked = w.marked;
    const std::string &map = w.map;
    const int cur_step = w.step;
    const bool cleared = cur_step > kStoryCount;
    tv.current_index = std::clamp(cur_step - 1, 0, kStoryCount - 1);

    tv.rows.reserve(static_cast<std::size_t>(kStoryCount));
    for (int i = 0; i < kStoryCount; ++i) {
        const storyguide::Step &s = kStorySteps[i];
        char idbuf[24];
        std::snprintf(idbuf, sizeof idbuf, "story_%02d", s.step);
        const bool done = (valid_ram || marked) && s.step < cur_step;
        if (done) ++tv.done_count;
        char tbuf[128];
        std::snprintf(tbuf, sizeof tbuf, "%02d. [D%d] %s", s.step, s.disc, s.area);
        char wbuf[128];
        std::snprintf(wbuf, sizeof wbuf, "Disc %d - %s / %s", s.disc, s.planet, s.area);
        std::string extra = (s.boss && *s.boss) ? (std::string("Boss: ") + s.boss) : "";
        tv.rows.push_back({idbuf, tbuf, wbuf, s.objective ? s.objective : "", extra, s.notes ? s.notes : "", done,
                           (valid_ram || marked) && !cleared && s.step == cur_step, bullets(s.walkthrough), bullets(s.boss_tips),
                           bullets(s.missables), bullets(s.treasure), bullets(s.pas)});
    }

    char hdr[160];
    if (valid_ram || marked) {
        std::snprintf(hdr, sizeof hdr, "Main Story (%d/%d)  Now: %s", tv.done_count, tv.total_count, map.empty() ? "-" : map.c_str());
    } else {
        std::snprintf(hdr, sizeof hdr, "Main Story (%d/%d)  (load a save to auto-track)", tv.done_count, tv.total_count);
    }
    tv.header = hdr;
    return tv;
}

std::string toggle(int tab, int index) {
    TabView tv = view(tab);
    if (index < 0 || index >= static_cast<int>(tv.rows.size())) return {};
    const Row &r = tv.rows[static_cast<std::size_t>(index)];
    const bool next = !r.done;
    if (tab == 0) {
        // the main story is a line: checking a step marks everything up to it done, unchecking makes it the current one
        SaveInfo save;
        {
            std::lock_guard<std::mutex> hold(g_save_lock);
            save = g_save;
        }
        g_story[save.valid ? save.slot : 0u] = StoryMark{next ? index + 2 : index + 1, save.valid ? save.map : 0u};
        save_marks();
        return std::string(next ? "Done up to: " : "Now at: ") + r.title;
    }
    g_marks[r.id] = next;
    save_marks();
    return std::string(next ? "Checked: " : "Unchecked: ") + r.title;
}

}  // namespace ps2::so3_quests
