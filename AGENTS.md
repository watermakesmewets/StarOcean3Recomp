# Star Ocean: Till the End of Time (SO3) — Native PC Remaster Agent Guide

> Read this first before editing, building, or benchmarking anything in this workspace.

---

## 1. Repository & Directory Map

| Path | Role | Git Repo / Branch |
| :--- | :--- | :--- |
| `D:\Emulator\ps2-native-recomp\wt\so3-int` | Active engine & runtime worktree (`ps2run.exe`, GS/GPU/WGSL/EE-live) | `so3/integration` |
| `D:\Emulator\ps2-native-recomp\games\so3\launcher-rs` | Native Rust launcher (`StarOcean3.exe`) | `master` (local git repo) |
| `D:\Emulator\ps2-native-recomp\games\so3\` | Game assets, saves, HD packs, logs, states, plans | **Gitignored** (`/games/` in `.gitignore`) |

---

## 2. 4× HD Texture & Font Packs (Not in Git — Live on Disk)

All HD packs live under `D:\Emulator\ps2-native-recomp\games\so3\` and are wired automatically by `StarOcean3.exe` (`launcher-rs/src/main.rs`):

- **4× FIS HD Pack (3,722 world/character textures):**
  - Unpacked folder: `D:\Emulator\ps2-native-recomp\games\so3\fis-hd` (`3,725` files: `S00000.png`–`S03721.png` + `sources.tsv`, `indices.bin`, `palettes.bin`)
  - Env var: `PS2_FIS_HD=D:\Emulator\ps2-native-recomp\games\so3\fis-hd` (**use the unpacked folder**, NOT the `.zip` archives!)
  - **Read-Only Backup (DO NOT MODIFY OR UNLOCK):** `D:\Emulator\ps2-native-recomp\games\so3\hd-src\out\so3-hd-pack.zip` (`1.64 GB`, Read-Only)
  - 1× Source Backup: `D:\Emulator\ps2-native-recomp\games\so3\hd-src\out\so3-fis-src.zip`
  - **Palette variants:** SO3 re-tints many palettized textures (area tint, lighting) through other CLUTs. On a colour miss, `fismatch` (`runtime/src/gs/gs.cpp`) searches by raw palette indices (`find_idx`) and the 4x image is re-tinted (`gpu::FisTint`, `tint_words()` in `gpu.cpp`). `PS2_FIS_DEBUG=1` logs `[fis-miss]` diagnostics and an index-search self-check.
- **4× Extra Pack (textures that are NOT FIS images on the disc, e.g. field ground):**
  - Folder: `D:\Emulator\ps2-native-recomp\games\so3\extra-hd` (`extra.tsv` + 4x PNGs); env var `PS2_EXTRA_HD=...` (launcher sets it with `hd_textures = 1`).
  - Keyed by **shape** (colours renamed by first appearance, row-major), so one upscale serves every palette variant; re-tinted on load.
  - To add more: capture a playtest (`capture = 1` / `Playtest-Capture.cmd`; captures skip textures already HD), then `games\so3\plan\tools\extrapack.ps1 -Dir games\so3\capture -List <names.txt> -Out <dir>` groups them by shape (`shapes.tsv`), upscale one per shape with `tools\uipack.py <dump_dir> games\so3\extra-hd <realesrgan_dir> <work_dir> <png...>`, and append `hash, w, h, png, colours` (the first 5 `shapes.tsv` columns) to `extra-hd\extra.tsv`. Skip blank/streaming sheets (1-2 colours) and logo strips.
- **4× UI Texture Pack (Menus, Battle HUD, Results, Portraits):**
  - Folder: `D:\Emulator\ps2-native-recomp\games\so3\ui-pack` (`55+` PNGs + `textures_index.tsv`)
  - Env vars: `PS2_TEX_OVERRIDES=D:\Emulator\ps2-native-recomp\games\so3\ui-pack` and `PS2_TEX_OVERRIDE_ALL=1`
- **4× HD Vector Font Atlas:**
  - Folder: `D:\Emulator\ps2-native-recomp\games\so3\font-hd` (`cells.tsv`, `glyphs4x.cov`)
  - Env var: `PS2_HD_FONT=D:\Emulator\ps2-native-recomp\games\so3\font-hd`
  - Per-cell shape + ink-box verification in `runtime/src/gs/gs.cpp` (`hdfont`) ensures context-swapped SO3 header glyphs (e.g. Main Menu `Lv/Next/HP/MP`) are never overwritten with wrong letters.
- **480p Progressive Scan Patch:**
  - `D:\Emulator\ps2-native-recomp\games\so3\patches\progressive_480p.patch` (passed via `--patches`)
- **Cached Live Overlays (`ee-live`):**
  - `D:\Emulator\ps2-native-recomp\games\so3\ee-live\` (precompiled `-O1` overlay DLLs including Battle Engine `001DD380_15FB3E82`)
- **Local 4× AI Upscaler (for newly captured missing 480p UI sheets in `games\so3\capture\`):**
  - `D:\Emulator\tools-dl\realesrgan\app\realesrgan-ncnn-vulkan.exe -n realesrgan-x4plus-anime -s 4` (models in `D:\Emulator\tools-dl\realesrgan\app\models`)

---

## 3. Standard Runtime Settings & Capture Tools

- **Default Backend & Render Settings (`games\so3\launcher.ini`):**
  - `PS2_GPU_BACKEND=vulkan`, `PS2_SCALE=4` (`2560×1792`), `PS2_ANISO=16`, `PS2_SHARPEN=0.6`, `PS2_SHARP_2D=2`, `PS2_LOOK=sharp`
  - `PS2_GPU_SUBMIT_THREAD=1`, `PS2_TILE_THREAD=1`, `PS2_TILE=16`, `PS2_DEPTH_TRIP=1`, `PS2_EE_LIVE_OPT=-O1`
- **All-in-One Playtest Telemetry + Compressed Texture Capture:**
  - `D:\Emulator\ps2-native-recomp\games\so3\Playtest-Capture.cmd` (runs `plan\playtest-capture.ps1`)
  - Sets `PS2_GPU_WGPU_TIME=300` (5s interval — never `1`), `PS2_TEX_PROFILE=1`, `PS2_TEX_DUMP=games\so3\capture`, `PS2_TEX_DUMP_MAX_MB=256`.
  - Auto-generates `games\so3\logs\playtest_<timestamp>_report.md` on exit.

---

## 4. Build, Verify & Safety Rules

1. **Never rebuild while the game is open:** Check `Get-Process ps2run,StarOcean3 -ErrorAction SilentlyContinue` first.
   The owner plays on this same PC: run builds, test runs and upscales one at a time at BelowNormal priority (`-j2` builds), and ask before GPU-heavy batches.
2. **Build commands (PowerShell 5.1 — use `; if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }`, not `&&`):**
   ```powershell
   ninja -C "D:\Emulator\ps2-native-recomp\wt\so3-int\build\runtime-native-1220230508" -j4 ps2runtime
   ninja -C "D:\Emulator\ps2-native-recomp\wt\so3-int\build\native-so3" -j4 ps2run
   cargo build --release --manifest-path "D:\Emulator\ps2-native-recomp\games\so3\launcher-rs\Cargo.toml"
   Copy-Item -Force "D:\Emulator\ps2-native-recomp\games\so3\launcher-rs\target\release\StarOcean3.exe" "D:\Emulator\ps2-native-recomp\games\so3\StarOcean3.exe"
   ```
3. **Checksum & Integrity Verification (run after every intentional rebuild):**
   ```powershell
   powershell -ExecutionPolicy Bypass -File "D:\Emulator\ps2-native-recomp\games\so3\plan\verify-checksums.ps1"
   ```
4. **Never touch `so3-hd-pack.zip` Read-Only lock or PCSX2 memory cards.**
5. **CLI note for `ps2run.exe`:** Run with `cwd = D:\Emulator\ps2-native-recomp\wt\so3-int`, `--disc D:\Emulator\ps2-native-recomp\games\so3\disc.iso --game-dir D:\Emulator\ps2-native-recomp\games\so3 --memcard D:\Emulator\ps2-native-recomp\games\so3\play-card.ps2`. For `--load-state <file>` tests, `--frames N` is an absolute frame number (so pass `state_frame + delta`).
