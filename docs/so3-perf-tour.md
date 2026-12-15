# SO3 speed runs and the save tour (XiaoXiao, 2026-11-28)

Two scripts for measuring and play-testing Star Ocean 3 without anyone at the keyboard, plus what they found on a second PC
(Ryzen 7 9800X3D, RTX 5090 driver 616.92, 96 GB, Windows 11). The fixes that came out of it are already on `main`:
`6082d36` (loaded programs translated by code island; module checks frozen during a stop) and `eca8792` (HD override queue bound,
on top of composing overrides off the render thread). `PS2_WINDOW_HIDDEN=1` is PR #1. The full night's report with every log is on
the NAS: `so3-handoff-package-v2/perf-xiaoxiao/REPORT.md`.

## scripts/so3_perf_run.py: one scripted scene, every frame timed

```
python scripts/so3_perf_run.py NAME --state save4_loaded.state --from-frame 5590 --frames 12600 --presses-file right_presses.txt
```

- Starts `build/native-so3/ps2run.exe` the way the launcher does (Vulkan, scale 4, sharpen 0.6, aniso 16, sharp 2D 2, look sharp,
  MAD, the speed switches `PS2_GPU_SUBMIT_THREAD=1 PS2_TILE_THREAD=1 PS2_TILE=16 PS2_DEPTH_TRIP=1 PS2_EE_LIVE_OPT=-O1`, HD packs from `games/so3`; `--no-hd`, `--scale`, `--backend`, `--env K=V` to change), `--rtc 1100000000` so encounters
  repeat, `--load-state` + `--press` from a presses file (`--press f:button[:frames]` tokens).
- **Hidden by default** (`PS2_WINDOW_HIDDEN=1`, needs PR #1); `--show` for the real fullscreen window. Hidden and shown measured
  the same (59.8 vs 59.5 fps on the scene below).
- Writes `games/so3/perf/NAME.framelog` (`PS2_FRAME_LOG`: per frame wall ms, CPU ms, wait for the window thread, wait for sound,
  shapes, interpreted VU calls, audio queue), `NAME.log`, and `NAME.json`: avg fps, median / p99 / p99.9 / max ms, frames over
  20 / 33 / 50 / 100 ms, seconds below 58 and 50 fps, the 10 worst seconds and 15 worst frames (with their CPU and wait split).
- The first 120 frames after a state loads are left out (state restore, window creation).
- `SO3_GAME_DIR` points at another game folder.

Read a frame's columns before blaming the game: a slow frame with `wait_win` close to its length is the render thread; with CPU
high and `wait_win` 0 it is the emulation side; `interp` > 0 means VU programs still run in the interpreter.

**Reference scene** (measured before the speed switches were added to the script, i.e. without them; save No.4 Bequerel Mountain Path, walk right, random battle, results; frames 5712 to 12600, 117 s):

| Build | avg fps | p99 ms | > 33 ms | > 50 ms | > 100 ms | interpreted VU |
|---|---|---|---|---|---|---|
| nothing cached on this PC | 58.17 | 34.9 | 74 | 30 | 5 | 64,610 |
| second run (VU cached) | 59.54 | 19.3 | 18 | 5 | 2 | 0 |
| recorded VU programs compiled in | 59.91 | 16.8 | 5 | 2 | 0 | 0 |

The HD override change was A/B-tested on frames 5590 to 7400 (`PS2_FIS_COMPOSE_SYNC=1` = old path): the old path hitched at
5641 (121 ms), 5780 and 7171; the new path did not. A clean full-scene number with it is still owed: another game was using the
GPU on that PC for the rest of the night.

## scripts/so3_tour.py: a play tour over many saves

```
python scripts/so3_tour.py --jobs 3              # all saves
python scripts/so3_tour.py --names 5282,13286 --redo --flip <name>   # some again; --flip boots the other disc
```

Input: one-save memory cards in `games/so3/saves_online/cards/` (`SO3_SAVES_DIR`), and a `results.json` beside them with each
card's key, location (`where`, the save's own text) and story counter. The 33 GameFAQs saves used here are on the NAS
(`so3-handoff-package-v2/saves/community-saves`, packed onto 7 cards; `perf-xiaoxiao/tools/probe_online_saves.py` on the NAS made the
one-save cards and results.json).

Each run: boot headless (`PS2_EE_LIVE=1`, VU recording on), title -> Continue -> load the save -> "Load Successful" -> Battle
Trophies prompt -> 7,200 frames of walking in a cycle with a confirm every third step. Below-normal priority, about one core each.
Out per save in `games/so3/tour/`: the log (written as it runs, so a killed run keeps it), a save state at frame 3400, a 4x4
contact sheet of the last 16 frames, and `report.json` (exit, wall time, counts of `missing code`, `[crash]`, `unknown opcode`...).
Point `PS2_EE_LIVE` at an empty folder for a fresh-PC tour; that is the test the code-island change still wants over all areas.

Menu facts the script depends on (each cost a whole tour to find):
- after "Load Successful", a save from a card without Battle Trophy data asks "No Battle Trophies data ... continue?" with the
  cursor on **No**, and **Yes is to the left** (Up does nothing; a confirm on No opens the slot list and loops);
- post-game saves can sit in disc-1 towns and still be disc-2 saves ("Please insert DISC 2"): disc is chosen by location, `--flip`
  for the exceptions.

## What the tour found (33 saves, both discs)

- 25 runs completed with gameplay: Aquios, Arena, Arias, Castle Aquaria, Evacuation Corridor (3), Gemity, Kirlsa, Norton's Hideout,
  Peterny (2), Ruins of Barr, Sphere Company, Spiral Tower (2), Surferio (2), the Aquaelie, the Diplo (2), the Radish,
  Urssa Temple (2), Whipple.
- **0 crashes, 0 `missing code`, 0 unknown opcodes** in any log.
- 5 runs hit the 40/50-minute limit (Spiral Tower 2, Sphere Company 2, Peterny disc 2): live-translation stops in fights, up to
  2,919 s waited in one run. Cause and fix: `6082d36`. Spiral Tower save `5282`, frames 3400 to 6600, empty cache: 5 stops / 11 s
  waited with it, 106 stops / 851 s with `PS2_EE_LIVE_ISLANDS=0`. The other four were not run again after the fix.
- 3 saves never leave the menus after loading: GameFAQs `12276` (Ruins of Barr), `17552` and `17553` (Peterny). Not looked into.
- No rendering fault confirmed. A helper agent flagged Sphere Company "black room" / "white battle background" (a room fade and an
  attack flash: the results screen right after renders right) and Evacuation Corridor, where the scene ends at a straight vertical
  edge on one side and both screen edges are brighter than the middle. I read the corridor as the room model ending and the game's
  translucent area map; **not compared with PCSX2**, worth a look if someone has it set up.
- The tours added 50 VU1 + 6 VU0 recordings of programs the build did not have (192 + 30 files in all; 308 programs after `vurecomp`). The recordings
  are game data, so they are on the NAS (`perf-xiaoxiao/vu-recordings/`), not here: copy into `games/so3/vu1` / `vu0` and run
  step 5 of `scripts/port.sh`.

## Still open

- First visit of an area on a PC whose build has not baked the overlays (P-04 is done on the owner's PC by a `port.sh` rebuild;
  every other PC needs the same rebuild after capturing): a few seconds per code island.
- A clean full-scene speed number for current `main`.

## scripts/mute_guard.py

`python scripts/mute_guard.py [seconds]` mutes `ps2run.exe` in the Windows volume mixer (per-app mute; the game still makes its
sound, and nothing else on the PC is touched) for test runs at night. Needs `pip install pycaw`.
