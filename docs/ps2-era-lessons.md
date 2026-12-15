# PS2-era lessons for native ports (learned on Star Ocean 3, 2026-11)

Things that make a PS2 game look or feel "PS2-era" on a PC, why they happen, and how we found and fixed them. Read this before
starting the next game; each item cost hours the first time.

## 1. Picture: lines, shake and blur come from the TV signal, not the art

PS2 games were made for a 480i CRT. Many draw **half-height fields** (every other line) and rely on the TV to blend them.
On a PC monitor, at 2x-4x resolution, that shows up as:

| What you see | Usual cause | How to tell | Fix |
| --- | --- | --- | --- |
| Thin dark horizontal lines on moving things ("scanlines", "PS2 filter" look) | Two fields from different moments woven together (combing), or the game's own half-line "deflicker"/blur pass blown up 4x | Lines appear only in motion; a still screenshot of the same spot is clean. Compare `PS2_DEINTERLACE=mad/blend/bob` and the 480p patch on/off | Use the game's progressive mode (below); otherwise a motion-adaptive de-interlacer that blends where pixels move |
| Whole screen shakes on still menus | De-interlacer flips its mode (weave vs. hold one field) every frame; the two are half a line apart | Grab 16 frames in a row and compare: alternating large/small frame differences | Make the decision sticky (change only after N frames agree, with hysteresis) |
| Doubled/smeared text | Weaving two fields of the **same** parity after skipped presents | Text looks double on still screens | Track each history slot's field parity; weave only with the newest opposite-parity field |
| Everything soft | Field blending or the console's bilinear filter emulated at 1x | Compare with a progressive capture | Render at 2x-4x and keep the console's filter **width** (one console texel each way) on the inner grid |

**Progressive scan first.** Many PS2 games (SO3 included) have a hidden or official 480p mode (`SetGsCrt interlace 0 mode 0x50`).
Forcing it (SO3: `games/so3/patches/progressive_480p.patch`, one word) removes field rendering at the source: full 448-line frames,
no de-interlacer needed. Check `0/224` duplicated row pairs to confirm it is real progressive geometry.

**When you change the sampling filter of upscaled render targets** (`gs.wgsl sample_scaled`), A/B it with
`PS2_GS_SHADER=<old gs.wgsl>` at the same frame (headless `--frame-at`); a narrower filter than the console's can show the
previous frame's fine stripes as crisp lines.

## 2. Timing: 480p is not 480i with a different picture

- HBLANK rate depends on the CRT mode: 480i/NTSC 525 lines per frame of 2 fields (15.734 kHz), **480p 525 lines per frame**
  (31.468 kHz), 576p 625, 720p 750, 1080i 1125/2 per field. VBlank lasts 22 lines in 480i, about 45 in 480p/576p.
  Getting this wrong made SO3's movies run at 19.98 fps in 480p (audio gaps). (`system.cpp hblank_cycles()`, `hw.cpp`)
- Re-anchor HBLANK-clocked EE timers when the game switches CRT mode, or counts jump.

## 3. DMA: writes to a running channel

On the EE DMAC, writing `Dn_CHCR` while `STR=1` changes only `STR`. SO3's movie player (`viBufPause`) reads the channel's TAG back
after pausing ch4 (toIPU); clobbering it ended the chain and the **opening movie stayed black after frame 1**. Symptom in logs:
`[ipu] ... 2:1120` (exactly one 640x448 picture of BDEC macroblocks) in every session.

## 4. Loading: measure before blaming the disc

- The runtime reads the disc at console drive speed (0.4 ms + 0.25 ms per 2 KB sector, about 8 MB/s). Some loads are paced by the
  game itself (SO3's save → field load is 140 frames at 1x and at 8x disc speed), others by data size (a whole town).
  Test with a faster read path **on the exact load** before keeping one.
- A long pause the first time an area is entered is usually **live code translation** (`[ee-live] switched in ...`): bake the
  captured overlays into the static build (`scripts/port.sh <game> <iso> --native-only --no-explore`) and verify with
  `PS2_EE_LIVE=0 PS2_VU_LIVE=0` (0 missing code).
- Test runs must use the same speed switches as the player's launcher (submit thread, tile thread, depth probes): without them
  SO3 dropped to 12-34 fps in a scripted walk that runs at 60 with them. Windows also slows a window that is behind others:
  `[hitch] waiting for the next screen picture` with 0 CPU in a test is not the game.

## 5. HD textures

- PS2 games **re-tint palettized textures** (area light, time of day, animated ground): the same 16/256-colour image arrives under
  dozens of palettes (SO3: one ground texture in 269 palettes in 10 minutes). Match by **raw palette indices**, not colours, and
  re-colour the 4x image per palette using the **texel's real palette entry** (choosing an entry by nearest colour paints
  blotches when a palette has near-equal colours). Build re-tints off the render thread and keep the previous palette's HD image on
  screen meanwhile, or it flickers HD/1x.
- Disc extraction of one image format (SO3: FIS records) misses textures stored in other formats (field ground). Capture misses in
  play (`PS2_TEX_DUMP`), group them by **shape** (colours renamed by first appearance) so every palette variant is one upscale.
- Upscaler choice matters: the anime model is right for menus, portraits, logos and clean painted art; it turns natural grain
  (dirt, rock, gravel) into flat blobs. Use the general model (`realesrgan-x4plus`) for natural textures, and compare in game
  against the original before shipping.
- Fonts are usually palette sheets that change per text colour: rebuild the glyphs from a real typeface at 4x and generate each
  colour's sheet at runtime (in the background), rather than upscaling the bitmap font.
- **Check the extractor against the game before any upscale.** Many PS2 games upload 4-bit textures as 32-bit data and read the same
  memory back as PSMT4 ("swizzled" images). An extractor that copies that GS layout must count PSMT4 addresses in **nibbles**: a
  page is 8 KiB = 16,384 nibbles. SO3's extractor used 8,192, so pages overlapped. Every sheet larger than one page (128 x 128) came
  out with its tiles scrambled, and 1,874 textures were upscaled from jumbled images that never matched in game. One-page textures
  were fine, which hid the bug. Test: dump a texture as the game draws it (`PS2_TEX_DUMP`) and compare it texel for texel with the
  extractor's 1x image (it must be 100% equal), for at least one texture wider *and* one taller than a page.
- When a sheet only partly matches a pack source at the same place (20-50% of texels), suspect the decoder's page/block order
  before assuming the game builds the sheet from pieces.

## 6. Game-specific hooks in a shared engine

Hooks that read or write a game's RAM (SO3's voice hook) are called from the shared window code for every game. Gate them on the
running program (`g_options.program_path` file name, e.g. `SLUS_204.88` / `SLUS_208.91`), never only on a data folder being found:
another game's tree can contain the first game's folder.
