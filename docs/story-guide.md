# Story guide (End key)

Press **End** in the game window to show or hide a panel over the picture that tells you where you are in
the main story of Star Ocean: Till the End of Time and what to do next. The game keeps running while it is up.

What the panel shows:
- `Location: <map>   Story flags: N`: the map you are on (the game's own map name) and how many story event
  flags are set, both read live from memory. The panel refreshes about twice a second and follows any loaded save.
- `Done`: the step you most likely just finished.
- `NOW n/85`: the current step (planet, area, what to do, boss, a tip).
- `NEXT`: the two steps after it.
- After the ending (clear data) it says the main story is done and lists the optional content.

`(approx.)` means the map didn't match a step near the flag estimate (a side trip, or a place the step list
doesn't name), so the step is the estimate from the flag count alone. Look one step up or down.

## Options
- `PS2_STORY_GUIDE=1`: the panel is open from the start (End still hides it).
- `PS2_STORY_LOG=1`: prints `[story] flags N scenario S map "..." -> step K` whenever they change.

## How it works (researched, not guessed)
- Step list: `docs/story_guide.tsv`, 85 main-story steps built from one GameFAQs walkthrough (FAQ 32229) and
  cross-checked line by line against a second (FAQ 34481): 47 corrections, see `docs/story_guide_review.md`.
  `python tools/gen_story_guide.py` compiles it into `host/story_guide_data.inc`.
- Memory (US SLUS-20488/20489, same addresses on both discs), found by loading 33 community saves from
  GameFAQs (every format: PSV/MAX/CBS/SPS) plus the user's 3 saves and comparing EE memory
  (`tools/probe_online_saves.py`, `tools/story_flag_search.py`, `tools/map_id_search.py`):
  - `0x0054F600..0x0054FC80`: story event flag bits. Their count only grows as the story moves on, for every
    player tested: 113-116 Evacuation Corridor, 193 Whipple, 380/418 Kirlsa, 642 Bequerel Mt Path, 653 Arias,
    1250 Peterny, 1391 Surferio, 1632 Castle Aquaria, 1735 Diplo (disc 2), 2092 Aquaelie, 2179 Gemity,
    2222 Sphere Company, 2398 Spiral Tower, 2625-2630 after the ending.
  - `0x0055ED74` (u16): current map id; `0x0030EF70`: the game's map name table (0x24 bytes per map, Shift-JIS
    full-width, 1291 maps). Verified on 14 loaded saves on disc 1 and a disc 2 boot (Gemity).
  - `0x0062C884` (low 16 bits): a scenario counter. It also rises with the story but differs a lot between
    players (optional scenes), so it is only logged.
- The step is the flag-count estimate (interpolated between the measured points in `kAnchors`,
  `host/storyguide.cpp`), snapped to the nearest step whose area matches the current map (within 12 steps).
  Offline check over all saves: every save whose map was loaded lands on the step matching its location.

## Making it more exact
Send `PS2_STORY_LOG=1` lines with where you were; each confirmed point becomes another `kAnchors` entry.

## Code
`host/storyguide.{hpp,cpp}` (counters, mapping, panel lines), `host/quickmenu.cpp` (`Menu::draw_lines`, the
panel, reusing the quick menu's built-in font), `host/window.cpp` (End key, refresh, `PS2_STORY_GUIDE`).
Tested windowed on this build: End toggles the panel, save No.4 shows step 19/85 "Bequerel Mountain Path" (next: Arias);
the panel covers about a quarter of the picture at 2560x1440.
