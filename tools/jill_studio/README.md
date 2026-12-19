# Jill Studio (combined import/export tool)

A separate SDL2 desktop program that combines the asset import/export features
of `jill_extractor.py` / `jill_editor.py` / `jill_import.py` in C++ and hosts the
**real in-engine JILL MAKER editor** (`port/src/editor.cpp`) for all board work.
It links the same engine core as the game, so the boards, tile names (`.dma`),
shape frames (`.sha`) and text pages (`.vcl`) it shows are exactly what the
engine uses.

## Build / run

```
tools\build_jill_studio.cmd          :: configure + build x64
tools\build_jill_studio32.cmd        :: optional x86 build
tools\run_jill_studio.cmd --game jill2
```

Asset paths come from `jill.ini` (`[paths]`) and `games\*.game`, the same way the
game and the demo studio find them. Options:

```
--game ID           episode (jill1, jill2, jill3, onesimus)
--board NAME        board to open (default: the episode's first board)
--data DIR          override the game's asset directory
--games / --profiles DIR
--out DIR           default folder for imported/exported files
--jill-exe FILE     built port jill.exe used to render music WAVs
--scale N           integer window scale (default 3)
--widescreen        widen the board view to 432 px (or jill.ini [video] widescreen)
--music-seconds N   length of exported CMF WAVs (default 60)
--selftest          no window; round-trip the asset I/O and print results
```

## Using it

The exe launches to a **Main Menu** with three options: **JILL MAKER**,
**RESOURCE MANAGER** and **EXIT**. Up/Down (or mouse) selects, Enter activates,
Esc goes back. The window is resizable and both studio screens adapt: text keeps
roughly the same on-screen size while a larger window grows the logical canvas,
so the Resource Manager shows more list rows and a bigger preview, and the
embedded maker scales up to use the extra space. The shipped game's 320x200 UI
is untouched. **JILL MAKER** runs the episode and board selectors, then opens
the full editor (tile/object/select/region modes, palettes, undo, save,
playtest) exactly as in the game. **F1** (or a click on the top bar) returns to
the Main Menu from the maker. The in-game maker's **EPISODE / BOARD...** menu row
also opens the studio's selectors.

### Resource Manager

A **separate screen**, not an overlay on the maker. The top row switches
categories; each has a scrollable list with a `[ ]` / `[X]` tag box per item and
a preview pane on the right:

* **TILE** — `.dma` tiles with name/shape/attr; preview draws the decoded tile.
* **SHAPE** — `.sha` entries; Space advances the animation, **G** toggles a
  grid view of all frames, Enter/F2 exports the shown frame.
* **SFX** — VCL effects with rate/size; waveform preview, Space plays the
  sample through SDL audio.
* **MUSIC** — CMF tracks; Space renders a 3-second WAV via the port and plays it.
* **KIND / OBJ** — profile object kinds and the current board's objects.
* **DMA / CFG / PAGE** — DMA records, `.cfg` scores/options and VCL text pages
  with a text preview.

Keys: **Up/Down** (PageUp/Down) move the list, **Left/Right** change category,
**X** tags/untags the item, **Space** previews/plays it (no tagging), **A** tags
all, **D** clears tags, **G** toggles the shape grid, **F5** refresh, **F1** back
to the Main Menu. With the shape grid on, arrows move the selected **frame**,
Enter exports that frame and clicking a grid cell selects it.

Mouse: a left click on a list row moves the cursor; click its `[ ]` box or
right-click the row to tag/untag it. Bottom-bar labels trigger the matching
action.

**F2** opens a path field for export: every tagged item is exported (or the
current item if none are tagged) into that folder, using the same PNG/WAV/TXT
writers as before. **F3** opens a path field for import: tagged tiles, sprite
frames, SFX and text pages are imported from that file. Imports back up the
target to `<file>.<timestamp>.bak` first.

While editing in the maker, hovering a cell shows its grid co-ordinate and the
**tile name from `jill.dma`** (e.g. `42,17  0BE GEM DOOR`); the top bar shows the
brush tile. The maker's **Load...** picker can browse outside `editor/<game>/`
via `.. UP ONE FOLDER`, a **GAME DATA** shortcut and `[DIR]` rows; saves still
go to `editor/<game>/`.

## Implemented operations

| Category | Export | Import |
| --- | --- | --- |
| Board render | full 2048x1024 PNG from the live board | PNG -> nearest-DMA-tile map, reloaded into the editor |
| Tiles | one `.dma` tile to PNG | PNG -> frame payload (same W/H), in place |
| Sprites | any `.sha` entry frame to PNG | PNG -> frame payload (same W/H) |
| Palettes | `.pal`, `.gpl`, `.act`, `.bin` | any of those -> entry colour table |
| VCL SFX | one/all slots to 8-bit WAV | 8/16-bit mono WAV -> slot |
| Text pages | all pages to `.txt` | `.txt` (`d:` colour prefix optional) -> page |
| Portrait | entry 24 composed to 64x70 PNG | PNG split back over the 16 frames |
| Font | entry 2 sheet, glyphs and `font.json` | sheet -> glyph payloads |
| Music | all `.ddt`/`.ark`/`.XR0-3` to WAV via the port's `--dump-music` | — (CMF is not an import format) |
| Reference pack | one-click tiles, palette, pages, sfx, font, portrait, board previews, music + `manifest.json` | — |

Every write backs up the target to `<file>.<timestamp>.bak` first, as
`jill_editor.py` does.

## Notes / limits

* Sprite/tile/font/portrait import replaces a frame **in place**, so the image
  must match the frame's width and height. This is the original-safe path: no
  entry offsets, palette tables or DMA records are changed.
* Palette import needs an entry that already has a colour-translation table;
  identity-mapped 8bpp entries such as entry 24 cannot be recoloured this way.
* Board PNG import matches cells by average colour against the DMA tiles, so
  tiles with identical average colours may be swapped; it is an approximation,
  not a lossless round-trip.
* Music export needs a built `port/build/Release/jill.exe` (same as the
  extractor's WAV export). Without it the operation reports an error; the raw
  CMF files are untouched.
* The editor's playtest uses the engine but has no separate window; Escape/F5
  returns to board editing as usual.
