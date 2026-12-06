# Modern rendering mode (brainstorm, not implemented)

Goal: an opt-in "MODERN" presentation that renders the world at a higher native
resolution than the original 320x200 mode-13h page and gives a zoomable camera,
without regressing the classic path.

## What exists today

Frame path (app.cpp main loop, app.cpp:6878-6947):

1. `Engine::render(Framebuffer& fb /*320x200, 8-bit indices*/, with_hud, alpha)`
   draws background -> tiles -> objects -> HUD -> bottom msg/caption/message
   box/text page into one buffer (engine.cpp:2860-3003).
2. `expand_palette()` converts indices to ARGB at 320x200.
3. `filter_smooth()` / `filter_crt()` run at 320x200.
4. `screen->present(argb, 320, 200)` -> `jill_scale::compute_fit()` -> streaming
   texture -> `SDL_RenderCopy` into the fit rect (screen_sdl.cpp:599-661).

Useful facts:

- World space is pixels: board 128x64 tiles = 2048x1024 px; 1 tile = 16 px.
- The world loop is already camera-relative (`c*16 - cam_x_ + view_x()`,
  `o.x - cam_x_ + view_y()`), and culling already uses `view_w()`/`view_h()`
  (engine.cpp:2921-2924) and `sim_view_w()` (engine.cpp:799).
- `Framebuffer::W/H` are compile-time constants used by the HUD, menus, editor,
  touch overlay and the mouse-mapping helpers (screen_sdl.cpp:330, 412, 474).
- Every art blit is 1 source pixel = 1 dest pixel (`draw_shape`,
  engine.cpp:4770).
- Interpolation, stereo shifts and the editor camera are all in world pixels.
- The engine already has scale-aware text machinery for the modern HUD
  (`render_hud_modern_scaled(pct)` + `draw_shape_text_pct`, engine.h:576,
  engine.cpp:3640), so a genuinely hi-res HUD is possible later.
- `present_renderer(argb, w, h)` is already generic in w/h; only the
  pointer->frame mapping helpers assume 320x200.

Note: the original page is 320x200 (the "240" in the request is the 4:3
display height). Surface candidates keep the same 1.6:1 shape: 640x400,
960x600, 1280x800.

## Options, cheapest first

### A. Presenter-only (no engine change)
New scaler/filter/window options over the existing 320x200 frame. Cheapest, but
no extra detail and no camera zoom - does not meet the goal. Useful only as a
stopgap.

### B. Engine-side zoom into the existing 320x200 buffer (zoom in only)
Add a `zoom` to the world pass: shapes blit as `ceil(zoom)` blocks, camera
extent becomes `320/zoom` x `200/zoom`, HUD stays pixel-identical. Gives a real
"camera zoom in" with ~1-2 days of work and no presentation changes. Cannot
zoom out (there are not enough pixels to show more world) and the presenter
still magnifies the same 5x at 1080p, so it stays blocky.

### C. Hi-res world surface + UI composite (recommended)
Decouple three things that are currently welded together: the **world render
size**, the **zoom** (how much world is visible) and the **UI size**.

- New `Surface { int w, h; std::vector<uint8_t> px; }` with runtime size;
  `Framebuffer` stays as the 320x200 UI/reference type so every existing
  caller (HUD, menus, story, splash, editor, overlays) is untouched.
- Split `Engine::render()` into `render_world(Surface&)` (bg -> tiles ->
  objects, incl. the interpolation save/restore) and `render_ui(Framebuffer&)`
  (HUD, bottom msg, caption, message box, text page). `render()` keeps calling
  both into one 320x200 buffer for classic mode - a mechanical refactor.
- World transform: `screen = world*zoom - cam*zoom`. Blits become
  scale-aware: for each source pixel compute its destination rect from the
  float mapping (`x0 = floor((wx+sx)*z - camx*z)`, `x1 = floor((wx+sx+1)*z - camx*z)`).
  This "stretchy nearest" handles zoom in and out, keeps neighbouring shapes
  seam-free (they share the world grid), and costs one division-free rect per
  source pixel. Per-destination-pixel sampling is the alternative if we later
  want box-filtered zoom-out (needs RGB, not palette indices, to average).
- Camera: `cam_x_`/`cam_y_` stay in world pixels (interpolation is free);
  add `cam_zoom_`; `view_w()/view_h()` return `surface_w/zoom`; clamp cam to
  `[0, board_px - view]`; when zoom is small enough that the view exceeds the
  board (board is 2048x1024, so below ~0.31 for a 640x400 surface) either
  clamp or centre and fill outside with a backdrop colour.
- Presentation: world Surface -> `expand_palette` -> ARGB at 640x400; UI
  Framebuffer -> ARGB at 320x200; upscale both into the same fit rect with two
  `jill_scale::Scaler` passes (UI scaled by `render_scale * fit_scale` so the
  HUD keeps a constant physical size regardless of zoom), then filters and the
  touch overlay at output resolution. One `present()` per frame.

Net effect: zoom 1.0 on a 640x400 surface shows 640x400 world px (2x the
classic area, each world pixel ~2.7 output px at 1080p - sharper than
point-sampling the old frame); zoom 2.0 shows the classic 320x200 window with
half the presenter magnification; zoom 0.5 shows 1280x800 world px (4x area).

### D. Extensions on top of C
- 16:9/16:10 surface (640x360, 852x480) so the presenter stops pillarboxing;
  needs the UI layer re-anchored (HUD is laid out for 320x200) - the existing
  `.hudlayout` + `draw_text_pct` machinery is the natural place to build a
  widescreen HUD.
- A real hi-res HUD (crisper text) using `render_hud_modern_scaled`.
- Auto-zoom (zoom out at speed, in when slow, with hysteresis).

## Zoom semantics and controls (needs a decision)

- Define zoom as "world pixels visible per surface pixel", or expose presets in
  player-friendly terms: `OUT` (more area), `1x` (classic window), `2x`, `3x`.
- Controls: `+`/`-` keys, a VIDEO menu row, gamepad shoulder/L2-R2 or
  shoulder+D-pad, persisted in the ini next to `[video] scaler/filter`.
- Optional snapping of cam to `1/zoom` to stop 1 px shimmer; optional
  "quick zoom" toggle for a board overview.
- The editor wants the same knob (board overview at zoom out, pixel work at
  zoom 1). It already owns `cam_x_/cam_y_`, `cursor_size_`, the touch grid and
  `set_mouse`, so it needs the world->screen transform plus mouse mapping
  through zoom. Keep the editor on classic rendering if this gets expensive.

## Cost and risk

- Perf: at 64x400 the frame is 4x the pixels of 320x200 before the presenter
  even runs, and the UI layer is a second scaler pass. Desktop is fine; Vita
  (CPU scaler, vblank-locked present), Xbox (direct FB writes) and PS4 need
  gating: modern off by default, and `render_scale <= 2` there. The existing
  Xbox FB bandwidth benchmark in screen_sdl.cpp is the tool for measuring this.
- `filter_smooth`/`filter_crt` are tuned per 320x200 pixel; at hi-res they must
  be run after the upscale or their kernels scaled, or they will look wrong.
- Zoom-out aliasing: palette indices cannot be averaged, so zoom below 1 is
  nearest-neighbour (shimmer). Acceptable at first; box-filter later in RGB.
- Debug/screenshot paths (`--dump`, first_frame.ppm, `window_to_frame`) assume
  320x200; they need the modern dimensions or should stay classic-only.
- Stereo renders twice and composes at the end (`compose_stereo`); it composes
  at whatever resolution the frame is, so it works, but the per-layer shift
  should be expressed in world pixels and multiplied by zoom.

## Theory notes

### The transform, formally
Let `p` be a world pixel, `c` the camera, `z` the zoom, `S` the surface
(`Sw x Sh`):

```
screen = (p - c) * z
visible world rect = [c, c + Sw/z] x [c_y, c_y + Sh/z]
```

A shape blit at world origin `o` with an `w x h` source image writes, per source
pixel `(i,j)`, the destination rect
`[ floor((o+i-c)*z), ceil((o+i+1-c)*z) )` (same on y) in the source palette
index (skipping `0 = transparent`). This one primitive ("stretchy nearest") is
correct for every `z > 0`:

- `z >= 1`: each world pixel becomes a `>= 1` px block, so no art is ever
  dropped and neighbouring shapes stay seam-free (they share the world grid, so
  the rect splits agree across shape borders).
- `z < 1`: rects go empty and world pixels get dropped - the zoom-out
  aliasing problem, see below.

### What "higher native resolution" actually buys (honest version)
The art is fixed 16 px tiles in a 256-colour page, so a bigger surface cannot
add detail; the detail ceiling is the source art. What it buys:

- **Zoom range.** Surface `= k x 320x200`, zoom `z`: you see `k*320/z` world px
  across. `z = 1` shows `k` times the classic area; `z > 1` zooms in; `z < 1`
  zooms out. This is the only way to change how much world is visible.
- **A smaller final stretch.** Total magnification at 1080p becomes
  `z * (fit_h / Sh)` instead of a flat 5x, so the presenter's nearest/bilinear
  choice matters less and block edges sit on surface granularity.
- **Layout room.** Decoupling surface size from UI size is what later allows a
  16:9 surface (640x360 shows ~36% more horizontal world, and board is 2048 px
  wide) and a re-anchored HUD - without touching the world pass again.

### Sub-pixel camera and shimmer
`cam_x_` is integral in world pixels, but high-framerate interpolation blends
`prev_cam_x_`/`cam_x_`, so the camera *is* fractional at present time. With a
fractional `c`, the rect grid above shifts slightly every frame: block widths
stay ~`z` but positions wobble by 1 px - visible shimmer at any zoom. Fixes:
snap the blended camera to a multiple of `1/z` (cheap, kills the wobble), or
only snap when `z >= 2` (sub-pixel motion then reads as smooth motion).

### Zoom-out filtering (the palette problem)
A destination pixel covering 2+ source pixels cannot be averaged in *palette
index* space - averaging indices is meaningless. Three options, in order of
cost:
1. **Nearest** (the primitive above): shimmer, but zero extra cost.
2. **Ordered dither** between the two nearest source indices - retro look,
   ~free.
3. **Box filter then requantise**: convert to RGB, box filter, quantise back to
   the 256-colour palette. The port already owns exactly this machinery for
   external art (`set_external_palette` + `visuals->build(... ext_palette_)`),
   so filtered zoom-out is a reuse, not new code. Pre-filtered "mip" versions of
   the tile art (built once at load) are the cheaper variant.

### Auto-zoom (if wanted later)
Drive `z` from a spring/damper on camera velocity with hysteresis and clamps;
output feeds the same `z` transform, so it composes with manual zoom (manual
input overrides auto, with a fade back). No structural change needed.

### Editor zoom is a different (cleaner) problem
The editor's buffer is already zoned: top bar (12 px), board canvas, bottom bar,
plus palette windows popped over the canvas. So the editor needs **no UI
composite**: zoom only the canvas rect `(0, 12, 320, h-12)`, then draw the bars
and popups at 1:1 on top exactly as today. Consequences:

- The cursor outline, grid overlay and object anchors must be drawn *after* the
  world pass, in canvas space, with the same transform (a 1 px outline becomes
  `1/z_c` world px).
- Mouse mapping becomes `world = cam_c + (canvas_px - origin) / z_c`; hit tests
  stay in world AABBs (already are), tile painting still snaps to 16.
- Zoom *out* is less useful here because the minimap is already a 1:1 overview;
  the editor's real win is zoom *in* - a 4 px cursor cell becomes 8-12 canvas
  px, which is what shape-less object placement actually needs.

### Cost model (why platform gating is needed)
Per frame at surface 640x400, zoom 1, 1080p output:
- world pass ~256k index writes (1000 visible tiles) + ~13k object px,
- palette expansion 256k px,
- UI composite (320x200 -> 640x400) 256k px,
- present: surface -> output ~1.7M px (x2 if the UI is a second Scaler pass).
Today the present stage alone is ~1.7M px, so modern mode roughly doubles the
rasterisation work. Desktop is fine; Vita (CPU scaler, vblank-locked present),
Xbox (direct framebuffer writes) and PS4 should default modern off with
`render_scale <= 2`. The existing Xbox framebuffer bandwidth benchmark in
screen_sdl.cpp is the right tool to measure before committing.

### Late hi-res HUD, honestly
A truly hi-res HUD is mostly a *layout* and *art* question, not a rendering one:
the existing `render_hud_modern_scaled(pct)` only block-scales the 8x8 shape
font, so "hi-res text" either stays blocky or needs new glyph art (a real font
at 12-16 px). Expect the win to be layout room (a widescreen health/score bar)
rather than glyph crispness.

## Suggested milestone order

1. `Surface` + `render_world`/`render_ui` split (classic still renders 320x200
   into one buffer - no behaviour change).
2. Scale-aware blit + `zoom_` + camera extent/clamp (option B lands here and is
   playable).
3. Hi-res surface + two-layer composite + `[video]` options and hotkeys
   (option C).
4. Platform gating + perf passes; then optional D items.

## Open questions for the user

1. Zoom only in (option B first), or full in/out (option C)?
2. Should the HUD/menus stay pixel-identical 2x art (simple, retro), or scale
   independently of zoom (more modern), or eventually render hi-res?
3. Is 640x400 (2x) enough as the default surface, with 960x600/1280x800 as
   options?
4. Same treatment for the JILL MAKER editor, or gameplay only for now?