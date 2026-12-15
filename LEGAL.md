# Legal

## No game data

This repository holds **source code only**. It does not contain and will never accept:

- disc images (ISO/BIN), game executables (`SLUS_*`), overlays or any code taken from the game,
- textures, models, movies, music, voices or text from the game, or texture packs made from them,
- a PlayStation 2 BIOS, save states or memory cards.

To play, you need **your own copies of both Star Ocean: Till the End of Time discs (US)**, dumped yourself. The program reads them
at run time; the game's code is translated on your own PC and stays there. Links to or requests for game files are removed.

## Not affiliated

Star Ocean and Star Ocean: Till the End of Time are trademarks of Square Enix. The game is © tri-Ace / Square Enix.
PlayStation and PS2 are trademarks of Sony Interactive Entertainment. This is an unofficial fan project for preservation and
interoperability. It is not affiliated with, endorsed or sponsored by Square Enix, tri-Ace or Sony. Names are used only to say
which game the program works with.

## Screenshots, font and icons

- The screenshots in `docs/screenshots` show this program running the game from our own disc, to show what the program does.
  The game images in them are © tri-Ace / Square Enix.
- The menu font, Microsoft Bahnschrift, is **not** in this repository: the build bakes it from the copy that comes with the
  builder's own Windows.
- The menu icons are Lucide icons under the ISC license ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

## How it works

The memory addresses, structure layouts and patches in the source (cheats, the story guide's progress check, voice timing) were
found by observing the game running from our own discs, for interoperability. No copyrighted game material is copied into the
source.

## Licenses

- The code is under the **MIT License** ([LICENSE](LICENSE)), the same as the engines it builds on:
  [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) and
  [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp). Their copyright notices are kept.
- The story guide text (`docs/story_guide.tsv`) is our own writing, based on community guides credited in the
  [README](README.md#credits). Facts such as item names and locations come from those guides; the wording is ours.
- The CodeBreaker cheat codes are community-published codes (credited in the README), stored as plain memory writes.

## Rights holders

If you hold rights to something here and want it changed or removed, open an issue titled **"Rights request"** and it will
be handled promptly.
