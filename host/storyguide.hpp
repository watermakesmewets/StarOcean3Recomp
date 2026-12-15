#pragma once

// The story guide (End key): a panel over the game picture that tells where Fayt is in the main story of Star Ocean:
// Till the End of Time and what to do next. It reads the game's own story counter from EE memory every time it is
// drawn, so it follows whatever save is loaded and moves on as the story does. The game keeps running underneath.
// The steps come from docs/story_guide.tsv (compiled in, tools/gen_story_guide.py). Only for SO3 (US, SLUS-20488/20489):
// for any other game the counter address means nothing, so the guide stays off unless the counter looks sane.

#include <string>
#include <vector>

namespace storyguide {

struct Step {
    int step, disc;
    const char *planet, *area, *objective, *boss, *notes;
    // the walkthrough, boss tips, missable items, treasure/shops and Private Actions: bullets joined by " | " (may be empty)
    const char *walkthrough, *boss_tips, *missables, *treasure, *pas;
};

// The lines of the panel for the current game state (title first). Empty when the game is not SO3 / not in play yet.
std::vector<std::string> lines();
// The raw counters (for the log line and the README's calibration notes).
unsigned story_counter();
unsigned event_counter();
// The heads-up after the story moves on by a step or two (polled about once a second): the panel's lines (title first) when a new
// step has just begun, else empty. The first step seen after a start or a load only sets the mark; a bigger jump (a loaded save) too.
// PS2_STORY_HEADSUP=0 turns it off.
std::vector<std::string> heads_up();
// PS2_STORY_LOG=1: prints a line whenever the counters change (players can send these to refine the step table).
void log_changes();

}  // namespace storyguide
