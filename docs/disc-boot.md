# Start the native runner from the ISO

A runner already built for a game can read its boot ELF directly from that game's ISO:

```sh
build/native-mygame/ps2run --disc '/path/to/game.iso' --game-dir games/mygame --window --memcard '/path/to/play.ps2'
```

No extracted boot executable is needed at launch. The runner reads `SYSTEM.CNF`, finds its `BOOT2` entry through the existing ISO9660 index and reads that ELF into memory. Nothing is extracted to the host filesystem or embedded in the runner. The ISO remains open for the game's CD/DVD reads.

This does not turn a game-specific recompiled runner into a general emulator: the native game code still comes from the existing `port.sh` build. The build continues to extract its input ELF for translation. Its printed launch command uses ISO boot when the translated ELF is the original boot program.

An explicit ELF argument keeps the previous behavior:

```sh
build/native-mygame/ps2run '/path/to/program.elf' --disc '/path/to/game.iso' --window
```

Use this form when translation used an executable patched before translation, a special extracted core or a disc-free test program. `port.sh` continues to print that form for patched/special executables. Disc boot uses the original ELF on the ISO; it does not apply build-time executable patches to it.

`--game-dir DIR` selects an existing game folder independently of the image and runner locations. `port.sh` always includes it in the printed command, including when a Windows image on another drive cannot be hard-linked to `games/<name>/disc.iso`. The runner uses this folder for `vu1` recording, `vu1-live` and `ee-live` caches, and existing `entries.txt`/`overlays` build inputs. It also supplies the default location of states, reports, logs and `keys.ini`. `--quick-dir` and an explicit memory-card location keep their precedence for those user files; `PS2_VU_RECORD`, `PS2_VU_LIVE` and `PS2_EE_LIVE` can still select individual recording/cache folders. A missing game directory is an error, rather than a silent fallback to the ISO folder.

Without `--game-dir`, the runner looks for `vu1` or `entries.txt` beside the ELF (or its virtual ISO-boot path), one folder above it, then beside the ISO. When none is found, caches and user files default beside the program or ISO. This preserves standalone ISO-only launches; pass `--game-dir` when the image lives separately from the game's existing work folder.

Live EE translation uses the same in-memory ELF bytes as boot, including deferred analysis of the original program. Exact file lengths are preserved so the cache stamp matches external-file boot. Input recordings include `disc-program 1` and the selected `game-dir`; `scripts/replay.py` then boots from the ISO and reuses that folder if it still exists. Replay `--game-dir` overrides it after a move, while an explicit `--program` selects external-file boot.

Missing `SYSTEM.CNF`/`BOOT2`, missing executables, invalid ELF headers, oversized entries and short reads fail with a readable error. Host allocation limits are 64 KiB for the configuration and 128 MiB for the complete ELF, including sections that do not load into EE RAM. `BOOT2` lookup uses disc paths, never host paths, and supports ISO subdirectories and `;1` version suffixes. A relative BOOT2 path is normalized to `cdrom0:` before it is passed to the game.

## A second disc (a disc change while the game runs)

A game on two discs asks for the other one at some point. Give the runner the second image, then change the disc when the game asks:

```sh
build/native-mygame/ps2run --disc '/path/to/game (Disc 1).iso' --disc2 '/path/to/game (Disc 2).iso' --game-dir games/mygame --window
```

`PS2_DISC2=<image>` names it when `--disc2` is not given (the app's shortcut can use it). In the window, open the F1 menu and pick *Change disc*. The same thing can be asked in a test run with `PS2_TEST_KEYS=<frame>:swap`.

What the game sees is what the console's drive reports. *Change disc* ejects the medium and opens the tray: `sceCdGetDiskType` answers `CDVD_TYPE_NODISC` (0), `sceCdStatus` `CDVD_STAT_SHELL_OPEN`, `sceCdDiskReady(1)` `CDVD_NOTREADY` (6), and `sceCdSearchFile` finds nothing. A new read is refused with `CDVD_ERR_OPENS` (0x11); a read that was already running ends with `SCECdErTRMOPN` (0x31), writes nothing, and cannot complete against the replacement image. After 60 vblanks the other image goes in and the tray closes: `CDVD_TYPE_DETCT` (1) for six vblanks, then `CDVD_TYPE_DETCTDVDS` (3), or `CDVD_TYPE_DETCTDVDD` (4) for a dual-layer image, for 24 vblanks, with `CDVD_STAT_SPIN` throughout. The drive then reports `CDVD_TYPE_PS2DVD` (0x14) and ready, with the other disc's files. These delays are vblanks, not fixed wall-clock durations.

A second *Change disc* while the tray is open puts the disc in at once; when the game opened the tray itself (`sceCdTrayReq`), the disc goes in at once. The disc that goes in is `--disc2`, or the `--disc` image when that one is in the drive, so the entry swaps back and forth. A game-driven open/close keeps and re-detects the same medium; only the menu eject removes it. Closing an empty tray ends at `CDVD_TYPE_NODISC` and `CDVD_STAT_STOP`. A shut tray still detecting reports `CDVD_ERR_NORDY` (0x13), and tray errors clear when detection finishes. `sceCdDiskReady(0)` waits for a ready medium or the CD timeout; mode 1 polls immediately. Stream start/stat/read also follow the tray.

Everything happens on the emulation thread at the frame boundary a save uses; the window thread only asks for it. A failed image (missing, damaged) leaves the drive as it was and the menu says so. A save state remembers the image, exact tray/detection state, read generation, and a pending menu insert (state version 11): loading one mounts its disc, so a state made at the "insert disc 2" screen goes on to disc 2. A missing saved image fails the load instead of silently using the current disc. States of versions 4 to 10 restore the boot `--disc` image. An input recording notes the second disc (`disc2 <path>`), each menu eject (`swap <frame>`), and each successful insertion (`insert <frame> <1|2>`, selecting `--disc` or `--disc2`). Replay performs those exact operations, including immediate insertions, and `scripts/replay.py` passes the recorded `--disc2` along.

Both discs must hold the same program: the runner plays the code it was built from, and the second disc supplies files only. (A game whose second disc has a different boot ELF, or that boots a different program from it, is not covered.) The browser build has no `--disc2`.

## Disc-free checks

```sh
ninja -C build/ci ps2discinputtest
build/ci/ps2discinputtest
python3 tests/disc_boot.py --recompiler build/tools/eerecomp --runtime build/ci/libps2runtime.a --cxx clang++
```

The first test covers valid and malformed synthetic discs; guest open versus menu eject; tray errors and detection phases; pending IOP and EE reads interrupted by eject; v11/v10 disc-state loading, including a missing image; and recorded eject/insert operations replayed. The second builds a tiny recompiled program and ISO, removes the original ELF, forces live translation of a code window, checks warm-cache reuse across file/ISO boot, and replays a fresh recording. It also checks a separate game folder with spaces and Unicode, both live-cache locations, persistent entries/overlays, recording/replay and invalid directories. It uses no game data or GPU and is included in the Linux/macOS CI job.
