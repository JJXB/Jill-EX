* Post 1.0
  * Demos
    * JN2DEM2
      * 2026-11-27: late fireball/demon contact no longer forces a respawn;
        JN2DEM2 playback floors health at 1 so the recorded roll survives the
        low-health section.  Needs a demo pass
  * DONE 2026-12-04: Flashing multicoloured Score Popup numbers (no background
    alpha); score popups also draw over other world tiles/objects and the snake
    death popup sounds + awards 35.
  * DONE 2026-12-04: Sound on damaging snake (+35 points on last segment kill)
  * "Not sure how I did it, but after finishing level 2 I kept slamming Enter,
    and maybe the spacebar/alt to skip the message, and it restarted the level.
    Didn't work the third time." - fix reverted (broke input on game start);
    needs a reproduction.
  * DONE 2026-12-04: Make the "APPLES GIVE YOU HEALTH" bottom tip first
    activation only (other tips unchanged)
  * DONE 2026-12-04 (needs in-game check): Fish sound in water?
  * DONE 2026-12-04: Jill Maker Cursor additions
  * DONE 2026-12-06: Option to Disable Touch Controls on android
  * Experimental: 4:3 Aspect Ratio mode/display?
  * DONE? 2026-12-06: PSP: Jill Maker Menus 
	
* Fixes that still need feedback
  * Docs/info readability?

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