# Offline AOT window capture

The native runtime can save selected EE RAM windows at selected guest frames
for offline inspection and recompilation. This is disabled unless all three
environment variables below are set:

- `PS2_CAPTURE_AOT_DIR`: destination directory.
- `PS2_CAPTURE_AOT_FRAMES`: comma-separated decimal guest frame numbers.
- `PS2_CAPTURE_AOT_BASES`: comma-separated EE RAM base addresses, in decimal or
  `0x`-prefixed hexadecimal. Each base must be 16 KiB aligned and inside EE RAM.

At each requested frame, the runtime scans each selected window in 16 KiB
increments, skips empty windows, and writes the non-empty prefix up to 4 MiB as
`frame_<10-digit-frame>_<8-digit-base>.bin`. It writes a diagnostic line for
each saved window. The capture request does not change guest memory or execution.
Choose base addresses from the game and state under investigation; the runtime
does not assume addresses for a particular title.

For rendered frames, `ps2run` also accepts repeated `--frame-at <frame>`
arguments alongside `--frames-dir`. These add exact capture frames to the
existing `--frame-every <n>` schedule; pass `--frame-every 0` to capture only
the requested frames.

Example in PowerShell:

```powershell
$env:PS2_CAPTURE_AOT_DIR = "capture/windows"
$env:PS2_CAPTURE_AOT_FRAMES = "1200,2400"
$env:PS2_CAPTURE_AOT_BASES = "0x00100000,0x00200000"
build/native-mygame/ps2run.exe games/mygame/disc/BOOT.ELF --disc game.iso --frames 2500 --frames-dir capture/screens --frame-every 0 --frame-at 1200 --frame-at 2400
```

The environment variables select passive capture points only. They do not
compile the captured image or prove that a cached native library is correct.

## Translate a captured image offline

`eerecomp --live-image` sends a raw captured window through the same analysis
and C++ generation path used for live EE recompilation. Pass the image base and
a nonzero library stamp. Give one or more absolute guest entry addresses when
the capture contains known call targets. `--expect-name` can pin the input to
the `<base>_<CRC-32>` name used by the live cache, and `--dense-checks` asks the
generated library to compare the complete window before loading.

```powershell
build/tools/eerecomp.exe --live-image capture/windows/frame_0000001200_00100000.bin `
  --base 00100000 --stamp 0000000000000042 --entry 00100000 `
  --expect-name 00100000_12345678 --out capture/generated --dense-checks
```

The command reports accepted and rejected entries and fails if none of the
requested entries is code in the image. The resulting C++ still has to be
compiled, registered, and loaded by the matching runner. A successful
translation alone is not proof that the cache covers all runtime code or that
its entry checks match the game state.

The main build's `--overlays` option reads `.bin` images recursively. Keep
offline-extracted images in a subfolder such as `overlays/disc1`: the runtime
and `windows.py trim` bound only the top-level live-capture cache, so they leave
these known disc images in place for every later build. Offline images use the
same after-return leaf-function search as live whole-window translation. Words
in the main executable's data that point into an overlay are also validated
through `Search::candidates`, using the same analysis as live translation. For
`MWo3` images, the static-initializer table also supplies entry points. RAM
captures use one window per aligned base, capped by the largest slot end but
stopped before the next nested base, rather than a fixed 256 KiB cap. Trimming
expands the cache limits to fit the ELF's declared slots. Only that offline
explore/trim path expands limits: the runner keeps its 8-per-base, 32-total,
16 MiB live-cache bounds and 256 KiB live window cap. Offline reads include only
one nested directory level. Their file and byte bounds are the larger of 128
files/64 MiB and the ELF-derived total-file/byte trim limits, so trimming cannot
leave an input set the recompiler rejects; conflicting stems with different
bytes are rejected. `MWo3` heuristic analysis is limited
to the text section; initializer entries outside it are admitted only when
`tentative()` proves they are code (the separate `.init` section). Weak entries
have per-entry soft head checks so a changed guess does not invalidate the rest
of its module.

Run `python scripts/test_live_image.py <path-to-eerecomp>` for a synthetic
smoke test of successful translation and rejection of a wrong image name. It
uses no disc, BIOS, saved game, or captured title data.
