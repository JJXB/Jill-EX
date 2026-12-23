#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "board.h"
#include "external.h"
#include "framebuffer.h"
#include "game.h"
#include "macro.h"
#include "profile.h"
#include "shapes.h"
#include "textpages.h"
#include "tiles.h"

struct InputState {
    int h = 0;       // -1 / 0 / +1, like DGROUP input+0
    int v = 0;       // -1 / 0 / +1
    bool btn1 = false;  // edge, after latch
    bool btn2 = false;
};

// The game state and the per-frame update pass.  Data layout and order follow
// docs/jill1-player-physics.md; every episode value comes from ProfileDef.
class Engine {
public:
    // `game` supplies the asset set; its `profile` supplies the compiled
    // engine data (kinds, handler tables, anchors, item icons).
    bool init(const GameDef& game, std::string& err);
    // `level_override` sets the board's level id before captions/spawn logic;
    // the demo tables use it to reproduce the intro CHECKPT level ids.
    bool load_board(const std::string& name, std::string& err,
                    int level_override = -1);
    // Load a board from an explicit filesystem path (e.g. a JILL MAKER file
    // under editor/<game>/).  Board-relative asset names still resolve against
    // the game's data directory.
    bool load_board_file(const std::string& path, std::string& err,
                         int level_override = -1);
    // Place the player on the CHECKPT whose p13 matches `level` (the
    // 26F4:04C7 spawn routine).  Used after initial/demo loads; warps call it
    // internally.
    bool spawn_at_checkpoint(int level) { return place_at_checkpoint(level); }
    // Save/restore (original hotkeys S/R and the front-end menu).  A save is
    // the live board written in the on-disk board layout, exactly like the
    // original JN1SAVE.n files.
    bool save_game(int slot, std::string& err);
    bool load_game(int slot, std::string& err);
    // Ending marker: a state-3 CHECKPT ends the sequence and asks the front end
    // to return to the main menu.
    bool take_ending() {
        const bool v = ending_done_;
        ending_done_ = false;
        return v;
    }
    // Replay a recorded `*.mac` input script (the `&end*.mac` ending macros
    // and the attract demos).  Returns true if the file opened and contained
    // at least one record.
    bool start_macro(const std::string& name);
    // Replay an in-memory record list (the external demo studio loads and
    // edits `*.mac` files itself, then hands the result over).  Records are
    // stable-sorted by tick and playback restarts from tick 0.  `name` is the
    // source script when known, so the demo RNG stream offset is applied just
    // like start_macro().
    bool set_macro_records(std::vector<MacroRecord> records,
                           const std::string& name = std::string());
    // True while the scripted inputs are still being fed to the update.
    bool macro_active() const { return macro_playing_; }
    // The record list being played (empty after stop_macro()).
    const std::vector<MacroRecord>& macro_records() const { return macro_; }
    // Index of the next record to apply; also the count applied so far.
    int macro_index() const {
        return static_cast<int>(macro_pos_);
    }
    // Live input the engine is feeding the update (recorded or polled).
    const InputState& input() const { return in_; }
    // Last ASCII key recorded by the macro (0 = none).  Reserved for future
    // menu/special-key scripts; the app may consume it with take_macro_key().
    int macro_key() const { return macro_key_; }
    int take_macro_key() {
        const int key = macro_key_;
        macro_key_ = 0;
        return key;
    }
    // Playback progress, for debug overlays and future replay tools.
    int macro_tick() const { return macro_tick_; }
    int macro_duration() const { return macro_last_; }
    // Stop playback and hand control back to the normal input poller.
    void stop_macro();
    int save_slots() const {
        const int slots = game_.save_slots > 0
                              ? game_.save_slots
                              : (profile_ && profile_->save_slots > 0
                                     ? profile_->save_slots
                                     : 6);
        return slots > 6 ? 6 : slots;
    }
    // Empty when the slot has no file yet.
    const std::string& save_label(int slot) const;

    void set_input(int h, int v, bool btn1_down, bool btn2_down);
    void tick();    // with_hud = false draws only the board (used for the menu theme
    // backdrops, which must not include a HUD bar).  `alpha` blends the
    // previous logic tick into the current one for high-framerate modes.
    void render(Framebuffer& fb, bool with_hud = true, float alpha = 1.0f);
    // Stereoscopic eye separation.  Only the board layers move: the backdrop
    // stays fixed and tiles move half as far as objects, so the two views have
    // a simple depth order.  HUD/UI are unaffected.
    void set_stereo_shift(int pixels) { stereo_shift_ = pixels; }
    int stereo_shift() const { return stereo_shift_; }
    // Moves the stereo convergence plane toward the viewer.  Positive values
    // pull both eye images inward by the same amount (including the board
    // backdrop), reducing how far apart the two views sit.
    void set_stereo_convergence(int pixels) {
        stereo_convergence_ = pixels;
    }
    int stereo_convergence() const { return stereo_convergence_; }
    // Build the draw list for an arbitrary camera and render once.  Used by the
    // menu/splash backdrops, which are not tied to the player's position.
    void render_at(Framebuffer& fb, int x, int y, bool with_hud = false);
    // Ending slides always use the full 320x200 board view, even when the
    // in-game HUD is CLASSIC (which otherwise offsets/clips the viewport).
    void render_at_fullscreen(Framebuffer& fb, int x, int y) {
        const bool saved = hud_classic_;
        hud_classic_ = false;
        render_at(fb, x, y, false);
        hud_classic_ = saved;
    }
    // Menu backdrops can use a board as artwork only: hide the TEXT6/TEXT8
    // objects so their captions do not end up baked into the backdrop.
    void set_hide_text_kinds(bool on) { hide_text_kinds_ = on; }
    // External pack overrides (sprite frames, tile art, board backgrounds,
    // extra menu themes).  Null/shared-empty disables them.
    void set_external_visuals(std::shared_ptr<const ExternalVisuals> visuals) {
        ext_visuals_ = std::move(visuals);
    }
    const ExternalVisuals* external_visuals() const {
        return ext_visuals_.get();
    }
    // Carry packed art/palette over when swapping to a fresh Engine for a
    // different episode.
    void adopt_external_state(const Engine& other) {
        ext_visuals_ = other.ext_visuals_;
        for (int i = 0; i < 768; ++i) {
            ext_palette_[i] = other.ext_palette_[i];
        }
    }
    // Palette used to quantise external art (0..255 per channel, 768 bytes).
    void set_external_palette(const uint8_t rgb[768]);
    // Rebuild `ext_visuals_` for a pack.  Returns false when nothing applied.
    bool apply_external(const ExternalAssets& assets, const uint8_t rgb[768]);
    // Classic presentation can borrow another installed game's shape bank, so
    // Jill 1's HUD frame or another episode's shape-7 menu window can be used
    // over the running game's art.  Null (or the current game) restores the
    // game's own bank.
    bool set_hud_frame_game(const GameDef* game, std::string& err);
    // Classic menu backdrop (shape 3) and menu window (shape 7) are separate:
    // THEME selects the backdrop's source independently of BORDER.
    bool set_classic_frame_game(const GameDef* game, std::string& err);
    bool set_menu_frame_game(const GameDef* game, std::string& err);
    // Draw the original screen frame/title strip.  Reused by the CLASSIC HUD
    // and the CLASSIC menu style.  `menu` selects the menu frame source.
    void draw_classic_backdrop(Framebuffer& fb, const std::string& title,
                               bool menu = false);
    // Draw the original window border from shape entry 7 (8x8 nine-slice).
    void draw_menu_window(Framebuffer& fb, int x, int y, int w, int h);
    // The original HUD (pips, HEALTH/SCORE/LEVEL text, key icons) is optional:
    // the port keeps its minimal pip strip unless this is enabled.
    void set_hud_classic(bool on) { hud_classic_ = on; }
    bool hud_classic() const { return hud_classic_; }
    // Hide the HUD completely (full 320x200 view; no top bar or side panel).
    void set_hud_hidden(bool on) { hud_hidden_ = on; }
    bool hud_hidden() const { return hud_hidden_; }
    // Board window the current HUD leaves for the world (public for the level
    // editor, whose playtest has to line its camera up with the in-game view).
    int board_view_w() const { return view_w(); }
    int board_view_h() const { return view_h(); }
    // "Ant Mode" zoom, 75..100 percent.  Below 100 the world camera is widened
    // so more of the level is visible; the HUD and simulation stay at 1:1.
    // Keep the camera rectangle inside the 128x64 tile board.
    void clamp_camera();
    void set_playfield_zoom(int percent) {
        playfield_zoom_ = std::max(75, std::min(100, percent));
    }
    int playfield_zoom() const { return playfield_zoom_; }
    // Sharpness of the always-bilinear playfield composite: 0 = softest,
    // 100 = effectively nearest.  The playfield no longer has a scaler choice.
    void set_ant_sharpness(int value) {
        ant_sharpness_ = std::max(0, std::min(100, value));
    }
    int ant_sharpness() const { return ant_sharpness_; }
    // DAC used to quantise bilinear blends back to a palette index.
    void set_display_palette(const uint8_t rgb[768]);
    // Draws a wider world view offscreen and composites it into the playfield.
    void compose_zoomed_world(Framebuffer& fb);
    // Damage feedback: red panel flash (original, default on) and an optional
    // red Jill sprite stipple (default off).
    void set_hud_damage_flash(bool on) { hud_damage_flash_ = on; }
    bool hud_damage_flash() const { return hud_damage_flash_; }
    void set_jill_damage_flash(bool on) { jill_damage_flash_ = on; }
    bool jill_damage_flash() const { return jill_damage_flash_; }
    // Selected external HUD panel (empty = the pack's classic/modern default).
    void set_hud_panel(const std::string& name) { hud_panel_ = name; }
    const std::string& hud_panel() const { return hud_panel_; }
    // Selected `.hudlayout` from a pack/autoload (empty = built-in classic HUD).
    void set_hud_layout(const std::string& name) { hud_layout_ = name; }
    const std::string& hud_layout() const { return hud_layout_; }
    // Selected external menu border (index into ExternalVisuals::borders()).
    void set_menu_border_ext(int index) { menu_border_ext_ = index; }
    int menu_border_ext() const { return menu_border_ext_; }
    // Selected external font set (empty = the game's own font).
    void set_font_name(const std::string& name) { font_name_ = name; }
    const std::string& font_name() const { return font_name_; }
    // Original Jill 3 TURTLE option: run the game logic at half speed.  The
    // first tick after enabling runs a normal update so interpolation starts
    // on a fresh prev/current pair.
    void set_turtle(bool on) {
        if (on && !turtle_) {
            turtle_skip_ = true;
            slow_phase_ = 0;
        }
        turtle_ = on;
    }
    bool turtle() const { return turtle_; }
    // Draw the character portrait beside level-title dialogs (HUD option).
    void set_hud_portrait(bool on) { hud_portrait_ = on; }
    bool hud_portrait() const { return hud_portrait_; }
    // Debug fly: arrow keys reposition the player directly (no collision or
    // gravity) so level elements can be tested quickly.
    // 0 = off, 1 = slow (8 px every 4 ticks), 2 = fast (8 px every tick);
    // movement is locked to the 8 px grid so the hero never misaligns.
    void set_debug_fly(int mode) {
        debug_fly_ = mode < 0 ? 0 : (mode > 2 ? 2 : mode);
        debug_fly_tick_ = 0;
    }
    int debug_fly() const { return debug_fly_; }
    static const char* debug_fly_label(int mode) {
        return mode == 2 ? "FAST" : (mode == 1 ? "SLOW" : "OFF");
    }
    // Debug invincibility: player_kill becomes a no-op (F5 toggles, --invincible
    // starts with it on).  Nothing else in the update path changes.
    void set_invincible(bool on) { invincible_ = on; }
    bool invincible() const { return invincible_; }
    // Mirrors the original's `designflag`: true while the level editor is open
    // (but not during a playtest).  Controls MAPDEMO pinning and DOOR markers.
    void set_design_mode(bool on) { design_mode_ = on; }
    bool design_mode() const { return design_mode_; }
    // JUNGLE.C adds a MAPDEMO object on the fly while a recorded demo plays
    // if the board has none.  The watermark draws "DEMO" (DX=0) unless the
    // board already supplies a "MAP" one (DX=1).
    void ensure_demo_watermark();
    // Optional gameplay enhancements (main menu > Options > Enhancements).
    // The original cannot fire while crouched because crouching clears the
    // facing field; this keeps the last facing direction instead.
    void set_fire_while_crouched(bool on) { fire_while_crouched_ = on; }
    bool fire_while_crouched() const { return fire_while_crouched_; }
    // Original behaviour is to lose keys/weapons when a level is exited; this
    // enhancement keeps the inventory across board warps instead.
    void set_retain_items(bool on) { retain_items_ = on; }
    bool retain_items() const { return retain_items_; }
    // A new game always starts with no gems, even when the same Engine object
    // is reused after a previous run.
    void reset_gems() { gems_ = 0; }
    // Enhancement: the original caps knife pickups at 3; allowing 5 is optional.
    void set_max_knives(int n) { max_knives_ = (n >= 5) ? 5 : 3; }
    int max_knives() const { return max_knives_; }
    // Enhancement: default off means a jump pressed while airborne is consumed
    // (holding jump does not auto-jump on landing, i.e. no air buffer).  On
    // keeps the original hold-to-bounce behaviour.
    void set_air_jump_buffer(bool on) { air_jump_buffer_ = on; }
    bool air_jump_buffer() const { return air_jump_buffer_; }
    // Enhancement: small 1-px-per-tile board overview in the lower-right corner.
    void set_minimap(bool on) { minimap_ = on; }
    bool minimap() const { return minimap_; }
    // Debug: reproduce the original's edge-triggered scrolling camera
    // (1FAE:000D) instead of the port's centred follow.  Used to compare
    // recorded output against the original frame for frame.
    void set_classic_camera(bool on) { classic_camera_ = on; }
    // Enhancement (default ON): cycle the four-frame water tile groups.  The
    // original tile hook animates 0x190..0x1A5 on odd sub-frames; retail
    // releases differ over whether the water is animated at all.
    void set_animated_water(bool on) { animated_water_ = on; }
    bool animated_water() const { return animated_water_; }
    // Enhancement: centre the fish form's shot vertically on the player.
    void set_center_fish_shot(bool on) { center_fish_shot_ = on; }
    bool center_fish_shot() const { return center_fish_shot_; }
    // Death respawn behaviour.  0 = follow the level entrance CHECKPT's state
    // byte (original 26F4:04c7: 1 = reload the stashed level, 0 = respawn in
    // place keeping the live board), 1 = always reset to level start,
    // 2 = never reset.  The default mirrors the base game.
    void set_respawn_mode(int mode) {
        respawn_mode_ = (mode < 0) ? 0 : (mode > 2 ? 2 : mode);
    }
    int respawn_mode() const { return respawn_mode_; }
    // Enhancement (default ON): the phoenix (bird) form dies when it touches a
    // waterfall / water body, matching the base game's hazard rules.
    void set_phoenix_water_death(bool on) { phoenix_water_death_ = on; }
    bool phoenix_water_death() const { return phoenix_water_death_; }
    // Enhancement (default OFF): allow throwing a weapon while climbing a vine
    // or ladder.  The original only permits it in states 0 and 2.
    void set_throw_from_vines(bool on) { throw_from_vines_ = on; }
    bool throw_from_vines() const { return throw_from_vines_; }
    // Jill Select: draw normal Jill with another episode's player colour table.
    // look 0 = the running game, otherwise 1..N = games[N-1].  `suit` 0 keeps
    // the look's own colours; 1..8 are the custom presets.  A negative look
    // selects the external pack's `sprites/player` sheet.
    bool set_player_look(int look, const std::string& shape_path);
    void set_player_look_external(bool on);
    bool player_look_external() const { return player_look_external_; }
    void set_player_suit(int suit);
    int player_look() const { return player_look_; }
    int player_suit() const { return player_suit_; }
    // HUD background: a palette index, -1 = black, -2 = Jill's suit colour,
    // -3 = the vibrant/highlight shade of the suit.
    void set_hud_bg(int bg) { hud_bg_ = bg; }
    int hud_bg() const { return hud_bg_; }
    // HUD label/text colour (palette index, default 7 = white).
    void set_hud_text(int c) { hud_text_ = c & 0xFF; }
    int hud_text() const { return hud_text_; }
    // HUD health colour: -1 keeps the original pip art, 0..15 repaints the
    // health pips/flags in that palette index.
    void set_hud_health(int c) { hud_health_ = c; }
    int hud_health() const { return hud_health_; }
    // Resolve the configured background to a palette index (may derive the
    // per-episode suit shade from the player sprite on first use).
    int hud_bg_colour();
    int suit_vibrant_colour();
    // Cheat: treat the player as carrying at least N feathers (item 9, the
    // jump power-up), 0 = off, capped at 15.  The normal impulse formula is
    // used, so found feathers above N still increase the jump.
    void set_super_jump(int n) {
        super_jump_ = (n < 0) ? 0 : (n > 15 ? 15 : n);
    }
    int super_jump() const { return super_jump_; }
    // Cheat menu: refill the health bar to the apple maximum.
    void debug_heal() {
        header_[2] = 8;
        header_[3] = 0;
    }
    // Bottom-of-screen message line (the original's _putbotmsg, 22AB:05b4).
    // Default life is 0x50 ticks with the text shown immediately; the "faster
    // dialogs" enhancement halves that and reveals the text 4 chars per tick.
    void put_bottom_msg(const std::string& text, int colour = 7);
    const std::string& bottom_msg() const { return msg_text_; }
    int bottom_msg_ttl() const { return msg_ttl_; }
    // Level-title caption currently queued/drawn (empty when none).
    const std::string& caption() const { return caption_; }
    // "Faster dialog boxes": 4 characters per tick instead of 1 for the level
    // caption and board text pages (the bottom message keeps its original
    // 0x50-tick lifetime).
    void set_fast_dialogs(bool on) {
        fast_dialogs_ = on;
        dialogs_per_tick_ = on ? 4 : 1;
    }
    bool fast_dialogs() const { return fast_dialogs_; }
    // Classic "Reminder" card: a titled shape-7 window centred over the
    // playfield.  Used by the help prompt and the start-of-game reminder.
    void show_message_box(const std::string& title, const std::string& text,
                          int ticks = 0x78);
    void close_message_box();
    bool message_box_open() const { return box_ttl_ > 0; }
    // Level-title dialog box is currently on screen.  While it is, tick()
    // freezes the world but keeps the caption reveal/hold timers running.
    bool caption_popup_active() const {
        return caption_ttl_ > 0 && !caption_.empty();
    }
    // Skip any pending caption/reveal (used for the static menu backdrop).
    void finish_dialogs() {
        caption_ttl_ = 0;
        msg_ttl_ = 0;
        box_ttl_ = 0;
        text_reveal_ = 0x400;
    }
    // --- text page viewer --------------------------------------------------
    // The `.vcl` text section holds help/hint/news pages (Jill) and the
    // Onesimus verses.  Page apples (kind 1 with state > 0) and F1 open it;
    // the world is frozen while it is up.
    bool text_pages_available() const { return pages_.has_pages(); }
    bool text_page_open() const { return page_open_; }
    int text_page_number() const { return page_number_; }
    // 0..39 (the bank's page-table index); a missing/empty page is ignored.
    void show_text_page(int number);
    void close_text_page();
    void scroll_text_page(int delta);
    void cycle_text_page(int dir);   // previous/next non-empty page
    // Headless testing aid: put the player at a pixel position and make that
    // the respawn point (used by --start).
    void warp_player(int x, int y);
    // Debug aid: spawn one SPINBLAD in front of the player (--blade).
    void debug_spawn_blade();
    // Debug aid: run a transformation token immediately (--morph).
    void debug_morph(int item) { morph_player(item); }
    // Debug aid: force the player's facing/direction (--face -1/1).
    void debug_face(int dir) {
        if (!has_player_) {
            return;
        }
        objects_[0].p0f = dir;
        objects_[0].p1b = dir;
        objects_[0].dx = dir;
    }
    // Fixed camera, used by the menu theme backdrops (and headless probes).
    void set_camera(int x, int y) {
        cam_x_ = x;
        cam_y_ = y;
        prev_cam_x_ = x;
        prev_cam_y_ = y;
    }
    // Front-end theme: 0 = plain port style, N = the N-th game's intro board
    // as the menu backdrop (the app clamps N to the installed game count).
    void set_menu_theme(int t) { menu_theme_ = (t < 0) ? 0 : t; }
    int menu_theme() const { return menu_theme_; }
    // Theme helpers: the board's most common solid / walkable tile id, and that
    // tile's decoded pixels, used to build the tiled menu frame.
    int theme_tile(bool solid) const;
    bool tile_pixels(int tile_id, std::vector<uint8_t>& px, int& w, int& h);
    // Headless testing aid: override the board header level id (--level) so
    // exits (`!`) can be exercised without walking the whole hub graph.
    void set_level_id(int id) {
        header_[0] = static_cast<uint8_t>(id & 0xFF);
        header_[1] = static_cast<uint8_t>((id >> 8) & 0xFF);
    }
    const uint16_t* item_icons() const { return profile_->item_icons; }
    // Shape id for an item icon/pip frame in the game's HUD icon bank.
    int icon_shape(int frame) const {
        return (game_.hud_icon_bank << 8) | (frame & 0xFF);
    }
    void draw_text(Framebuffer& fb, int x, int y, uint8_t colour, const char* s);
    // Percent-scaled 6-px text (100 = the original cell).  Used by the menus,
    // where the app owns the layout scale, and by the scaled HUD.  The advance
    // grows with the scale, so callers can measure with text_advance_pct().
    void draw_text_pct(Framebuffer& fb, int x, int y, uint8_t colour,
                       const char* s, int pct);
    static int text_advance_pct(int advance, int pct) {
        return std::max(1, (advance * pct + 50) / 100);
    }
    // In-game HUD text size (percent).  Applies to the modern top bar; the
    // classic 64-px panel keeps the original cells because 2x cannot fit.
    void set_hud_font_scale(int pct) {
        hud_font_scale_ = (pct < 50) ? 50 : (pct > 200 ? 200 : pct);
    }
    int hud_font_scale() const { return hud_font_scale_; }
    // 8-pixel font (bank 1), used by the start-up splash titles.
    void draw_text_8(Framebuffer& fb, int x, int y, uint8_t colour, const char* s);

    const GameDef& game() const { return game_; }
    const ProfileDef& profile() const { return *profile_; }
    const Board& board() const { return board_; }
    const std::vector<BoardObject>& objects() const { return objects_; }
    const BoardObject& player() const { return objects_.front(); }
    // Some shipped boards (Jill 3's `map.jn3` world map) have no player object.
    bool has_player() const { return has_player_; }
    const std::vector<int>& draw_order() const { return order_; }
    const std::string& board_name() const { return board_name_; }

    int cam_x() const { return cam_x_; }
    int cam_y() const { return cam_y_; }
    int health() const { return header_[2] | (header_[3] << 8); }
    int level_id() const { return header_[0] | (header_[1] << 8); }
    uint32_t score() const;
    int frame() const { return frame_; }
    std::string status() const;
    // Debug aid for tile-script work: the live record of one tile id.
    const TileInfo& tile(int id) const { return tiles_.at(id); }
    // Map cell (tile id only, without the 0xC000 redraw bits).
    int map_tile(int col, int row) const;

    // --- in-engine level editor -------------------------------------------
    // Replace the live map/objects/header from an edited Board.  Used by the
    // editor for previews and by the playtest toggle.  The board name and the
    // loaded asset bank stay unchanged.
    bool apply_editor_board(const Board& board);
    // Shape id for a kind's neutral editor icon (tileset << 8 | frame).
    // Returns -1 for kinds without art.
    int kind_icon_shape(int kind) const {
        const KindInfo& k = profile_->kind(kind);
        if (!k.tileset) {
            return -1;
        }
        const int frame = (kind == 0) ? 0x10 : 0;
        return (k.tileset << 8) | frame;
    }
    // Draw one shape frame.  Exposed for editor palettes/previews.
    void draw_shape(Framebuffer& fb, int shape, int x, int y, bool transparent);

    // --- engine services (used by the player handler) ---------------------
    // The header's item list caps at 15 entries (see add_item), so that is also
    // the largest number of feathers (item 9) a jump can be scaled by.
    // The original array holds 0x100 records; total-conversion boards can
    // start with more (JillE uses up to 258), so the port's runtime vector
    // allows the same generous ceiling as Board::kMaxObjects.
    static constexpr int kObjectLimit = Board::kMaxObjects;
    // Visible/active list.  The original caps it at 0xC0; mods with dense
    // boards can need more, so allow up to the object-pool ceiling.
    static constexpr int kActiveLimit = 0x180;
    static constexpr int kMaxInventory = 15;
    int add_obj(int kind, int x, int y);
    uint16_t cando(int i, int x, int y, uint16_t mask) const;
    void set_origin(int i, int x, int y);
    bool try_move(int i, int x, int y);   // 26F4:1E70
    bool just_move(int i, int x, int y);  // 26F4:1D73
    int move_obj(int i, int x, int y, bool exact = false);  // 26F4:1C89 _trymove (1/2/4/0)
    int crawl(int i, int dx, int dy);     // 26F4:1F35 _crawl
    bool fishdo(int i, int x, int y);     // 26F4:2605 _fishdo
    int inv_count(int id) const;
    bool del_item(int id);
    void add_item(int id);
    // Gems (item 3) are the only inventory item that follows Jill between
    // levels.  `gems_` is the authoritative unspent count; the header list is
    // rebuilt from it whenever a board is loaded, so a board file can never
    // hand out a free gem.
    void sync_gems_from_header();
    void apply_gem_count(int n);
    void player_kill(int amount, int dir);
    void respawn();
    // State byte (+0x0D) of the first CHECKPT whose p13 is the active level id;
    // mirrors 26F4:037d.  Returns -1 when the board has no entrance CHECKPT.
    int entrance_checkpoint_state() const;
    // Snapshot the live board so death can reset the level state (map,
    // objects and header).  Called at board load and when a CHECKPT is hit.
    void capture_level_snapshot();
    void capture_checkpoint_snapshot();
    // Put the player back at spawn_x_/spawn_y_ in the recover state.  Shared by
    // respawn() and by the deferred snapshot restore.
    void place_player_after_respawn();
    // Apply a queued board reset at the start of the next update pass, when no
    // handler is holding an object reference.
    void apply_pending_respawn_reset();
    // `_sound(priority, logical_id)`: the app drains the queue after a tick and
    // hands it to the sampled-effect voice.
    void sound(int priority, int id);
    std::vector<uint16_t> take_sound_requests();
    // Music requested by a CHECKPT string (`*name.ddt`).  The app polls this
    // after each update and hands the file to the CMF player.
    std::string take_music_request() {
        std::string s;
        s.swap(music_request_);
        return s;
    }
    void kill_obj(int i);                          // 26F4:1863 _killobj
    void add_score(int n, int x, int y);           // 26F4:1fb2 _addscore
    void explode1(int x, int y, int n);            // 1A41:09a8 (n x EXPL1)
    void explode2(int i);                          // 1A41:0930
    void hit_player(int i);                        // 26F4:25B8
    void killaward(int i);                         // 26F4:0091
    void stamp_footprint(int i);                   // 26F4:012D
    void set_obj_size(int i);                      // 26F4:020C
    int touch_bkgnd(int i, int x, int y);          // 26F4:27DD
    void send_trig(int trig, int code, int self);  // 26F4:20EF
    bool onscreen(int i) const;                    // 26F4:1DA8
    void pointvect(int i, int& dx, int& dy) const; // 26F4:06B4
    void vectdist(int a, int b, int& dx, int& dy, int speed) const;  // 26F4:263A
    int dist(int a, int b) const;                  // 26F4:2772
    int obj_w(int i) const { return objects_[static_cast<size_t>(i)].w; }
    int obj_h(int i) const { return objects_[static_cast<size_t>(i)].h; }

private:
    void tile_prepass();          // FUN_26f4_11d7
    void tile_touch(int i);       // FUN_26f4_23e1 (hazard tiles under an object)
    void tile_hook(int col, int row, int mode);  // FUN_1f28_0006
    void update_pass();           // FUN_26f4_12b9
    bool update_object(int i);
    bool trig_object(int i, int code, int self);  // action 3/4/5
    void player_update(int i);
    void tiny_update(int i);      // kind 23 TINY (map Jill)
    void form_update(int i);      // kinds 54-57 morphed Jill
    void morph_player(int item);  // 1FAE:2E61 transformation tokens
    void process_pending_warp();
    bool place_at_checkpoint(int level);
    void apply_macro_input();
    void compact_objects();
    void draw_minimap(Framebuffer& fb);
    void update_caption_for_level(int level);
    std::string save_path(int slot) const;
    void refresh_save_labels();
    bool on_hit(int a, int b);
    void player_draw(int i, Framebuffer& fb);
    void form_draw(int i, Framebuffer& fb);
    void draw_object(int i, Framebuffer& fb);
    void draw_player_shape(Framebuffer& fb, int shape, int x, int y,
                           bool transparent);
    void draw_flash_overlay(Framebuffer& fb, int shape, int x, int y);
    // classic_box() plus the damage flash fill (colour 4) over the interior.
    void classic_panel_box(Framebuffer& fb, int x, int y, int w, int h,
                           uint8_t accent);
    void build_player_remap();
    // Shape lookup: external pack override first, then the game's shape bank.
    const ShapeFrame* shape_frame(int entry, int index);
    // Classic frame lookup: selected game bank when set, else the normal path.
    const ShapeFrame* classic_hud_shape(int entry, int index);
    const ShapeFrame* classic_frame_shape(int entry, int index);
    const ShapeFrame* classic_menu_shape(int entry, int index);
    // Draws the shape's set pixels in a single palette colour (health pips).
    void draw_shape_tint(Framebuffer& fb, int shape, int x, int y,
                         uint8_t colour);
    // Health pip: original art, or the selected HUD health colour.
    void draw_health_pip(Framebuffer& fb, int frame, int x, int y);
    // Horizontal mirror, used only when an episode lacks real right-facing
    // frames for a kind (Jill 2/3 ROMAN art is a 7-frame left-facing sheet).
    void draw_shape_mirrored(Framebuffer& fb, int shape, int x, int y,
                             bool transparent);
    // Masked blit used by the text/font shapes: any non-zero pixel becomes
    // `colour`, level 3 (anti-alias/serif) is skipped.
    void draw_shape_text(Framebuffer& fb, int shape, int x, int y,
                         uint8_t colour);
    // Percent-scaled glyph cell (nearest-neighbour); 100 draws as-is.
    void draw_shape_text_pct(Framebuffer& fb, int shape, int x, int y,
                             uint8_t colour, int pct);
    void draw_text_pct_font(Framebuffer& fb, int x, int y, uint8_t colour,
                            int bank, int advance, const char* s, int pct);
    // HUD text using hud_font_scale_.
    void draw_text_hud(Framebuffer& fb, int x, int y, uint8_t colour,
                       const char* s);
    void render_hud_modern_scaled(Framebuffer& fb, int pct);
    // Text with a selectable font: bank 2 = 6 px cells (advance 6), bank 1 =
    // 8 px cells (advance 8).  Used by TEXT6 (20) / TEXT8 (21).
    void draw_text_font(Framebuffer& fb, int x, int y, uint8_t colour, int bank,
                        int advance, const char* s);
    void draw_bottom_msg(Framebuffer& fb);
    void draw_caption(Framebuffer& fb);           // level-title dialog box
    void advance_dialog_timers();                 // caption/hint/card countdowns
    void draw_caption_classic(Framebuffer& fb,
                              const std::vector<std::string>& lines);
    void draw_portrait(Framebuffer& fb, int x, int y);
    void draw_message_box(Framebuffer& fb);       // classic Reminder card
    void draw_text_page(Framebuffer& fb);         // VCL page viewer
    void draw_frame(Framebuffer& fb, int x, int y, int w, int h);
    void render_hud_classic(Framebuffer& fb);  // original 64x84 panel
    void render_hud_classic_centered(Framebuffer& fb);  // widescreen version
    // Draw one external `.hudlayout` (frame tiles + live parts).
    void draw_hud_layout(Framebuffer& fb, const HudLayout& layout);
    void render_hud_modern(Framebuffer& fb);   // single top-of-screen bar
    int suit_colour();                         // cached per-episode suit shade
    void follow_camera();
    int view_x() const;
    int view_y() const;
    int view_w() const;
    int view_h() const;
    int modern_hud_height() const;  // bar + shadow at the current font scale
    int view_center_x() const;
    int view_center_y() const;
    // World-simulation viewport.  The original's scroll window is 16 x 11
    // tiles (256 x 176): 1FAE:000D steps by 8 px against `b998 = 15` /
    // `b99a = 11`, and 26F4:215F centres the player with `x - b998*8` and
    // `y + 0x10 - b99a*8`, i.e. (x - 120, y - 72).  The camera clamps
    // `(0x80 - 15 - 1) << 4 = 1792` and `(0x41 - 11) << 4 = 864` follow from
    // the same numbers.  Macros were recorded against that rect, so playback
    // must not inherit the larger HUD-style view: off-screen object updates
    // would start at different ticks and the recording would drift.
    // The original game viewport is 232x160: defwin(...,19,10,4,5,...) gives
    // 19*16 - (4*16+8) = 232 wide and 10*16 = 160 tall.  Recorded macros were
    // made against that rect (updobjs' on-screen test), not 256x176; a larger
    // window updates extra objects and consumes RNG differently.
    int sim_view_w() const { return macro_playing_ ? 232 : view_w(); }
    int sim_view_h() const { return macro_playing_ ? 160 : view_h(); }
    int sim_center_x() const { return sim_view_w() / 2; }
    int sim_center_y() const { return sim_view_h() / 2; }
    void clear_frame_marks();
    int rnd(int mod);

    const ProfileDef* profile_ = nullptr;
    GameDef game_;
    std::string data_dir_;
    std::string board_name_;
    TileDefs tiles_;
    ShapeBank shapes_;
    // Optional shape banks used only for the classic screen/menu frames.
    ShapeBank hud_frame_shapes_;
    ShapeBank classic_frame_shapes_;
    ShapeBank menu_frame_shapes_;
    bool hud_frame_custom_ = false;
    bool classic_frame_custom_ = false;
    bool menu_frame_custom_ = false;
    Board board_;
    std::array<uint16_t, Board::kCols * Board::kRows> map_{};
    std::array<uint8_t, Board::kHeaderSize> header_{};
    std::vector<BoardObject> objects_;
    std::vector<int> active_;
    std::vector<int> order_;
    // Reused by render() when interpolating between logic ticks; keeping it
    // alive avoids a malloc/free of two ints per object every presented frame.
    std::vector<std::pair<int, int>> interp_saved_;
    int cam_x_ = 0;
    int cam_y_ = 0;
    // Vertical scroll delta for this tick (DGROUP:0xBAB2).  Reset by the
    // update pass and written only by the player's crouch/vertical branch.
    int cam_step_ = 0;
    int prev_cam_x_ = 0;  // presentation interpolation (previous tick)
    int prev_cam_y_ = 0;
    int frame_ = 0;
    // Water splash latch: play once when the player enters water, not every
    // cooldown frame while wading.  `prev` is the previous tick's contact.
    bool water_contact_ = false;
    bool water_contact_prev_ = false;
    // Edge guard: standing on a waterfall's right edge can alternate contact
    // every tick, so a short cooldown backs up the once-per-entry latch.
    int water_splash_cooldown_ = 0;
    uint32_t rng_ = 0x3039;  // Turbo C rand() LCG (2CA6:0004/0015), demo seed 12345
    bool hud_classic_ = false;
    // render_at() draws menu/splash/ending backdrops that must use the whole
    // 320x200 frame, regardless of the selected in-game HUD layout.
    bool force_full_view_ = false;
    int playfield_zoom_ = 100;
    int ant_sharpness_ = 0;
    uint8_t display_palette_[768] = {};
    uint8_t palette_lut_[32768] = {};
    bool palette_lut_dirty_ = true;
    // Temporary view override used only by the zoomed-world offscreen pass.
    int view_ox_ = -1;
    int view_oy_ = -1;
    int view_ow_ = -1;
    int view_oh_ = -1;
    bool composing_zoomed_ = false;
    bool skip_world_ = false;
    bool suppress_ui_ = false;
    bool hud_hidden_ = false;
    bool hud_damage_flash_ = true;
    bool jill_damage_flash_ = false;
    int hud_flash_ticks_ = 0;
    int jill_flash_ticks_ = 0;
    bool hud_portrait_ = true;
    bool hide_text_kinds_ = false;
    int debug_fly_ = 0;
    int debug_fly_tick_ = 0;
    void move_debug_fly();
    bool invincible_ = false;
    bool fire_while_crouched_ = false;
    bool retain_items_ = false;
    int gems_ = 0;  // authoritative unspent gem (item 3) count
    int max_knives_ = 3;
    int hud_bg_ = -2;  // -2 = suit colour (default), -3 = vibrant suit
    int hud_text_ = 7; // HUD label colour (palette index)
    int hud_font_scale_ = 100;  // HUD text size (percent)
    int hud_health_ = -1;  // -1 = original pip art, else palette index
    int suit_colour_ = -1;
    int suit_vibrant_ = -1;
    int super_jump_ = 0;
    int menu_theme_ = 1;  // 1 = Jill of the Jungle intro-board backdrop
    bool air_jump_buffer_ = false;  // enhancement: hold jump through a fall
    bool minimap_ = false;          // enhancement: board overview overlay
    bool classic_camera_ = true;    // original edge-triggered scrolling camera
    bool animated_water_ = true;    // enhancement: 4-frame water tile cycle
    bool center_fish_shot_ = false; // enhancement: centre the fish shot
    int respawn_mode_ = 0;          // 0 CHECKPT state, 1 level start, 2 none
    bool phoenix_water_death_ = true; // phoenix dies on waterfall tiles
    bool throw_from_vines_ = false;   // enhancement: throw while climbing
    // Board snapshots used by the respawn setting.  `level_snapshot_` is taken
    // when a board is loaded; `checkpoint_snapshot_` when a CHECKPT is hit.
    Board level_snapshot_;
    bool level_snapshot_valid_ = false;
    int level_spawn_x_ = 0;
    int level_spawn_y_ = 0;
    Board checkpoint_snapshot_;
    bool checkpoint_snapshot_valid_ = false;
    int checkpoint_spawn_x_ = 0;
    int checkpoint_spawn_y_ = 0;
    bool pending_respawn_reset_ = false;
    int pending_snapshot_kind_ = 0;   // 0 = level_snapshot_, 1 = checkpoint_snapshot_
    bool pending_keep_score_ = true;  // false = restore header score from the snapshot
    // Jill Select: source and target player colour tables (16 x palette index).
    std::array<uint8_t, 16> player_base_xlate_{};
    std::array<uint8_t, 16> player_raw_xlate_{};
    std::array<uint8_t, 16> player_look_xlate_{};
    uint8_t player_remap_[256] = {};
    bool player_remap_active_ = false;
    bool player_look_external_ = false;
    int player_look_ = 0;
    int player_suit_ = 0;
    bool map_mode_ = false;      // hub/world-map board (save/warp behaviour)
    // Original `designflag`: the built-in level editor.  MAPDEMO stops pinning
    // to the viewport and DOOR draws its 0xE05 marker while this is set.
    bool design_mode_ = false;
    std::array<std::string, 6> save_labels_{};
    // Hub board kept in memory while a level is entered, so returning with `!`
    // restores the map screen instead of reloading it (original `temp` board).
    Board hub_backup_;
    bool hub_valid_ = false;
    bool hub_map_mode_ = false;  // stashed board was the world map
    int hub_level_ = 0;
    std::string hub_name_;
    int last_facing_ = 0;        // last non-zero player facing (enhancement aid)
    std::string pending_warp_;   // CHECKPT string, handled on the next tick
    std::string music_request_;  // `*name.ddt` from a CHECKPT, polled by the app
    std::string last_music_;     // last requested track (do not restart it)
    std::vector<uint16_t> sound_queue_;  // packed priority<<8 | logical id
    // Recorded ending macro (`&end1.mac`): one record per input change.  Time
    // is an absolute tick count from playback start (jill1-engine.md 13.1).
    std::vector<MacroRecord> macro_;
    size_t macro_pos_ = 0;
    int macro_tick_ = 0;
    int macro_last_ = 0;
    bool macro_playing_ = false;
    bool macro_held1_ = false;
    bool macro_held2_ = false;
    int macro_key_ = 0;
    bool ending_done_ = false;
    std::string msg_text_;       // _putbotmsg buffer (DGROUP:0xB662)
    int msg_ttl_ = 0;            // DGROUP:0xB6B4, 0x50 by default
    uint8_t msg_colour_ = 7;     // DGROUP:0xB6B2
    size_t msg_shown_ = 0;       // characters revealed so far
    // A bottom message queued while the level-title caption is up: it
    // activates when the caption expires, so its 0x50-tick life is not
    // spent hidden behind the card (as the titled card itself waits).
    std::string pending_msg_text_;
    uint8_t pending_msg_colour_ = 7;
    bool fast_dialogs_ = false;  // enhancement (captions / text pages)
    int dialogs_per_tick_ = 1;
    std::string box_title_;      // classic titled message card
    std::string box_text_;
    int box_ttl_ = 0;
    int box_hold_ = 0;           // input cannot dismiss the card yet
    std::string caption_;        // level-title caption text
    int caption_ttl_ = 0;
    int caption_hold_ = 0;       // input cannot dismiss the caption yet
    size_t caption_shown_ = 0;
    size_t text_reveal_ = 0;     // characters revealed on TEXT6/TEXT8 pages
    TextPages pages_;            // .vcl text pages (page number = apple state)
    bool page_open_ = false;
    int page_number_ = 0;
    int page_scroll_ = 0;
    bool apple_hint_ = false;    // "APPLES GIVE YOU HEALTH": first pickup only
    bool switch_hint_ = false;   // one message per level
    bool knight_hint_ = false;   // "feeble attempt" taunt once per level
    bool elev_hint_ = false;     // "Press UP/DOWN" once per level
    bool item_hint_[16] = {};    // TOKEN hints, once per item per level
    int spawn_x_ = 0;
    int spawn_y_ = 0;
    int board_level_ = 0;  // level id of the loaded board (not changed by checkpoints)
    InputState in_;
    bool latch1_ = false;
    bool latch2_ = false;
    bool has_player_ = false;
    std::shared_ptr<const ExternalVisuals> ext_visuals_;
    uint8_t ext_palette_[768] = {};
    std::string hud_panel_;
    std::string hud_layout_;
    std::string font_name_;
    int menu_border_ext_ = -1;
    bool turtle_ = false;
    bool turtle_skip_ = false;
    int slow_phase_ = 0;  // 0 = first half of a 2-tick move, 1 = second half
    int stereo_shift_ = 0;
    int stereo_convergence_ = 0;
};
