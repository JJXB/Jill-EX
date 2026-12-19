# Command-line reference [verified]

All options below come from the current `--help` output and argument parser.
Settings in `jill.ini` provide the defaults; command-line options override
them.  Relative paths resolve against the directory that holds `jill.ini`
(the launcher moves there).

## Game executable

```
port\build\Release\jill.exe [options]
run.cmd [options]
```

`run.cmd` simply starts the Release build with the arguments you pass.

### Game and data

| Option | Meaning |
| --- | --- |
| `--game ID` | Installed manifest id (`jill1`, `jill2`, `jill3`, `onesimus`) |
| `--games DIR` | Directory of `*.game` manifests (default `games`) |
| `--profiles DIR` | Directory of `*.profile` engine data (default `profiles`) |
| `--list-games` | Print installed games and exit |
| `--external DIR` | External asset directory (default `external`) |
| `--pack ID` | Mount a pack folder or `.zip` at start-up |
| `--list-packs` | Print discovered packs and exit |
| `--hud-panel NAME` | Select a named external HUD panel (empty = default) |
| `--hud-layout NAME` | Select a `.hudlayout` from a pack/autoload (empty = original) |
| `--menu-font NAME` | Select a named external font set |
| `--episode N` | N-th installed game, 1-based |
| `--data DIR` | Override the manifest asset directory |
| `--board NAME` | Board name without extension (default: game start) |
| `--palette FILE` | Optional raw 768-byte VGA palette |
| `--menu-theme N` | `0` = port backdrop, `1` = Jill of the Jungle (default), `N` = N-th game's intro board |
| `--splash N` | Start-up splash: `-1` auto (current game), `0` off, `N` = game `N` |
| `--no-splash` | Disable the start-up splash sequence |

### Video and presentation

| Option | Meaning |
| --- | --- |
| `--scale N` | Windowed integer scale, 1..6 (default 3) |
| `--high-fps N` | Presentation rate: `0` (18.2 Hz), 60, 90, 120 or 144 |
| `--no-interpolate` | Disable high-framerate sprite smoothing |
| `--filter NAME` | `0`/none, `1`/smooth, `2`/crt, `3`/crt-crisp, `4`/crt-blurry |
| `--blur N` | smooth/CRT blur amount, 0..100 (default 35) |
| `--color-mode M` | `0`/vga (default), `1`/ega, `2`/cga |
| `--interpolation N` | smoothing strength 0..100 (0 snap, 100 full; default 100) |
| `--interp-mode M` | 0 linear, 1 smoothstep, 2 ease-out |
| `--ant-mode N`, `--ant-sharpness N` | Accepted for compatibility but temporarily disabled: no menu rows and no effect on rendering |
| `--scaler M` | `0`/integer, `1`/fractional nearest, `2`/vertical bilinear, `3`/full bilinear, `4`/fill |
| `--pixel-aspect M` | `dos`/`4:3`/`1` (default) = DOS 320x200 pixels shown at 4:3 (1.2x tall rows); `square`/`0` = square pixels |
| `--widescreen` | Widen the game view to 27 tiles (432 px; 30/480 px on Vita) with black side bars for fixed UI — more of the level is visible, no stretching |
| `--fullscreen` | Exclusive fullscreen |
| `--windowed` | Windowed (default) |
| `--borderless` | Borderless fullscreen |
| `--resolution WxH` | Window/display size, or `desktop` |

### HUD and dialogs

| Option | Meaning |
| --- | --- |
| `--hud` | Start with the CLASSIC HUD (F2 toggles) |
| `--no-hud` | Hide the HUD and use the full 320x200 view |
| `--hud-visible` | Force the HUD back on (overrides `[hud] hidden`) |
| `--no-hud-flash` | Disable the red HUD panel flash on damage (on by default) |
| `--jill-flash` | Also flash Jill's sprite red on damage (off by default) |
| `--no-jill-flash` | Force the Jill sprite flash off |
| `--no-portrait` | Hide the character portrait beside level-title dialogs |
| `--portrait` | Show the portrait (default) |
| `--menu-frame N` | Menu border source: -1 = THEME, 0 = current game, N = installed game N, above the game list = external border |
| `--hud-frame N` | Classic HUD frame source: 0 = current game, N = installed game N |
| `--hud-bg N` | HUD background palette index, `suit` or `vibrant` |
| `--hud-text N` | HUD label colour palette index (default 7) |
| `--hud-health N` | Health colour 0..15, or `original` |
| `--minimap` | Draw the board overview in the lower-right corner |

### Gameplay and enhancements

| Option | Meaning |
| --- | --- |
| `--fire-crouched` | Start with fire-while-crouched enabled |
| `--retain-items` | Keep keys/weapons between levels |
| `--fast-dialogs` | Four characters per tick for captions/pages |
| `--air-jump-buffer` | Keep the original hold-jump-through-a-fall buffer |
| `--center-fish-shot` | Centre the fish form's shot vertically |
| `--respawn N` | Death reset: `0` follow the CHECKPT state byte (default; `1` = full level reset, `0` = soft respawn keeping the live board), `1` always reset to level start, `2` none |
| `--no-phoenix-water-death` | Phoenix passes waterfalls (splash only) instead of dying |
| `--throw-from-vines` | Allow throwing weapons while climbing vines/ladders |
| `--no-animated-water` | Freeze the four-frame water tiles (`[gameplay] animated_water = 0`) |
| `--turtle` | Jill 3-style TURTLE mode: half-speed game logic |
| `--max-knives N` | Knife cap: 3 or 5 |
| `--jill-look N` | `0` = game default, `N` = installed game N (Jill Select), `-1` = external pack player sheet |
| `--jill-colour N` | `0` = look colours, 1..8 = custom suit presets |

### Audio

| Option | Meaning |
| --- | --- |
| `--no-music` | Disable the OPL2/CMF music player |
| `--music-volume N` | Music volume 0..100 (default 80) |
| `--no-sfx` | Disable sampled effects |
| `--sfx-volume N` | Effect volume 0..100 (default 80) |
| `--pc-speaker` | Play effects as 1-bit PC-speaker square waves |
| `--midi N` | Play CMF music through system MIDI output device N (`-1` = OPL2) |
| `--opl-core N` | Music core: `0` = Nuked OPL3 (default), `1` = fmopl |
| `--list-midi` | Print the system MIDI output devices and exit |
| `--audio-check` | Open the device, play 1.5 s and report format/levels |

### Debug and headless testing

| Option | Meaning |
| --- | --- |
| `--ticks N` | Run N logic ticks headlessly, then print state and exit |
| `--dump FILE` | With `--ticks`: write the final frame as binary PPM |
| `--dump-objects FILE` | With `--ticks`: write the object table as text |
| `--dump-splash PREFIX` | Write the selected splash pages as `PREFIX1.ppm`, ... |
| `--start X,Y` | With `--ticks`: place the player at X,Y |
| `--level N` | With `--ticks`: override the board header level id |
| `--macro NAME` | With `--ticks`: replay a recorded `.mac` input script (demo/debug) |
| `--watch-tile N` | With `--ticks`: print tile N's live record each tick |
| `--invincible` | Debug: no damage (F5 toggles) |
| `--super-jump N` | Treat N feathers as carried (0..15) |
| `--items N` | Start with N knives |
| `--blade` | Spawn one spinning blade in front of the player |
| `--morph N` | `0` normal, `4` frog, `5` bird, `6` spider, `7` fish |
| `--face N` | Force facing `-1` (left) or `1` (right) |
| `--fire` | Press throw once at the start |
| `--text-page N` | Open `.vcl` text page N (1 = How to Play) |
| `--save N` | Write save slot N after the run / on exit |
| `--load N` | Restore save slot N before the run |

### Music rendering

| Option | Meaning |
| --- | --- |
| `--dump-music FILE` | Render the selected track to a WAV and exit |
| `--music-file NAME` | Track for `--dump-music` (default: game title track) |
| `--music-seconds N` | Seconds to render (default 10) |

Examples:

```
jill.exe --game jill1 --hud --minimap
jill.exe --game jill3 --board 14 --pc-speaker
jill.exe --game jill1 --dump-music zeppelin.wav --music-file zeppelin.ddt --music-seconds 30
jill.exe --game jill2 --board 1 --ticks 40 --dump frame.ppm --dump-objects objects.txt
```

## Build and packaging

| Command | Meaning |
| --- | --- |
| `build.cmd` | Configure/build the 64-bit Release and package `Releases\Jill-EX-release-x64.zip` |
| `build.cmd install` | Install `sdl2:x64-windows` through vcpkg first |
| `build32.cmd` | Configure/build the 32-bit Release into `port\build32\Release32` and package `Releases\Jill-EX-release-x86.zip` |
| `build32.cmd install` | Install `sdl2:x86-windows` through vcpkg first |
| `run32.cmd` | Run the 32-bit build |
| `make_release.cmd` | Compatibility wrapper for `build.cmd` |
| `make_release_32.cmd` | Compatibility wrapper for `build32.cmd` |
| `copy.cmd` | Local developer copy to `D:\Games\JillEX` |

`build.cmd` uses `VCVARS` (default Visual Studio 2022 Community) and
`VCPKG_ROOT` (default `C:\vcpkg`).

## Extractor and tools

### GUI extractor

```
py -3 jill_extractor.py [base_dir]
```

`base_dir` optionally points at a directory containing game folders; without
it the extractor uses the configured manifests.

### Batch extractor

```
py -3 extract_all.py [output_dir] [--game ID ...] [--all] [flags]
```

| Flag | Export |
| --- | --- |
| `--boards` | Board renders |
| `--shapes` | Shape frames |
| `--sounds` | SFX |
| `--music` | Music data |
| `--music-wavs` | Render music to WAV through the built port |
| `--music-seconds N` | Seconds per rendered track (default 60) |
| `--demos` | Demo macros |
| `--config` | Config data |
| `--dma` | DMA tile table |
| `--fonts` | `fonts/main.png` + glyphs |
| `--pages` | VCL text pages |
| `--tiles` | `tiles/<id>.png` + `tiles.json` |
| `--hud` | HUD panels/icons and intro theme |
| `--palette` | `palette.pal` / JSON |
| `--previews` | Full 2048x1024 board previews |
| `--pack` | Ready-to-edit external pack |
| `--all` | Every exporter |
| `--list` | List known games and exit |

### Importer

```
py -3 jill_import.py <command> ...
```

See `IMPORT_README.md` for the full command list, input sizes and examples.

## Notes

* `--help` (`-h`) prints the executable's current option list [verified].
* `--dump-splash` writes the generated loading/ARK/title pages for inspection.
  The start-up sequence is shown by default and any input skips it.
* The game requires its own data files; no copyrighted assets are shipped.
