Jill-EX for PSP - complete install package
==========================================

JillEX-PSP.zip contains the executable and everything except your own game
data:

  PSP/GAME/JillEX/EBOOT.PBP   the homebrew executable
  JillEX/jill.ini             default settings
  JillEX/games/               the four game manifests
  JillEX/profiles/            engine profiles and palettes
  JillEX/external/            empty folder for optional asset packs

Install
-------

Requires a PSP with custom firmware or a homebrew enabler: official firmware
will not run an unsigned EBOOT.PBP.  On-device testing is still pending.

1. Extract the zip at the root of the storage device you use: ms0: on a
   PSP-1000/2000/3000, ef0: on a PSP Go.  The two top-level folders land
   exactly where they need to be:

   ms0:/PSP/GAME/JillEX/EBOOT.PBP
   ms0:/JillEX/jill.ini
   ms0:/JillEX/games/jill1.game
   ms0:/JillEX/profiles/jill1.profile
   ms0:/JillEX/external/

2. Add your own extracted game data inside JillEX/:

   ms0:/JillEX/jillt/        <- Jill 1/2/3 data
   ms0:/JillEX/ONESIM/       <- Onesimus data

   These folders come from your own legally obtained copy of the DOS games;
   they are not included in the archive.

3. Launch Jill-EX from the XMB (Game > Memory Stick > JillEX).  On PSP Go use
   ef0: in place of ms0: throughout; the game detects which device has the
   JillEX/ folder and uses that one.

Controls
--------

  D-pad / stick   move and navigate menus
  Cross           jump / confirm
  Square          throw weapon
  Circle          cancel / B
  Triangle        editor palette / Y
  L / R           shoulders (editor modes, cursor in the text grid)
  Start           pause / editor menu
  Select          back / playtest (editor)
  PS              PSP system "do you want to quit" dialog

Jill Maker
----------

Open it from OPTIONS > JILL MAKER.  The pad drives the editor directly:

  D-pad           move the cursor (held directions auto-repeat)
  Cross           confirm / place object
  Square          erase, Circle cancel / properties, Triangle palette
  L / R           previous / next editor mode
  L1 + Circle     cycle cursor grid size
  Start           editor menu (Left/Right changes page), Select playtest
  Left / Right    flip pages in long Jill Maker board lists and the editor menu

The PSP has no keyboard.  High-score names and editor text use the built-in
D-pad letter grid.  The NOISEMAKER screen uses the same pad grid.

Debug
-----

There is no console window on the PSP.  jill.log is written to
ms0:/JillEX/jill.log (or ef0:/JillEX/jill.log) at every start; it records
startup, display initialisation, board loads, pad state and path resolution.
Video is presented straight into a double-buffered 480x272 PSP framebuffer;
SDL's PSP GU renderer was far too slow (seconds per flip).  Every 5 seconds
jill.log also appends a line like:

  perf: fps=... frame=... tick=... draw=... render=... conv=... present=... audio=.../... ms

That line is the fastest way to find where time goes.  Set `overlay = 1` under
[debug] in jill.ini to draw the same numbers on screen.  `high_fps = 36` is the
PSP-friendly presentation rate and `scaler = 0` (integer 1x) is the default,
scaling half as many pixels as the fractional fill.  Music is mixed at 22.05 kHz
and duplicated to the 44.1 kHz device to keep both music and frame rate.  If
audio still causes drops, set `music = 0` and/or `sfx = 0` under [audio].
