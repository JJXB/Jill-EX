* Post 1.0
  * "Not sure how I did it, but after finishing level 2 I kept slamming Enter,
    and maybe the spacebar/alt to skip the message, and it restarted the level.
    Didn't work the third time." - fix reverted (broke input on game start);
    needs a reproduction.
  * Experimental: 4:3 Aspect Ratio mode/display?
  * board 3-chkpt4 jill 1: knife sticks into wall? check dos game for it?
* Done
 	
* Fixes that still need feedback
  * Docs/info readability?
  * Maker overlay gating (`editor.overlay_open()` in `paused`): confirm starting
    a new game still accepts input. Earlier, different gating broke it.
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