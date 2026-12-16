* Post 1.0
  * Experimental: 4:3 Aspect Ratio mode/display?
  * board 3-chkpt4 jill 1: knife sticks into wall? check dos game for it?
  * CMF - Dan Froelich - Adlib Visual Composer - ROL to CMF? additionally, certain percussion instruments sound completely different, but I'm not entirely sure what would be causing that, as I would assume the ROL to CMF conversion should preserve the instrument registers. perhaps the CMF format stores them incorrectly or most players read them incorrectly. ModdingWiki says of the ROL format, "percussive instruments always have their settings loaded from the instrument's modulator fields, even when the values are loaded into the OPL chip's carrier registers."
  * 75%
  * Docs/info readability?
  * Editor Documentation redo - Inside engine and external
  * Jill Studio

* Done
  * Jill Studio Main Menu - Resource Manager (where the resource imports/exports live)
  * Episode/Board Select in the maker - game and studio
  * allow navigation outside of editor folder in the load board option of the maker inside both the game and the jill studio
  * RM - Playing music gives system cannot find the path specified
  * RM - X marker needs to be different from Space functionality
  * RM - Shapes Preview using wrong Pallettes
  * RM - Need to interact with each Shape frame when shape entry is selected with grid view on
  * RM - Mouse Selection/marking
  * Display Filters - crisp and blurry CRT with adjustable blur
  * Video Mode (VGA/EGA/CGA)
  * Include optional mod .game files as separate copiable folder in every data package
  	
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