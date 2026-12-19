* Post 1.0
  * Experimental: 4:3 Aspect Ratio mode/display?
  * board 3-chkpt4 jill 1: knife sticks into wall? check dos game for it?
  * CMF - Dan Froelich - Adlib Visual Composer - ROL to CMF? additionally, certain percussion instruments sound completely different, but I'm not entirely sure what would be causing that, as I would assume the ROL to CMF conversion should preserve the instrument registers. perhaps the CMF format stores them incorrectly or most players read them incorrectly. ModdingWiki says of the ROL format, "percussive instruments always have their settings loaded from the instrument's modulator fields, even when the values are loaded into the OPL chip's carrier registers."
  * 75%
  * Docs/info readability?
  * Editor Documentation redo - Inside engine and external
  * Jill Studio

* Done
  * Xbox build fixed (path comparison in the maker load picker)
  * PERF overlay available on every build
  * Right waterfall edge sound loop fixed with a splash cooldown
  * Mouse alignment fixed in jill maker (studio/engine) for widescreen
  * JILL MAKER Esc menu centred and sized to its content
  * Adapt classic HUD in widescreen
    * ingame have the panel areas the same size but pushed to the leftmost side of screen
    * ingame board render needs rightmost HUD column at rightmost edge of screen and for the top and bottom rows of HUD tiles to extend/repeat
  * Map gems no longer carry into sub-levels
  * Elevator car stays aligned with its shaft during interpolation
  * Adapt classic HUD for widescreen (left panel, right column, repeated rows)
  * Sync the Widescreen and DOS 4:3 pixel fix from xargon-ex
  * Red key doors split open and slide behind wall/floor tiles
  * Include build time/date in game window titlebar
  * Jill 1 - Level 7 and bonus levels load correct music
  * Respawn follows CHECKPT state (0 soft, 1 full level reset)
  * menu navigation - make any one-way selection reversible (so filter can go NONE <-> SMOOTH <-> CRT etc)
  *  add Interpolation percentage settings - Pull interpolation types from Xargon-EX
  * Maker - Minimap Off by default
  * Cheats - Move them out into Main Pause Menu -> Cheats
  * Jill Studio Main Menu - Resource Manager (where the resource imports/exports live)
  * Episode/Board Select in the maker - game and studio
  * allow navigation outside of editor folder in the load board option of the maker inside both the game and the jill studio
  * RM - Playing music gives system cannot find the path specified
  * RM - X marker needs to be different from Space functionality
  * RM - Shapes Preview using wrong Palettes
  * RM - Need to interact with each Shape frame when shape entry is selected with grid view on
  * RM - Mouse Selection/marking
  * Display Filters - crisp and blurry CRT with adjustable blur
  * Video Mode (VGA/EGA/CGA)
  * Include optional mod .game files as separate copiable folder in every data package
  * Ant Mode playfield zoom (75-100 percent) with adjustable bilinear sharpness
  * Reversible menu selection in both directions
  * Interpolation percentage + types from Xargon-EX (linear/smoothstep/ease-out)
  * Maker minimap off by default
  * Cheats moved from OPTIONS to Main Pause Menu
  	
* Fixes that still need feedback

  * DIALOG EDITOR / ADDING INFO panels: scrolling, pad/wheel input and text
    prompt round-trip.

* Least Important Ideas
  * Stereo Rendering - SBS, Interlaced - Code Disabled assess 
  * Other Games
    * Vinyl Goddess? - no. Separate Project, Check compatibility.
    * Alien Rampage - no. Separate Project, Check compatibility.
  * Extractor
    * Double check sound and music playback
  * Build Other Platforms
    * Mac
    * Linux
    * Vita
      * Real LiveArea artwork (keep it 8-bit indexed in `sce_sys/`)
    * DONE 2026-12-05: PSP - PSPSDK/SDL2 build in WSL2; EBOOT.PBP + data zip produced. On-device test still needed.

* Way Out there Ideas
  * Multiplayer.
