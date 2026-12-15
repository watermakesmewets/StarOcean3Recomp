# Control port

`ps2run ... --control 8765` (or `PS2_CONTROL_PORT=8765`) opens a TCP port on **127.0.0.1 only**. A program uses it to play the game. The SO3 ML player (`games/so3/ml-play`) works through it, with no virtual-pad driver, no window focus and no `--frames-dir`. (`--frames-dir` would move the game onto the window thread and change its speed.)

Every command is one line of text, and every reply is one line starting with `ok` or `err`. `snap` sends the pixels after its reply line.

| Command | Reply | Meaning |
|---|---|---|
| `ping` | `ok pong` | |
| `status` | `ok frame=N fps=F pictures=P` | frame counter; emulated frames/s and pictures presented/s over the last second |
| `press <btn[+btn]> [ms=100]` | `ok` | hold those buttons for that long (counted in game frames, 60/s) |
| `hold <btn[+btn]>` | `ok` | hold until released |
| `release <btn[+btn]\|all>` | `ok` | let go |
| `stick <l\|r> <x> <y> [ms]` | `ok` | tilt a stick, x/y from -1 to 1 (y -1 = up); no ms = until the next `stick`; `0 0` = let go |
| `key <save\|load\|report>` | `ok` | F5 quick save / F8 quick load / F9 problem report (served at the next safe point) |
| `wait <frames>` | `ok frame=N` | returns after that many more game frames (max 600, 20 s) |
| `snap [width=640]` | `ok W H BYTES` + BYTES of raw RGB | the picture on the screen, box-scaled to that width |
| `pause` | `ok frame=N` | stand still (once the frame's picture is kept: a frame or two later); `snap` then returns that picture |
| `resume` | `ok` | run on |
| `step <n>` | `ok frame=N` | while paused: run n frames, then stand still again |
| `peek <hex addr> <n>` | `ok <hex bytes>` | EE RAM, n up to 4096 |
| `dump <hex addr> <n>` | `ok N` + N raw bytes | EE RAM, up to all 32 MiB (about 0.16 s): RAM searches |

**Buttons:** `select l3 r3 start up right down left l2 r2 l1 r1 triangle circle cross square`.

**Behaviour:**
- While the port holds something, it overrides the pad. When it lets go, the player's own keyboard or controller works again.
- A client that disconnects lets go of everything and resumes a paused game.
- `key` while paused runs 4 frames so the request is served at its safe point.
- `snap` requests are served one at a time (two clients share no present).
- The picture is taken on the drawing thread at its next present, the same way as the F9 report picture. That's up to a frame away.

**Code:** `runtime/src/control.cpp`. Hooks: `control::frame_tick()` runs in the vblank after `apply_presses()`, and `control::on_present()` runs in `render_pending`.
