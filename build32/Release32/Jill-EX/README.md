# Jill-EX

A standalone attempt at reverse engineering and recreating the Jill of the Jungle engine.

## AI
This did use Deepseek 4.1 Flash to construct and make. Disclaimer over.

## Supported Games

* Jill of the Jungle
* Jill Goes Underground
* Jill Saves The Prince
* Onesimus: A Quest for Freedom

No game data or artwork is shipped on PC (PS4 Icon uses Jill portrait, see DISCLAIMER.txt) - supply your own legally obtained copy of the games (see Legal / trademarks).

A boatload of stuff has changed since last README update so that's coming soon.

## Features

### Platforms
* Windows 32bit
* Windows 64bit
* PlayStation 4 (Tested on 13.52 GoldHEN and shadPS4.)
* PlayStation Vita (Tested on 3.65)
* Android (Playing, tested on FireOS 7.x and Android 16 - OneUI 8.5. Touch Controls + Controller)
* Original Xbox (NXDK - tested on hardware at 480i/480p/720p)
* PSP (PSPSDK + SDL2 - builds to EBOOT.PBP. Experimental Build.)

### Modernization
* Modern/Classic HUD, Classic Menu with Customization
* Front-end STORY viewer for every installed game/mod (original intro-board pages)
* Main Menu Demo viewer for original games
* External Demo studio for PC
* High framerate support - 60/90/120/144 Hz - Interpolation as a separate option - Logic still at 18.2065hz
* Presentation scaler: integer, fractional nearest, vertical bilinear or full bilinear (fills the height on 16:9 displays)
* Expanded Limits (Board Obj Cap = 384, KIND Limit = 138, Visible/Active Obj Cap = 384)
* Windowed, exclusive fullscreen and borderless modes; resolution presets and 1x-6x window scaling.
* Widescreen
* Classic Noisemaker on Main Menu
* Sound Test in Sound options
* Extra Features (All Optional)
  * Minimap
  * Centred fish shot
  * Fire while crouched
  * 5 knife limit maximum
  * Retain items between levels
  * faster dialog boxes
  * Air jump buffer
  * Jill Select: play as the Jill 1/2/3 or Custom Colour in any episode. Onesimus Support WIP
  * Animated Water (On By default but was a difference in jill patch versions)
  * Turtle Mode (Original Feature bought back)
  * HUD Damage Flash
  * Jill Damage Flash
  * Throw from Vines
  * Toggle Phoenix Water Death
  * Death Respawn Behaviour (Default reset to checkpoint)
* Keyboard and gamepad input with rebindable movement, jump and throw.
* SDL Sound Output
* Multiple Music Output options
  * Midi out (CMF to Midi)
  * Nuked OPL3
  * MAME fmopl
* Cheat menu:
  * Invincible
  * Debug Fly
  * Super Jump
  * Add Items
  * Refill Health 
  * BECOME JILL/FROG/PHOENIX/SPIDER/FISH (Spider Unused but logic present in files, uses shape entry 38).
  * Level/Board Select
* Music Player
* Jill Maker - In Engine interactive Level editor


## Command Line Arguments and Keyboard Hotkeys
[See COMMANDLINE](COMMANDLINE.md)
[See HOTKEYS](HOTKEYS.md)

## Installation
Game files go into jilt (Base jill games) and ONESIM (Onesimus).  Every build script
copies its distributable output into the git-root `Releases` folder.
* PC: Get the release-x86/64 zip from `Releases`, extract to folder and put the gamedata folders in there (so JIll-EX\jillt). Make sure to rename jill.ini.example to jill.ini. The zip also contains `jill_demo_studio.exe`, the external `.mac` demo viewer/editor, and `jill_studio.exe`, the combined asset import/export tool with the JILL MAKER editor (see `JILL_STUDIO_README.md`).
* PS4: download the PKG file and data files zip from `Releases`, install PKG, put contents of data files into /data/JillEX and put Gamedata folders in there too
* PSVita: download the vpk and the data zip from `Releases`, install vpk and put data zip contents into ux0:\data\JillEX along with gamedata folders.
* Xbox: extract `Releases\JillEX-Xbox.zip` (contains `default.xbe`, `jill.ini`, `games\`, `profiles\`) into one folder and add your gamedata folders. Build with `build_xbox.cmd`. Runs on hardware at 480i/480p/720p - see `port\xbox\README.md`.
* Android: Install `Releases\JillEX-android.apk`. Put Gamedata folders into /sdcard/JillEX.
* PSP: extract `Releases\JillEX-PSP.zip` at the root of your Memory Stick (`ef0:` on PSP Go); it contains `PSP\GAME\JillEX\EBOOT.PBP` plus `JillEX\` config/data. Add your gamedata folders inside `JillEX\`. Build with `build_psp.cmd` (WSL2 + PSPSDK); see `port\psp\PSP-DATA-README.txt`.

All data packages also include a `modgames\` folder of optional mod `.game` manifests. Copy the ones you want into `games\` to enable them.


## TODO

### Remaining Realistic Goals
* Refine file handling tools
* Work on Display Filters to be continued 
* Mac/Linux/Console builds

### Future Ideas
* Xargon Port based on this and it's own source

## License
[See LICENSE](LICENSE.md) - PolyForm Noncommercial 1.0.0 for the port, tools and
documentation.  Third-party components are listed in
[THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES.md).

## Legal / trademarks

This is an unofficial, non-commercial fan project.  It is **not** affiliated
with, endorsed by or licensed by Epic Games.

* "Jill of the Jungle", "Jill Goes Underground", "Jill Saves the Prince",
  "Onesimus" and the associated character names are trademarks of Epic Games.
* No original game data or artwork is distributed in this repository.  The
  `games/` and `profiles/` folders contain reconstructed engine configuration
  (tables, board lists, manifests); `profiles/onesimus.pal` is a 768-byte
  palette taken from the original Onesimus executable and is included only so
  the game can use its intended colours.  It is not covered by this project's
  licence.
* The PS4 package icon (`port\ps4\sce_sys\icon0.png`) uses artwork derived from
  the original game.  It stays the property of its owner, is used only to
  identify this fan port, and is not covered by this project's licence.
* `DISCLAIMER.txt` repeats the notice for binary/data distributions; the build
  copies it next to the `.pkg` and into `JillEX-PS4-Data.zip`.
* Reverse-engineering scratch output (extracted executables, Ghidra projects,
  decompiled code, disassembly listings, string dumps and rendered game art)
  is excluded from the repository by `.gitignore` and must not be
  redistributed.
* You must supply your own legally obtained copy of the games.  Extracted,
  edited or rendered assets remain the property of their respective owners.

## Engine and gameplay Info
[See ENGINE](ENGINE.md)

## Tools and data
[See TOOLS_DATA](TOOLS_DATA.md)

## Adding Mods and External Enhanced Assets
* [See MODS](MODS.md)
* [See EXTASSETS](EXTASSETS.md)
* [See IMPORT_README](IMPORT_README.md)
* [See EXTRACTOR_README.md](EXTRACTOR_README.md)

## Building
[See BUILDING](BUILDING.md)

## Extra Credits

Bart "Dosgamert" Remmers - Testing and Feedback
Dark (PCKF Forums) - Testing and Feedback
