#pragma once
#include <map>
#include <string>

struct Options {
    int episode = 0;            // 0 = first installed game, N = games[N-1]
    std::string game;           // --game ID: manifest id, wins over episode
    std::string games_dir;      // --games DIR: manifest directory (default games)
    std::string profiles_dir;   // --profiles DIR: runtime profiles (default profiles)
    bool list_games = false;    // --list-games
    // External enhanced-asset packs: `<external_dir>/<pack>` or `<pack>.zip`.
    std::string external_dir = "external";  // --external DIR
    std::string pack;           // --pack ID: mounted at start-up
    bool list_packs = false;    // --list-packs
    std::string data_dir;       // --data DIR: overrides the manifest's directory
    // [paths] in jill.ini: per-game id -> asset directory.  Missing entries
    // keep the manifest's local default (jillt / ONESIM).
    std::map<std::string, std::string> data_paths;
    std::string board;          // empty = the game's first board
    std::string palette;        // optional raw 768-byte VGA palette
    int ticks = 0;              // > 0 = headless, run that many updates
    std::string dump;           // optional PPM of the final headless frame
    std::string dump_splash;    // optional PPM prefix for the splash pages
    std::string dump_objects;   // optional text table of the object list
    std::string dump_map;       // optional text dump of the live tile map
    bool classic_camera = true;   // --no-classic-camera: centred follow camera
    int camera_x = -1;          // --camera X,Y: force the dump camera
    int camera_y = -1;
    int start_x = -1;           // --start X,Y: headless player warp
    int start_y = -1;
    int level = -1;             // --level N: headless header level id override
    int scale = 3;              // windowed integer scale (1..6)
    int scaler = 0;             // 0 integer, 1 fractional, 2 vertical, 3 bilinear
    int pixel_aspect = 1;       // 1 DOS 4:3 (non-square pixels), 0 square
    bool widescreen = false;    // --widescreen: wider game view, more tiles
    int high_fps = 60;          // presentation rate: 0 = 18.2 Hz, else 60..144
    bool interpolate = true;    // legacy toggle; follows interpolation_pct
    int interp_pct = 100;       // --interpolation N: 0 snap, 100 full smoothing
    int interp_mode = 0;        // --interp-mode M: 0 linear, 1 smoothstep, 2 ease-out
    bool fps_counter = false;   // VIDEO menu: frame-rate counter overlay
    int filter = 0;             // 0 none, 1 smooth, 2 CRT, 3 CRT crisp, 4 CRT blurry
    int blur = 35;              // --blur N: smooth/CRT blur amount, 0..100
    int color_mode = 0;         // --color-mode: 0 VGA, 1 EGA, 2 CGA
    int playfield_zoom = 100;   // --playfield-zoom/--ant-mode N: 75..100 percent
    int ant_sharpness = 0;      // --ant-sharpness N: 0..100 bilinear sharpness
    std::string renderer = "auto";  // PS4 display: auto, gl or sdl
    bool debug = false;         // PS4 only: FPS/profiler overlay (--debug)
    // PS4 diagnostic: leave straight after the main loop, before any teardown.
    // Bisects a quit crash between "our cleanup" and "kernel process exit".
    bool ps4_quit_raw = false;  // [debug] quit_raw
    int stereo = 0;             // --stereo MODE: 0 off, 1 interlaced, 2 SBS
    int stereo_depth = 2;       // --stereo-depth N: eye separation in pixels
    int stereo_convergence = 0; // --stereo-convergence N: pull both eyes inward
    int window_mode = 0;        // 0 windowed, 1 fullscreen, 2 borderless
    int resolution = 0;         // 0 desktop, else index into kResolutions
    int resolution_w = 0;       // --resolution WxH, resolved at start-up
    int resolution_h = 0;
    int items = 0;              // --items N: debug, start with N knives
    int gems = 0;               // --gems N: debug, start with N gems
    bool blade = false;         // --blade: debug, spawn one SPINBLAD
    int morph = -1;             // --morph N: debug, transform (0, 4..7)
    int face = 0;               // --face N: debug, force facing (-1/1)
    bool fire = false;          // --fire: debug, press throw on the first tick
    int text_page = 0;          // --text-page N: open a .vcl page at start
    std::string macro_file;     // --macro NAME: replay a recorded .mac script
    int watch_tile = -1;        // --watch-tile N: headless, dump one tile record
    int max_knives = 3;         // --max-knives N: enhancement default (3/5)
    int hud_bg = -2;            // --hud-bg: palette index, -2 suit, -3 vibrant
    int hud_text = 7;           // --hud-text: HUD label colour palette index
    int hud_health = -1;        // --hud-health: -1 original pips, else palette
    int hud_frame = 0;          // --hud-frame: 0 current, N = games[N-1] art
    std::string hud_panel;      // --hud-panel NAME: external HUD panel
    std::string hud_layout;     // --hud-layout NAME: autoload/pack .hudlayout
    int menu_frame = -1;        // --menu-frame: -1 theme, 0 current, N = game
                                // N > game count = external border N-games-1
    std::string menu_font;      // --menu-font NAME: external font set
    bool music = true;          // --no-music: keep the CMF player silent
    int music_volume = 80;      // --music-volume N: 0..100
    bool sfx = true;            // --no-sfx: keep sampled effects silent
    int sfx_volume = 80;        // --sfx-volume N: 0..100
    bool pc_speaker = false;    // --pc-speaker: 1-bit square-wave effects
    int pad_deadzone = 25;      // [controls] deadzone: 0..50 percent of full tilt
    bool touch = true;          // [touch] enabled: on-screen controls (Android)
    int hud_font_scale = 100;   // [hud] font_scale: 50..200 percent
    bool hud_damage_flash = true;   // [gameplay] hud_flash: red panel flash
    bool jill_damage_flash = false; // [gameplay] jill_flash: red sprite stipple
    int midi_device = -1;       // --midi N: system MIDI out, -1 = OPL2
    bool list_midi = false;     // --list-midi: print devices and exit
    std::string dump_music;     // --dump-music FILE: render a CMF to WAV
    bool audio_check = false;   // --audio-check: open the device, report levels
    std::string music_file;     // --music-file NAME: track for --dump-music
    double music_seconds = 10.0;  // --music-seconds N
    bool fullscreen = false;    // legacy alias for window_mode = 1
    bool hud_classic = true;    // --no-classic-hud: use the minimal HUD instead
    bool hud_hidden = false;    // --no-hud: hide the HUD entirely
    bool input_lag = false;     // --input-lag: show interpolation/response overlay
    bool perf_overlay = false;  // --perf-overlay: show per-stage timings
    bool hud_portrait = true;   // --no-portrait: hide the dialog portrait
    bool invincible = false;    // --invincible: debug no-damage mode
    int super_jump = 0;         // --super-jump N: cheat, minimum feather count (0..15)
    int menu_theme = 1;         // --menu-theme N: 0 plain, 1 = Jill of the Jungle, N = games[N-1] intro board
    int splash = -1;            // --splash N: -1 auto, 0 off, N = games[N-1]
    int save_slot = -1;         // --save N: headless debug, write save slot N
    int load_slot = -1;         // --load N: load save slot N before running
    bool fire_crouched = false; // --fire-crouched: enhancement default
    bool retain_items = false;  // --retain-items: enhancement default
    bool fast_dialogs = false;  // --fast-dialogs: shorter, revealing messages
    bool air_jump_buffer = true;  // --no-air-jump-buffer: edge-triggered jump
    bool minimap = false;       // --minimap: board overview overlay
    bool animated_water = true; // --no-animated-water: freeze water tiles
    // One combined music preset: 0 NUKED, 1 FMOPL, 2 WORX, 3 FMDRV.
    // The old opl_core / cmf_player / patch_set keys are still accepted as
    // fallbacks when music_mode is absent from jill.ini.
    int music_mode = 0;
    bool center_fish_shot = false; // --center-fish-shot: vertical fish shot
    int respawn_mode = 0;      // --respawn N: 0 checkpoint, 1 level start, 2 none
    bool phoenix_water_death = true; // --no-phoenix-water-death: splash only
    bool throw_from_vines = false; // --throw-from-vines: throw while climbing
    bool turtle = false;       // --turtle: Jill 3-style half-speed mode
    int player_look = 0;       // --jill-look N: 0 default, N = game N, -1 pack
    int player_suit = 0;       // --jill-colour N: 0 default, 1..8 presets
};

int run_app(const Options& opt);
