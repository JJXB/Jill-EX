* Post 1.0
  * Demos
    * JN2DEM2
      * by T192/R23, demon is out of sync as the throw mid-air doesn't connect with it as it should.
    * JN1DEMO
      * DEM3 desync due to change in frog behaviour or engine fixes from src? - T3104/R384 area, gets caught on edge of water pool
  * restore the level 3 entry key if you enter another level(6/7) before unlocking the door
  * "Not sure how I did it, but after finishing level 2 I kept slamming Enter,
    and maybe the spacebar/alt to skip the message, and it restarted the level.
    Didn't work the third time." - fix reverted (broke input on game start);
    needs a reproduction.
  * Experimental: 4:3 Aspect Ratio mode/display?
  * Z/X and Shift/Alt both have the same functions by default (so Z/Shift for jump and X/Alt for Weapons)
  * "Reset Controls to Default" option in controls option
  * The "modern" HUD is blocking the view to the topmost row of tiles in the viewport. You should either make the HUD transparent or shrink the viewport to make sure the topmost row of tiles remains fully visible. Jill 2 level 17 has a gem at the top of the level that would be hidden behind the modern HUD. Levels 4 and 12 of Jill 3 have deadly spikes in the top row of the level that would also be partially hidden behind the HUD.
  * Jill-EX often fails to spawn new objects (score numbers, door opening animations, etc.)
  * I don't know if you have been able to fix the demo playback problem for the main demo yet. It's obvious that the demo goes out of sync at the end of the "Jull Goes Underground" demo level. I think the desync in Jill-EX happens because it doesn't have the same bug that the original Jill had. The updobjs function in JMAN.C checks one object too many when checking for object vs. object collisions. This means Jill sometimes touches the same object twice (this is why the original game sometimes adds two knives to the inventory when you pick up a knife). It can also cause Jill to get hurt by the flame of a torch after the flame itself has already vanished. This bug also pops up at the end of the "Land of Eternal Weirdness" level during demo playback. The bug causes the elevator at the end to move Jill up by 2 tiles during one frame instead of just 1 tile. This means the level ends one frame too soon and the rest of the demo goes out of sync. NewRisingSun's patches for Jill fixed the bug in the DOS version, which then caused the demo desync. I suggested to fix that problem by editing the 1.DEM level file and increasing the height of the checkpoint object that ends the level (0-based object index: 82) by 16 pixels (extending down) to let Jill touch the checkpoint 1 frame earlier and let the rest of the demo play as intended.
* Done
  * DONE 2026-12-07: Jill Maker map modes - NEW MAP (BOARD) and NEW MAP
  (OVERWORLD), BOARD INFO WORLD MAP field, and SAVE MAP TO GAME DATA (writes
  `map<ext>`).  The only portable map marker is a standard TINY object;
  MAPDEMO is a demo watermark, so it no longer sets map mode.  jill1 omits
  it (no such kind in the original EXE).
  * DONE 2026-12-07: air jump buffer is on by default (`--no-air-jump-buffer`
    to disable): holding jump through a landing starts the next jump.
  * DONE 2026-12-07: JILLFROG uses the physical jump buttons, so holding jump
    produces the -12 high hop on every landing.
  * Jill will lose the key from the inventory if you enter one of the other levels before unlocking the door to level 3 (The Hut). Jill also loses the jump powerup (near the bonus level entrance on the map level in Jill 1) after completing one of the other levels. That is not supposed to happen. The world map inventory should remain intact after finishing a level, except for adding the gems gems collected in the levels, of course. - already fixed in 1.0
  * DONE 2026-12-07: holding Up/Down scrolls the camera with the original's
    `cam_step_` even with the centred follow camera.
  * DONE 2026-12-07: SNAKE dies only when its width drops below 24 (5 hits
    from the default 56).
  * The FALLDOOR is erasing the second to last tile it placed when it reaches the ground. 
  * The red platform tiles (103-105, a.k.a. REDPLATL, REDPLATM, REDPLATR) seen in the "Land of Eternal Weirdness" demo level are supposed to draw the tile immediately below them as the background tile, then draw their own tile image as a masked tile on top of the background. Your implementation is only displaying the tile image without the extra background tile. Similar problems exist with the white pillars (tiles 100-102, a.k.a. PILT, PILM, PILB).
  * The water tiles 20-23 (used in Jill 1 level 14 and in the map level of Jill 3 and Onesimus) are lacking the overlay images and don't animate in Jill-EX.
  * The drawing order appears to be incorrect. Text and elevator objects are supposed to be drawn behind Jill (i.e., before the Jill sprite is drawn), but Jill-EX draws them in front of Jill (after the Jill sprite is drawn). In the original Jill, all sprites are drawn in reverse order during gameplay (in EGA and VGA mode). That means the last object added to the level is drawn first and the object with index number 0 (Jill) is drawn last. CGA mode and the "text" screens (story, ending, etc.) draw the sprites based on their on-screen position (right to left) immediately after updating the tiles for that screen column because these modes don't use double buffering and draw directly to the visible screen.
  * The air bubbles don't seem to rise in Jill-EX. They just wobble left and right and evetually vanish. They should rise until they hit a blocking tile or they exit the water. - done
  * The green text on the bushes in the bottom-left corner of Jill 3 level 5 (The Airey) is using the wrong color. It should be light green, but Jill-EX uses dark green, making the text "The weird and wild world of Epic Games" mostly unreadable.
  * As "dark" reported, the music doesn't play correctly with the "NUKED OPL3" core. Only "FMOPL" plays the music correctly.
  * DONE 2026-12-08: CMF player option (FMDRV / WORX) and patch-table option
    (CMF file / WORX / Creative).  WORX is the default player (full volume,
    no end fades); FMDRV restores velocity sensitivity.  The two instrument
    tables were extracted from the supplied DOS players.  Combined into one
    `--music-mode nuked|fmopl|worx|fmdrv` / `[audio] music_mode` /
    OPTIONS > SOUND > MUSIC MODE; old flags and keys still work as aliases. WORX also uses a different set of rhythm instruments.
  * DONE 2026-12-07: classic controls are the default again (arrows, Z jump,
    X throw).  Z/X are unchanged; WASD/Space/Alt are no longer implicit.
  * DONE 2026-12-07: classic HUD and the original edge-triggered camera are
    both defaults (`--no-classic-hud`, `--no-classic-camera` to override), so
    the centred camera no longer scrolls into areas the original never showed
    (e.g. jill1 level 13).
  * Inventory Editor in Jill Maker
	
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