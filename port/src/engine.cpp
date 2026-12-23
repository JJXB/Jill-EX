#include "engine.h"

#include "palette.inc"
#include "platform_fs.h"
#include "platform_paths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace {

// Ant Mode / its sharpness are temporarily disabled: the menu rows are hidden
// and the composite routine below is never entered.  Kept behind a constant so
// it can be re-enabled without restoring the code.
constexpr bool kAntModeEnabled = false;

// Classic (original) HUD frame, matching the measured 320x190 layout in
// docs/examples/classic-hud.hudlayout: a 16-px top strip, 8-px sides, a 12-px
// bottom edge (plus a 2-px black seam), and a 10-px hint strip below.
constexpr int kClassicBorderX = 8;
constexpr int kClassicBorderTop = 16;
constexpr int kClassicBorderBottom = 14;  // 176..190
constexpr int kClassicHintH = 10;
int classic_frame_h() { return Framebuffer::H - kClassicHintH; }  // 190
constexpr int kClassicTop = kClassicBorderTop;                  // 16
constexpr int kClassicPanelY = kClassicTop;
constexpr int kClassicPanelW = 64;
int classic_panel_h() {
    return classic_frame_h() - kClassicTop - kClassicBorderBottom;
}  // 160
// Classic menu/HUD viewport: an 8-px patterned gap separates the 64-px left
// status column from the playfield.  The left panel and its 8-px border keep
// their original position; only the playfield widens in widescreen (the right
// border stays 8 px at the right edge).
int classic_panel_x() { return kClassicBorderX; }
int classic_divider_x() { return classic_panel_x() + kClassicPanelW; }
int classic_view_x() { return classic_divider_x() + 8; }
constexpr int kClassicViewY = kClassicTop;                     // 16
// Computed at call time: the framebuffer can be widened for widescreen mode.
int classic_view_w() {
    return Framebuffer::W - classic_view_x() - kClassicBorderX;
}
// Fixed-width UI art (classic HUD, level-title card) is authored for the
// original 320-px frame.  In widescreen it is centre-blitted with black side
// bars, so absolute positions need this horizontal shift.
int ui_center_offset() {
    return Framebuffer::W > 320 ? (Framebuffer::W - 320) / 2 : 0;
}
int classic_view_h() { return classic_panel_h(); }  // 160
// The modern bar sits over the top of the frame.  Shift the playfield below it
// instead of covering the topmost tile row (jill2 level 17's gem, jill3's
// spikes in levels 4 and 12).
constexpr int kModernBarH = 12;
constexpr int kModernBarShadow = 2;

std::string join(const std::string& dir, const std::string& name) {
    if (dir.empty()) {
        return name;
    }
    char last = dir.back();
    if (last == '/' || last == '\\') {
        return dir + name;
    }
    return dir + "/" + name;
}

bool has_extension(const std::string& name) {
    size_t dot = name.find_last_of('.');
    size_t slash = name.find_last_of("/\\");
    return dot != std::string::npos &&
           (slash == std::string::npos || dot > slash);
}

std::string board_stem(const std::string& name) {
    size_t slash = name.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? name : name.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos) {
        base.resize(dot);
    }
    return base;
}

// Numeric board names carry the level id (1.jn2 = level 1); most Jill 2/3
// headers store 0, so the file name is the reliable source.
bool numeric_stem(const std::string& name, int& value) {
    const std::string stem = board_stem(name);
    if (stem.empty() || stem.size() > 5) {
        return false;
    }
    int v = 0;
    for (char c : stem) {
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + (c - '0');
    }
    value = v;
    return true;
}

bool same_board_name(const std::string& a, const std::string& b) {
    std::string x = board_stem(a);
    std::string y = board_stem(b);
    if (x.size() != y.size()) {
        return false;
    }
    for (size_t i = 0; i < x.size(); ++i) {
        char c = x[i];
        char d = y[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (d >= 'A' && d <= 'Z') {
            d = static_cast<char>(d - 'A' + 'a');
        }
        if (c != d) {
            return false;
        }
    }
    return true;
}

// ---- .vcl text pages ------------------------------------------------------

constexpr int kPageVisibleLines = 16;

uint8_t page_colour(uint8_t code) {
    // The original's line renderer accepts 0-7 and defaults to 7.  Colour 0
    // would be black and colour 1 is dim, so lift those two for readability.
    if (code == 1) {
        return 9;
    }
    if (code == 0) {
        return 8;
    }
    return code;
}

// The original window/HUD frame uses shape entry 3: frames 0-15 are the
// noise-pattern edges/corners and fill, already in the episode's palette.

void classic_box(Framebuffer& fb, int x, int y, int w, int h, uint8_t accent) {
    (void)accent;
    if (w <= 0 || h <= 0) {
        return;
    }
    // The original clears each HUD panel to colour 8; the damage flash swaps
    // that fill to 4 (see classic_panel_box).
    fb.fill_rect(x, y, w, h, 8);
}

// Body lines (everything after the title), word-wrapped at 48 characters so
// long prose stays inside the frame.  The shipped pages already break at ~38.
// A board's start music is the `*name.ddt` / `*name.ark` CHECKPT whose p13 is
// the level being played.  A multi-level board carries one such CHECKPT per
// level (Jill 1's 1.jn1 has level 1=zeppelin and level 7=stealth, 6.jn1 has
// 8=funky, 9=ominous, 10=it), so picking the first in object order starts the
// wrong track for every level after the first.  The first music CHECKPT is
// kept as a fallback for hubs and boards with a single level.
bool is_music_name(const std::string& name) {
    if (name.size() < 5) {
        return false;
    }
    std::string ext;
    for (size_t i = name.size() - 4; i < name.size(); ++i) {
        ext.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(name[i]))));
    }
    return ext == ".ddt" || ext == ".ark";
}

std::string board_music(const std::vector<BoardObject>& objects, int level) {
    std::string first;
    for (const BoardObject& o : objects) {
        if (o.kind != 12 || o.text.empty() || o.text[0] != '*') {
            continue;
        }
        std::string name = o.text.substr(1);
        while (!name.empty() &&
               (name.back() == ' ' || name.back() == '\r')) {
            name.pop_back();
        }
        if (!is_music_name(name)) {
            continue;
        }
        if (o.p13 == level) {
            return name;
        }
        if (first.empty()) {
            first = name;
        }
    }
    return first;
}

std::string first_board_music(const std::vector<BoardObject>& objects) {
    return board_music(objects, -1);
}

std::vector<TextPage::Line> page_body(const TextPage& page) {
    std::vector<TextPage::Line> out;
    const size_t first = page.lines.empty() ? 0 : 1;
    for (size_t i = first; i < page.lines.size(); ++i) {
        TextPage::Line line = page.lines[i];
        while (line.text.size() > 48) {
            size_t cut = line.text.rfind(' ', 48);
            if (cut == std::string::npos || cut < 24) {
                cut = 48;
            }
            out.push_back(TextPage::Line{line.colour,
                                         line.text.substr(0, cut)});
            size_t next = cut;
            if (next < line.text.size() && line.text[next] == ' ') {
                ++next;
            }
            line.text = line.text.substr(next);
        }
        out.push_back(std::move(line));
    }
    return out;
}

// Names the files actually present when a required asset cannot be opened.
// Android/Fire OS logcat and jill.log then show whether the folder is empty,
// nested one level too deep, or uses different capitalisation.
void trace_directory(const std::string& dir) {
    std::error_code ec;
    if (!jill_fs::is_directory(dir, ec)) {
        jill_paths::trace("engine: %s is not a directory", dir.c_str());
        return;
    }
    jill_paths::trace("engine: contents of %s", dir.c_str());
    int shown = 0;
    for (const auto& entry : jill_fs::directory_iterator(dir, ec)) {
        jill_paths::trace("engine:   %s",
                          entry.path().filename().string().c_str());
        if (++shown >= 40) {
            jill_paths::trace("engine:   ...");
            break;
        }
    }
    if (shown == 0) {
        jill_paths::trace("engine:   (empty)");
    }
}

}  // namespace

bool Engine::init(const GameDef& game, std::string& err) {
    if (!game.resolved()) {
        err = "game '" + game.id + "' has no engine profile";
        return false;
    }
    game_ = game;
    profile_ = game.profile;
    data_dir_ = game.data_dir;
    const std::string tile_path =
        jill_paths::resolve_file(join(data_dir_, game_.tile_defs));
    jill_paths::trace("engine: loading tiles %s", tile_path.c_str());
    if (!tiles_.load(tile_path, err)) {
        jill_paths::trace("engine: tiles failed: %s", err.c_str());
        trace_directory(data_dir_);
        return false;
    }
    const std::string shape_path =
        jill_paths::resolve_file(join(data_dir_, game_.shape_file));
    jill_paths::trace("engine: loading shapes %s", shape_path.c_str());
    if (!shapes_.load(shape_path, err)) {
        jill_paths::trace("engine: shapes failed: %s", err.c_str());
        trace_directory(data_dir_);
        return false;
    }
    // Player colour table (entry 8).  Each episode ships the same art with a
    // different 16-entry translation table, which is the only difference
    // between Jill 1/2/3's outfits (Jill Select reads other games' tables).
    for (int i = 0; i < 16; ++i) {
        player_base_xlate_[static_cast<size_t>(i)] = static_cast<uint8_t>(i);
    }
    read_entry_xlate(join(data_dir_, game_.shape_file), 8,
                     player_base_xlate_.data());
    player_raw_xlate_ = player_base_xlate_;
    player_look_xlate_ = player_base_xlate_;
    // Optional: the sampled-sound bank also carries the text pages.  A mod
    // without one simply has no help/news screens.
    pages_ = TextPages{};
    page_open_ = false;
    page_number_ = 0;
    page_scroll_ = 0;
    if (!game_.pages_file.empty()) {
        std::string perr;
        if (!pages_.load(join(data_dir_, game_.pages_file), perr)) {
            jill_paths::trace("text pages: %s", perr.c_str());
        }
    }
    refresh_save_labels();
    jill_paths::trace("engine: init ready");
    return true;
}

bool Engine::load_board(const std::string& name, std::string& err,
                        int level_override) {
    std::string file = name;
    if (!has_extension(file)) {
        file += game_.board_ext;
    }
    jill_paths::trace("load_board: %s (data=%s)", file.c_str(),
                      data_dir_.c_str());
    if (!board_.load(join(data_dir_, file), err)) {
        jill_paths::trace("load_board: failed: %s", err.c_str());
        return false;
    }
    if (board_.objects.empty()) {
        err = file + ": board has no objects";
        return false;
    }
    has_player_ = board_.objects[0].kind == 0 || board_.objects[0].kind == 23;
    pending_warp_.clear();
    music_request_.clear();
    last_music_.clear();
    sound_queue_.clear();
    last_facing_ = 0;
    msg_text_.clear();
    msg_ttl_ = 0;
    msg_shown_ = 0;
    pending_msg_text_.clear();
    page_open_ = false;
    page_number_ = 0;
    page_scroll_ = 0;
    // "APPLES GIVE YOU HEALTH" is a first-activation tip: unlike the other
    // hints, it is not reset on a level load, so it never repeats.
    switch_hint_ = false;
    knight_hint_ = false;
    elev_hint_ = false;
    for (bool& hint : item_hint_) {
        hint = false;
    }

    board_name_ = file;
    // Gems are the player's, not the board's: a gem picked up anywhere stays
    // in the inventory until a gem door spends it.  `gems_` is the
    // authoritative unspent count, so a board file can never grant a free gem
    // and changing level does not add one either.  Recorded macros keep the
    // shipped per-board inventory so playback stays identical.
    const int carried_gems = macro_playing_ ? 0 : gems_;
    // The shipped boards mark nearly every cell 0xC000: those bits are the
    // original's "tile needs redrawing" flags (cleared in FUN_26f4_0d52), not
    // collision data.  The port redraws every frame, so strip them on load and
    // reserve the bits for the per-frame object footprints only.
    map_ = board_.map;
    for (uint16_t& cell : map_) {
        cell &= 0x3FFF;
    }
    header_ = board_.header;
    objects_ = board_.objects;
    if (macro_playing_) {
        sync_gems_from_header();
    } else {
        apply_gem_count(carried_gems);
    }
    // Level id: an explicit override wins (demo tables), then a numeric board
    // name (Jill 2/3 store 0 in most headers), otherwise the header.
    int level = header_[0] | (header_[1] << 8);
    if (level_override >= 0) {
        level = level_override;
        header_[0] = static_cast<uint8_t>(level & 0xFF);
        header_[1] = static_cast<uint8_t>((level >> 8) & 0xFF);
    } else {
        int numbered = 0;
        if (numeric_stem(file, numbered)) {
            level = numbered;
            header_[0] = static_cast<uint8_t>(level & 0xFF);
            header_[1] = static_cast<uint8_t>((level >> 8) & 0xFF);
        }
    }
    board_level_ = level;
    // Start the level on the track named by its own music CHECKPT (p13 = level
    // id), not the first one in the board.  The original does not wait for the
    // player to walk onto that trigger: board 1 begins on zeppelin.ddt, the hub
    // on funky.ddt, and so on.
    music_request_ = board_music(objects_, level);
    last_music_ = music_request_;
    jill_paths::trace("board: %s objects=%u level=%d cp_state=%d track=%s",
                      board_name_.c_str(),
                      static_cast<unsigned>(objects_.size()), level,
                      entrance_checkpoint_state(), music_request_.c_str());
    // The original gates map behaviour on a runtime flag.  The port stands in
    // with the hub board name plus a TINY (kind 23) player object, which is a
    // normal board record.  MAPDEMO is a demo watermark, not a map marker.
    map_mode_ = same_board_name(file, game_.map_board) || board_.world_map();
    if (map_mode_) {
        hub_valid_ = false;  // a fresh hub load discards any stashed copy
        hub_level_ = level;
        hub_name_ = file;
    }

    // Level-title caption (36-entry table, index = level id + 4).  Shown as a
    // dialog box over the board; the reveal speed is the dialog speed.
    caption_.clear();
    caption_ttl_ = 0;
    caption_hold_ = 0;
    caption_shown_ = 0;
    text_reveal_ = 0;
    update_caption_for_level(level);
    // Keep references stable: handlers may append objects (score popups,
    // particles) while they hold a reference to an existing record.
    for (BoardObject& o : objects_) {
        o.prev_x = o.x;
        o.prev_y = o.y;
    }
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    objects_.reserve(std::max<size_t>(
        static_cast<size_t>(kObjectLimit), objects_.size()));
    active_.clear();
    order_.clear();
    frame_ = 0;

    spawn_x_ = has_player_ ? objects_[0].x : 0;
    spawn_y_ = has_player_ ? objects_[0].y : 0;
    cam_x_ = std::max(0, std::min(spawn_x_ + 8 - sim_center_x(),
                                  Board::kCols * 16 - sim_view_w()));
    cam_y_ = std::max(0, std::min(spawn_y_ + 16 - sim_center_y(),
                                  Board::kRows * 16 - sim_view_h()));
    if (!has_player_) {
        cam_x_ = 0;
        cam_y_ = 0;
    }
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    capture_level_snapshot();
    return true;
}

bool Engine::load_board_file(const std::string& path, std::string& err,
                             int level_override) {
    const std::string saved_dir = data_dir_;
    const size_t slash = path.find_last_of("/\\");
    const std::string name =
        slash == std::string::npos ? path : path.substr(slash + 1);
    data_dir_ = slash == std::string::npos ? std::string()
                                           : path.substr(0, slash);
    const bool ok = load_board(name, err, level_override);
    data_dir_ = saved_dir;
    return ok;
}

bool Engine::apply_editor_board(const Board& board) {
    if (board.objects.empty()) {
        return false;
    }
    board_ = board;
    map_ = board.map;
    for (uint16_t& cell : map_) {
        cell &= 0x3FFF;
    }
    header_ = board.header;
    objects_ = board.objects;
    for (BoardObject& o : objects_) {
        // The editor's own copy may still carry the shipped redraw bits.
        o.flags &= 0x3FFF;
        o.prev_x = o.x;
        o.prev_y = o.y;
    }
    has_player_ = objects_[0].kind == 0 || objects_[0].kind == 23;
    board_level_ = header_[0] | (header_[1] << 8);
    // BOARD INFO WORLD MAP toggle is live immediately.  Keep the retail hub
    // name working too: editing map.jn3 must not lose its map behaviour.
    map_mode_ = board_.world_map() || same_board_name(board_name_, game_.map_board);
    active_.clear();
    order_.clear();
    frame_ = 0;
    spawn_x_ = has_player_ ? objects_[0].x : 0;
    spawn_y_ = has_player_ ? objects_[0].y : 0;
    cam_x_ = std::max(0, std::min(spawn_x_ + 8 - sim_center_x(),
                                  Board::kCols * 16 - sim_view_w()));
    cam_y_ = std::max(0, std::min(spawn_y_ + 16 - sim_center_y(),
                                  Board::kRows * 16 - sim_view_h()));
    if (!has_player_) {
        cam_x_ = 0;
        cam_y_ = 0;
    }
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    objects_.reserve(std::max<size_t>(
        static_cast<size_t>(kObjectLimit), objects_.size()));
    capture_level_snapshot();
    return true;
}

void Engine::ensure_demo_watermark() {
    if (objects_.empty() || !profile_ || board_.has_map_demo()) {
        return;
    }
    BoardObject demo;
    demo.kind = 67;
    const KindInfo& k = profile_->kind(67);
    demo.w = k.width > 0 ? k.width : 64;
    demo.h = k.height > 0 ? k.height : 16;
    demo.x = objects_[0].x;
    demo.y = objects_[0].y;
    demo.dx = 0;  // "DEMO"; a board-authored object with DX=1 draws "MAP"
    demo.prev_x = demo.x;
    demo.prev_y = demo.y;
    board_.objects.push_back(demo);
    objects_.push_back(demo);
}

void Engine::update_caption_for_level(int level) {
    caption_.clear();
    caption_ttl_ = 0;
    caption_hold_ = 0;
    caption_shown_ = 0;
    const int title_index = level + 4;
    if (profile_->level_titles && title_index >= 0 &&
        title_index < profile_->title_count &&
        profile_->level_titles[title_index] &&
        profile_->level_titles[title_index][0]) {
        caption_ = profile_->level_titles[title_index];
        caption_ttl_ = fast_dialogs_ ? 0x50 : 0x78;
        caption_hold_ = 0x28;  // a held direction must not eat the popup
    }
}

void Engine::set_input(int h, int v, bool btn1_down, bool btn2_down) {
    // While a recorded macro is playing the original skips the normal keyboard
    // poll entirely (1415:093B) and only the script drives the inputs.
    if (macro_playing_) {
        return;
    }
    in_.h = h < -1 ? -1 : (h > 1 ? 1 : h);
    in_.v = v < -1 ? -1 : (v > 1 ? 1 : v);

    // Any input dismisses the level-title caption early (the original's title
    // screen waits for a key/timer).  A short hold keeps the popup visible when
    // the player is still holding a direction from the previous level.
    if ((h != 0 || v != 0 || btn1_down || btn2_down) && caption_hold_ == 0) {
        caption_ttl_ = 0;
    }
    // Same for the classic Reminder card.
    if ((h != 0 || v != 0 || btn1_down || btn2_down) && box_hold_ == 0) {
        box_ttl_ = 0;
    }

    // The original latches are cleared when the physical button is released;
    // the player sets them when it consumes a jump/throw (26F4 tail).
    if (!btn1_down) {
        latch1_ = false;
    }
    if (!btn2_down) {
        latch2_ = false;
    }
    in_.btn1 = btn1_down && !latch1_;
    in_.btn2 = btn2_down && !latch2_;
}

void Engine::tick() {
    // The 0xC000 marks on map cells and objects belong to one logic frame:
    // the update pass raises them and the original's draw pass
    // (FUN_26f4_0d52) clears them.  Clearing at the start of the next tick
    // keeps them available for the render that happens in between, and makes
    // headless runs (which skip render) behave exactly like the game.
    clear_frame_marks();
    if (hud_flash_ticks_ > 0) {
        --hud_flash_ticks_;
    }
    if (jill_flash_ticks_ > 0) {
        --jill_flash_ticks_;
    }
    if (page_open_) {
        return;  // the original blocks in the text viewer
    }
    // The level-title dialog box freezes the world.  Macros keep the old
    // free-running behaviour: the attract demos and `--macro` replays were
    // recorded against the world advancing under the popup, and skipping ticks
    // there would desync their input scripts.
    if (caption_popup_active() && !macro_playing_) {
        slow_phase_ = 0;
        // Freeze interpolation too, so the frame does not smear between the
        // last moving tick and the popup.
        prev_cam_x_ = cam_x_;
        prev_cam_y_ = cam_y_;
        for (BoardObject& o : objects_) {
            o.prev_x = o.x;
            o.prev_y = o.y;
        }
        advance_dialog_timers();
        return;
    }
    if (turtle_) {
        // Jill 3's TURTLE option slows the whole simulation: one full update
        // every other 18.2 Hz tick (about 9.1 Hz).  `slow_phase_` tells
        // render() to interpolate the previous/current pair over two ticks,
        // so movement stays continuous instead of move-hold-move-hold.
        turtle_skip_ = !turtle_skip_;
        if (turtle_skip_) {
            slow_phase_ = 1;
            return;
        }
    }
    slow_phase_ = 0;
    compact_objects();
    // Snapshot for high-framerate interpolation (previous logic tick).
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    for (BoardObject& o : objects_) {
        o.prev_x = o.x;
        o.prev_y = o.y;
    }
    ++frame_;
    process_pending_warp();
    if (macro_playing_) {
        apply_macro_input();
    }
    tile_prepass();
    update_pass();
    follow_camera();
    advance_dialog_timers();
}

// Popup/caption countdowns.  Kept separate because the level-title box freezes
// the world while it is up but must still reveal and expire.
void Engine::advance_dialog_timers() {
    // _putbotmsg timer (26F4:259B): decrement once per tick, clear at 0.
    if (msg_ttl_ > 0 && --msg_ttl_ == 0) {
        msg_text_.clear();
    }
    // Level-title caption and TEXT6/TEXT8 page reveal (faster dialogs = 4/tick).
    if (caption_hold_ > 0) {
        --caption_hold_;
    }
    if (caption_ttl_ > 0) {
        if (caption_shown_ < caption_.size()) {
            caption_shown_ = std::min(caption_.size(),
                                      caption_shown_ + static_cast<size_t>(dialogs_per_tick_));
        }
        --caption_ttl_;
    }
    if (caption_ttl_ <= 0 && !pending_msg_text_.empty()) {
        msg_text_ = pending_msg_text_;
        msg_colour_ = pending_msg_colour_;
        msg_ttl_ = 0x50;
        msg_shown_ = msg_text_.size();
        pending_msg_text_.clear();
    }
    if (text_reveal_ < 0x400) {
        text_reveal_ += static_cast<size_t>(dialogs_per_tick_);
    }
    if (caption_ttl_ > 0 && box_ttl_ > 0) {
        box_hold_ = 8;  // re-arm when the caption finishes and the card appears
    } else if (box_hold_ > 0) {
        --box_hold_;
    }
    if (box_ttl_ > 0 && caption_ttl_ <= 0) {
        --box_ttl_;
    }
}

void Engine::tile_prepass() {
    // FUN_26f4_11d7: tiles with attribute bit 0x20 run the 1F28:0006 mode-2
    // hook.  The only mode-2 effect is the 5-frame lava cycle, advanced once
    // every 4th frame (the hook tests `frame & 3 == 0`).
    int c0 = cam_x_ >> 4;
    int c1 = std::min(Board::kCols - 1, (cam_x_ + sim_view_w()) >> 4);
    int r0 = cam_y_ >> 4;
    int r1 = std::min(Board::kRows - 1, (cam_y_ + sim_view_h()) >> 4);
    bool advance = (frame_ & 3) == 0;
    for (int c = c0; c <= c1; ++c) {
        for (int r = r0; r <= r1; ++r) {
            uint16_t& cell = map_[c * Board::kRows + r];
            uint16_t id = cell & 0x3FFF;
            if (!(tiles_.at(id).flags & 0x0020)) {
                continue;
            }
            if (advance && id >= 0x186 && id <= 0x18A) {  // LAVA1..LAVA5
                id = (id >= 0x18A) ? 0x186 : static_cast<uint16_t>(id + 1);
                cell = static_cast<uint16_t>(id | 0xC000);
            }
            // Water: 1F28:0006 steps the cell to the next id while
            // (frame & 3) is odd.  Six groups: four 4-frame groups for the
            // top/middle/edge tiles (0x190..0x19F) and two 3-frame groups for
            // the lower corners (0x1A0..0x1A5).  STILLWATER (0x1A6) and the
            // shallow variants outside that range stay put.
            if (animated_water_ && (frame_ & 1) != 0 && id >= 0x190 &&
                id <= 0x1A5) {
                int base = 0x190;
                int span = 4;
                if (id >= 0x1A3) {
                    base = 0x1A3;
                    span = 3;
                } else if (id >= 0x1A0) {
                    base = 0x1A0;
                    span = 3;
                } else if (id >= 0x19C) {
                    base = 0x19C;
                } else if (id >= 0x198) {
                    base = 0x198;
                } else if (id >= 0x194) {
                    base = 0x194;
                }
                id = static_cast<uint16_t>(base + (id - base + 1) % span);
                cell = static_cast<uint16_t>(id | 0xC000);
            }
            // 1F28:01E0: BLINK (0x81) is the blue fading block.  Every 8th
            // frame (phase = frame>>3 & 0xF) the original rewrites tile 0x81's
            // own record: the shape becomes bank-41 frame blink[phase] and
            // flags bit 1 is set only for phases 8..12.  Bit 1 is the
            // "walk-through" bit of the mask-3 test used by the airborne
            // mover, so the block is solid while it is visible and falls away
            // while it is invisible ("fade in = stand on it").  Frames 8..12
            // are the blue block art, frame 38 is blank.  Verified table
            // (identical in all three episodes): img 0x1E178 / 0x1E544 /
            // 0x1EA72.
            if (id == 0x81 && (frame_ & 7) == 2) {
                static const uint8_t kBlink[16] = {8, 8, 8, 8, 9, 10, 11, 12,
                                                   38, 38, 38, 38, 38, 11, 10, 9};
                const int phase = (frame_ >> 3) & 0x0F;
                TileInfo& rec = tiles_.at(0x81);
                rec.shape = static_cast<uint16_t>((rec.shape & 0xFF00) |
                                                  kBlink[phase]);
                rec.flags |= 2;
                if (phase < 8 || phase > 12) {
                    rec.flags ^= 2;
                }
                cell = static_cast<uint16_t>(cell | 0x4000);
            }
            // Mode-0 cell repaint: SPIKE (0xA6) uses base_shape + ((frame>>2)&3),
            // a four-frame pop-up cycle (1F28:08BF).  The mode-2 pass only marks
            // the cell for repaint once every fourth frame; the port redraws
            // every frame, so animating the shared tile record is enough.
            if (id == 0xA6) {
                TileInfo& rec = tiles_.at(0xA6);
                const int phase = (frame_ >> 2) & 3;
                rec.shape = static_cast<uint16_t>(tiles_.base_shape(0xA6) + phase);
                cell = static_cast<uint16_t>(cell | 0x4000);
            }
            // 1f28:0006 mode 2 flame emitters.  FFLOOR/FROOF run a 32-frame
            // phase keyed on the column and spit a FIRE object on the single
            // frame where the phase equals 0x10; WOODTORCH fires when the
            // frame and column low bits line up.
            if (id == 0x15F || id == 0x160) {
                const int phase = (id == 0x160) ? ((frame_ - c) & 0x1F)
                                                : ((frame_ + c) & 0x1F);
                if (phase == 0x10) {
                    const int fy = (id == 0x15F) ? (r * 16 - 0x20)
                                                 : (r * 16 + 0x10);
                    int n = add_obj(0x1F, c * 16, fy);
                    if (n >= 0) {
                        objects_[static_cast<size_t>(n)].dy =
                            (id == 0x15F) ? -1 : 1;
                    }
                    sound(3, 0x1A);
                }
            } else if (id == 0x21 && (frame_ & 0x3F) == (c & 0x3F)) {
                int n = add_obj(0x1F, c * 16, r * 16 - 0x18);
                if (n >= 0) {
                    objects_[static_cast<size_t>(n)].dy = -1;
                }
                sound(3, 0x1A);
            }
        }
    }
}

// 26F4:23E1 _tilehit: run the per-tile contact hook for every cell under the
// object's AABB whose tile has flag bit 3 (`flags & 8`).  The original only
// calls this for the player, from the end of the player handler.
void Engine::tile_touch(int i) {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    // state_flags[state] & 2 means invulnerable / already dying.
    static const uint16_t kStateFlags[6] = {1, 0, 1, 0, 2, 2};
    if (o.kind == 0 && o.state >= 0 && o.state < 6 &&
        (kStateFlags[o.state] & 2)) {
        return;
    }
    int r0 = o.y >> 4;
    int r1 = (o.y + o.h + 0x0F) >> 4;
    int c0 = o.x >> 4;
    int c1 = (o.x + o.w + 0x0F) >> 4;
    for (int r = r0; r < r1; ++r) {
        for (int c = c0; c < c1; ++c) {
            if (c < 0 || c >= Board::kCols || r < 0 || r >= Board::kRows) {
                continue;
            }
            uint16_t id = map_[c * Board::kRows + r] & 0x3FFF;
            if (tiles_.at(id).flags & 0x0008) {
                tile_hook(c, r, 1);
            }
        }
    }
}

// 1F28:0006 _tilehook(col,row,mode): mode 1 is the contact test (damage),
// mode 0 repaints a cell and mode 2 is the decorative pre-pass.  The port
// implements the contact cases; mode 0/2 only touch the 0x4000 redraw flags
// this port does not need.
void Engine::tile_hook(int col, int row, int mode) {
    if (mode != 1 || !has_player_) {
        return;
    }
    int idx = col * Board::kRows + row;
    if (idx < 0 || idx >= static_cast<int>(map_.size())) {
        return;
    }
    uint16_t id = map_[idx] & 0x3FFF;
    if (id >= 0x186 && id <= 0x18B) {  // LAVA1..LAVAB
        player_kill(0x10, 1);
        explode2(0);
        return;
    }
    if (id == 0x141 || id == 0x142 || id == 0x155 || id == 0x156 ||
        id == 0xA6) {  // stalactite/stalagmite, thorns, SPIKE
        player_kill(0x10, 2);
        return;
    }
    if (id >= 0x190 && id <= 0x197) {  // water surface
        int k = objects_[0].kind;
        if (k != 0x36 && k != 0x39) {  // fish / frog forms can swim
            player_kill(0x10, 1);
        }
        return;
    }
    // Lower waterfall corners animate 0x1A3..0x1A5; stopping the water-body
    // range at 0x1A3 made contact flicker with the animation and retrigger the
    // splash.  Include the whole animated group (0x1A6 is still water, which
    // never animates and should not splash).
    if (id >= 0x198 && id <= 0x1A5) {  // water body / waterfall
        // Base-game rule: the phoenix form cannot pass through a waterfall.
        // The option lets players keep the old splash-only behaviour.
        if (phoenix_water_death_ && objects_[0].kind == 56) {
            player_kill(0x10, 1);
            return;
        }
        // Fish/frog forms swim: water cannot hurt them, so it must not play
        // the repeated hurt/splash cue either.  Other forms splash once per
        // entry, not every 10 frames while wading; the previous tick's
        // contact is latched by player_update().
        const int form = objects_[0].kind;
        if (form != 0x36 && form != 0x39 && !water_contact_prev_ &&
            water_splash_cooldown_ == 0) {
            sound(2, 4);
            // The contact latch alone still repeats when the player sits on a
            // waterfall's right edge and contact flickers on/off each tick.
            water_splash_cooldown_ = 10;
        }
        water_contact_ = true;
        return;
    }
}

void Engine::update_pass() {
    apply_pending_respawn_reset();
    // 26F4:12B9 clears the scroll deltas before the update loop; the player
    // handler may set the vertical one (DGROUP:0xBAB2) during the loop.
    cam_step_ = 0;
    active_.clear();
    if (objects_.empty()) {
        return;
    }
    int first = 0;
    if (has_player_) {
        active_.push_back(0);  // the player is always first
        objects_[0].flags &= ~0xC000;
        first = 1;
    }

    // The original caps scrnobjs at 192; the port allows more for large mods,
    // but macro playback must use the original cap or extra objects update.
    const size_t active_limit =
        macro_playing_ ? 192u : static_cast<size_t>(kActiveLimit);
    for (int i = first; i < static_cast<int>(objects_.size()); ++i) {
        BoardObject& o = objects_[static_cast<size_t>(i)];
        bool visible =
            o.x + o.w >= cam_x_ - 0x60 && o.x <= cam_x_ + sim_view_w() + 0x60 &&
            o.y + o.h >= cam_y_ - 0x30 && o.y <= cam_y_ + sim_view_h() + 0x30;
        if (visible && active_.size() < active_limit) {
            active_.push_back(i);
            o.flags &= ~0xC000;
        } else {
            o.flags |= 0xC000;
        }
    }

    for (int i : active_) {
        BoardObject& o = objects_[static_cast<size_t>(i)];
        if (o.ttl > 0) {
            --o.ttl;
        }
        if (o.kind == 0 || o.kind == 23 ||
            (o.kind >= 54 && o.kind <= 57)) {
            if (debug_fly_) {
                move_debug_fly();
            } else if (o.kind == 23) {
                tiny_update(i);
            } else if (o.kind == 0) {
                player_update(i);
            } else {
                form_update(i);
            }
        } else if (update_object(i)) {
            objects_[static_cast<size_t>(i)].flags |= 0xC000;
        }
        // The hit pass is symmetric: a kind with 0x0008 tests itself against
        // every other listed object and both sides receive action 1
        // (FUN_26f4_12b9 0x28448).  Pairs where both sides carry 0x0008 are
        // handled once.
        const BoardObject& a0 = objects_[static_cast<size_t>(i)];
        if (a0.kind < profile_->kind_limit() &&
            (profile_->kind(a0.kind).flags & 0x0008)) {
            for (int j : active_) {
                if (j == i) {
                    continue;
                }
                const BoardObject& b0 = objects_[static_cast<size_t>(j)];
                if (b0.kind < profile_->kind_limit() &&
                    (profile_->kind(b0.kind).flags & 0x0008) && j < i) {
                    continue;
                }
                const BoardObject& aa = objects_[static_cast<size_t>(i)];
                const BoardObject& bb = objects_[static_cast<size_t>(j)];
                // Plain AABB, no macro-playback slack: the recorded paths now
                // line up with the real boxes (jn1's feather/blade and the
                // ending's JILL icon are touched on their true ticks).  Extra
                // slack made jn2dem2 grab the third spinning-blade star two
                // pixels early, so all three vanished on the first jump
                // instead of leaving one for the second pass.
                if (aa.x < bb.x + bb.w && bb.x < aa.x + aa.w &&
                    aa.y < bb.y + bb.h && bb.y < aa.y + aa.h) {
                    on_hit(i, j);
                    on_hit(j, i);
                    // 26F4:12B9 marks *both* sides blocked on any AABB
                    // overlap, whether or not a handler killed them.  A flying
                    // knife therefore becomes a solid cell for the rest of the
                    // frame, but it must not stay one after it lands.
                    objects_[static_cast<size_t>(i)].flags |= 0xC000;
                    objects_[static_cast<size_t>(j)].flags |= 0xC000;
                }
            }
        }
    }

    // Blocking objects become temporary map walls for the rest of the frame.
    for (int i : active_) {
        const BoardObject& o = objects_[static_cast<size_t>(i)];
        if (!(o.flags & 0xC000)) {
            continue;
        }
        int r0 = o.y >> 4;
        int r1 = (o.y + o.h + 0x0F) >> 4;
        int c0 = o.x >> 4;
        int c1 = (o.x + o.w + 0x0F) >> 4;
        for (int r = r0; r < r1; ++r) {
            for (int c = c0; c < c1; ++c) {
                if (c >= 0 && c < Board::kCols && r >= 0 && r < Board::kRows) {
                    map_[c * Board::kRows + r] |= 0xC000;
                }
            }
        }
    }

    // Final sweep: an object sitting entirely on blocked cells is blocked.
    for (int i : active_) {
        BoardObject& o = objects_[static_cast<size_t>(i)];
        bool blocked = false;
        int r0 = o.y >> 4;
        int r1 = (o.y + o.h + 0x0F) >> 4;
        int c0 = o.x >> 4;
        int c1 = (o.x + o.w + 0x0F) >> 4;
        for (int r = r0; r < r1; ++r) {
            for (int c = c0; c < c1; ++c) {
                if (c >= 0 && c < Board::kCols && r >= 0 && r < Board::kRows &&
                    (map_[c * Board::kRows + r] & 0xC000)) {
                    blocked = true;
                }
            }
        }
        if (blocked) {
            o.flags |= 0xC000;
        }
    }

    order_ = active_;
    // Sort by y for normal depth, but keep wall switches (kind 32) behind
    // everything: the original draws the player in front of the switch panel.
    auto depth = [this](int i) {
        const BoardObject& o = objects_[static_cast<size_t>(i)];
        // Board text (TEXT6/TEXT8) belongs to the scenery layer, not the
        // object layer: the original draws it before Jill and the other
        // objects so they can pass in front of it.
        if (o.kind == 20 || o.kind == 21 || o.kind == 32 || o.kind == 61) {
            // ELEV is a platform: draw it before the player so Jill stands on
            // top of it rather than being hidden behind the car.
            return -0x10000;
        }
        // Floating score digits are HUD-like feedback: draw them above every
        // other world object/tile regardless of their rising y position.
        if (o.kind == 27) {
            return 0x10000;
        }
        return static_cast<int>(o.y);
    };
    std::stable_sort(order_.begin(), order_.end(), [&](int a, int b) {
        return depth(a) < depth(b);
    });
}

// Action 2 ("update yourself") for the ported kinds.  Returns true when the
// handler reports "blocked/done" and the pass should OR 0xC000 into flags.
bool Engine::update_object(int i) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    switch (o.kind) {
        case 1:  // APPLE: bob the animation, return 1 on even p13
            o.p13 = (o.p13 + ((o.dx > 0) ? 1 : -1)) & 7;
            return (o.p13 & 1) == 0;

        case 12: {  // CHECKPT (1644:1fe2): cache the player's position
            // msg_checkpt() msg_update stores the player's x/y into the
            // checkpoint's dx/dy while they overlap (JOBJ.C:509-517).  A TINY
            // player later touching the entrance is moved to that cached
            // position, so returning to the overworld lands where they left.
            if (!objects_.empty()) {
                const BoardObject& p = objects_[0];
                if (o.x + o.w > p.x && o.x < p.x + p.w &&
                    o.y + o.h > p.y && o.y < p.y + p.h) {
                    o.dx = p.x;
                    o.dy = p.y;
                }
            }
            return false;
        }

        case 14:  // KEY: 8-frame blink
        case 33:  // GEM: sparkle
            o.p13 = (o.p13 + 1) & 7;
            return (o.p13 & 1) == 0;

        case 2: {  // KNIFE (1644:0fff)
            int p11 = o.p11;
            if (p11 < 1) {
                if (p11 == -1) {
                    // Fall one pixel until it lands; then it stays put and can
                    // be picked up again (p11 == 0).  `exact` matters here: a
                    // fall blocked by a temporary wall (an enemy or another
                    // object's 0xC000 cells) keeps the knife in the falling
                    // state, so it drops again once that wall moves on.  Only a
                    // current cell that is itself invalid settles the knife.
                    if (move_obj(i, o.x, o.y + 1, true) == 0) {
                        objects_[static_cast<size_t>(i)].p11 = 0;
                    }
                    return true;
                }
                // A knife already lying on the ground is not "blocked": the
                // original returns 0 here, so it must not become a temporary
                // wall for Jill or other objects.
                return false;
            }
            ++o.p11;
            if (o.p11 > 0x0E) {
                // Home on the player: add the sign of the offset, then clamp.
                const BoardObject& p = objects_[0];
                int sx = (o.x < p.x) - (p.x < o.x);
                int sy = (o.y < p.y) - (p.y < o.y);
                o.dx += sx;
                if (o.dx < 9) {
                    if (o.dx < -7) {
                        o.dx = -8;
                    }
                } else {
                    o.dx = 8;
                }
                o.dy += sy;
                if (o.dy < 5) {
                    if (o.dy < -3) {
                        o.dy = -4;
                    }
                } else {
                    o.dy = 4;
                }
            }
            int moved = move_obj(i, o.x + o.dx, o.y + o.dy, true);
            if (moved == 0 || o.p11 > 0x40) {
                objects_[static_cast<size_t>(i)].p11 = -1;
            }
            return true;
        }

        case 27: {  // SCORE popup (1644:3482)
            --o.p13;
            if (o.p13 >= 0) {
                bool onscreen =
                    o.x + o.w >= cam_x_ && o.x <= cam_x_ + sim_view_w() &&
                    o.y + o.h >= cam_y_ && o.y <= cam_y_ + sim_view_h();
                if (onscreen) {
                    set_origin(i, o.x + o.dx, o.y + o.dy);
                    objects_[static_cast<size_t>(i)].dy -= 1;
                    return true;
                }
            }
            kill_obj(i);
            return true;
        }

        case 49:  // EPIC: never moves, never expires (1a41:29fa)
            return true;

        case 36: {  // EXPL1 (1a41:0a3b): ballistic debris, no collision
            ++o.p13;
            bool onscreen =
                o.x + o.w >= cam_x_ && o.x <= cam_x_ + sim_view_w() &&
                o.y + o.h >= cam_y_ && o.y <= cam_y_ + sim_view_h();
            if (o.p13 < 0x28 && onscreen) {
                if (o.dy < 0x0C) {
                    ++o.dy;
                }
                set_origin(i, o.x + o.dx, o.y + o.dy);
                return true;
            }
            kill_obj(i);
            return true;
        }

        case 0x32: {  // SPINBLAD (1a41:2b1a): homing blade, 0x40 ticks
            o.p13 = ((o.dx > 0) - (o.dx < 0) + o.p13) & 3;
            ++o.p0f;
            if (o.p0f >= 0x40 || !onscreen(i)) {
                kill_obj(i);
                return true;
            }
            // Nearest object flagged 0x400 (killable/valid target) within 0x60.
            int target = -1;
            int best = 0x7FFF;
            for (int j : active_) {
                if (j == 0 || j == i) {
                    continue;
                }
                const BoardObject& t = objects_[static_cast<size_t>(j)];
                if (!(profile_->kind(t.kind).flags & 0x0400)) {
                    continue;
                }
                const int d = dist(i, j);
                if (d < best && d < 0x60) {
                    best = d;
                    target = j;
                }
            }
            int vx = 0;
            int vy = 0;
            if (target >= 0) {
                vectdist(target, i, vx, vy, 1);
            }
            o.dx += vx;
            o.dy += 1;  // the blade always falls
            o.dx = std::max(-0x0C, std::min(o.dx, 0x0C));
            o.dy = std::max(-0x0C, std::min(o.dy, 0x0C));
            int dx = o.dx;
            int dy = o.dy;
            const int x = o.x;
            const int y = o.y;
            int p0f = o.p0f;
            // touch_bkgnd can spawn an EXPL1, so re-fetch the record after it.
            p0f += touch_bkgnd(i, x + dx, y + dy) * 10;
            BoardObject& b = objects_[static_cast<size_t>(i)];
            b.p0f = p0f;
            if (!just_move(i, x + dx, y)) {
                dx = -dx;
            }
            // 1a41:2b1a snaps to `(y+dy) & ~0x0F + 0x10 - DAT_2cff_b7a4`;
            // b7a4 is 0x10, so the extra +0x10 cancels out.  The vertical
            // probes use the object's x *after* the horizontal just_move.
            const int row_bottom = (y + dy) & ~0x0F;
            if (!just_move(i, b.x, y + dy)) {
                sound(1, 0x23);
                if (y == row_bottom || !just_move(i, b.x, row_bottom)) {
                    dy = -dy;
                }
            }
            b.dx = dx;
            b.dy = dy;
            if (!just_move(i, b.x, b.y)) {
                kill_obj(i);
            }
            return true;
        }

        case 0x3E: {  // FIREBULLET (1a41:436d): baked arc, inert to Jill
            if (!onscreen(i)) {
                kill_obj(i);
                return true;
            }
            static const int kArc[20] = {3,  2,  1,  1,  0,  -1, -1, -2, -2, -3,
                                         -3, -2, -2, -1, -1, 0,  1,  1,  2,  3};
            BoardObject& b = objects_[static_cast<size_t>(i)];
            b.p13 = (b.p13 + 1) & 3;
            b.state = (b.state + 1) % 0x14;
            touch_bkgnd(i, b.x, b.y);
            b = objects_[static_cast<size_t>(i)];
            if (!just_move(i, b.x + b.dx,
                           b.y + b.dy + kArc[b.state % 20])) {
                kill_obj(i);
                return true;
            }
            ++b.p0f;
            if (b.p0f > 0x4F) {
                kill_obj(i);
            }
            return true;
        }

        case 0x3F:  // FISHBULLET (1a41:45ed): flat, gravity-free shot
            if (!onscreen(i)) {
                kill_obj(i);
                return true;
            }
            if (!just_move(i, o.x + o.dx, o.y)) {
                kill_obj(i);
            }
            return true;

        case 4:  // BIGANT (1644:13cf)
            if (o.state == 0) {
                o.p13 = (o.p13 + 1) % 5;
                if (crawl(i, o.dx, 0) == 0) {
                    o.state = 5;
                    o.dx = -o.dx;
                }
            } else {
                --o.state;
            }
            return true;

        case 5: {  // FLY (1644:1789): drift, bounce off walls
            const HandlerTables& t = *profile_->tables;
            // The wing-beat table has eight entries that move the fly up and
            // down; only the sprite strip is 4 frames (p13 & 3).  1644:1789
            // reads 0xC32[p13] with p13 kept in 0..7, so the y offset must not
            // be folded to four entries (that made the fly sink forever).
            int idx = o.p13 & 7;
            if (!just_move(i, o.x + o.dx, o.y + t.fly_y[idx])) {
                o.dx = -o.dx;
                sound(1, 0x0F);
            }
            o.p13 = (o.p13 + 1) & 7;
            return true;
        }

        case 7: {  // DEMON (1644:2974): walks and spits FIREBALLs
            o.p13 = (o.p13 + 1) % 12;
            bool moved = just_move(i, o.x + o.dx, o.y + o.dy);
            // msg_demon() only attacks while info1 (port p1b) is clear.  A
            // TOKEN touching a demon sets it, pacifying the demon for the
            // rest of the level.  Keep the rand() call before the guard so
            // the recorded RNG stream is unchanged.
            if ((!moved || rnd(0x24) == 0) && o.p1b == 0) {
                int vx = 0;
                int vy = 0;
                vectdist(0, i, vx, vy, 4);
                o.dx = vx;
                o.dy = vy;
                int idx = add_obj(0x12, o.x, o.y);
                if (idx >= 0) {
                    objects_[static_cast<size_t>(idx)].dx = o.dx;
                    objects_[static_cast<size_t>(idx)].dy = o.dy;
                }
                if (rnd(2) == 0) {
                    o.dx = rnd(5) - 2;
                    o.dy = rnd(5) - 2;
                } else {
                    o.dx /= 2;
                    o.dy /= 2;
                }
            }
            // 1644:2974's tail decrements the hurt timer (state, DGROUP:0x96B9);
            // p11 is the hit counter and stays until six hits explode it.
            if (o.state > 0) {
                --o.state;
            }
            return true;
        }

        case 8:    // BUNNY
        case 22: {  // FROG (shared handler 1644:36ee)
            if (o.state == 0) {
                ++o.p13;
                if (o.p13 > 0x10) {
                    o.state = 1;
                    int sx = 0;
                    int sy = 0;
                    pointvect(i, sx, sy);
                    o.dx = sx << 2;
                    o.dy = -10;
                }
                return o.p13 > 0x10;
            }
            ++o.dy;
            // 1644:36EE: gravity allows dy up to 0x0C; only a value past
            // that drops back to 0x0A.  Capping at 10 makes the hop/flight
            // arc finish a pixel or two late.
            if (o.dy > 0x0C) {
                o.dy = 0x0A;
            }
            int nx = o.x + o.dx;
            int ny = o.y + o.dy;
            if ((move_obj(i, nx, ny) & 3) == 0) {
                if (o.dy < 0) {
                    o.dy = 0;
                } else {
                    move_obj(i, nx, ((ny & ~0x0F) + 0x10) - o.h);
                    int sx = 0;
                    int sy = 0;
                    pointvect(i, sx, sy);
                    o.dx = sx;
                    o.state = 0;
                    o.p13 = 0;
                    sound(1, 0x12);
                }
            }
            return true;
        }

        case 9:  // INCHWORM (1644:1c33): 4-tick stride
            o.p13 = (o.p13 + 1) & 3;
            if (o.p13 != 0) {
                return false;
            }
            o.p11 ^= 1;
            if (crawl(i, o.dx, 0) == 0) {
                o.dx = -o.dx;
            }
            return true;

        case 10:  // ZAPPER (1644:1d91): static 5-frame hazard
            o.p13 = (o.p13 + 1) % 5;
            return true;

        case 11:  // BOBSLUG (1644:1e50)
            if (o.state == 0) {
                if (crawl(i, o.dx, 0) == 0) {
                    o.state = 1;
                }
                return true;
            }
            o.p11 ^= 1;
            if (o.p11 & 1) {
                return false;
            }
            ++o.state;
            if (o.state > 5) {
                o.state = 0;
                o.dx = -o.dx;
            }
            return true;

        case 17: {  // FATSO (1644:2d43): pounce at long intervals
            o.p13 = (o.p13 + 1) & 0x0F;
            if (o.p13 & 1) {
                return false;
            }
            if (rnd(0x1E) == 0) {
                int sx = 0;
                int sy = 0;
                pointvect(i, sx, sy);
                o.dy = 0;
                o.dx = sx << 2;
            }
            if (crawl(i, o.dx, 0) == 0) {
                o.dx = -o.dx;
            } else {
                sound(1, 0x11);
            }
            return true;
        }

        case 18:  // FIREBALL (1644:3105): flies until off screen or blocked
            if (!onscreen(i)) {
                kill_obj(i);
                return true;
            }
            o.p13 = (o.p13 + 1) & 7;
            if (!just_move(i, o.x + o.dx, o.y + o.dy)) {
                kill_obj(i);
            }
            return true;

        case 19:  // CLOUD (1644:324e): slow horizontal drift
            o.p13 = (o.p13 + 1) & 0x0F;
            if (!(o.p13 & 1)) {
                return false;
            }
            if (!just_move(i, o.x + o.dx, o.y)) {
                o.dx = -o.dx;
            }
            return true;

        case 24:  // DOOR (1644:3a00): runs the opening animation
            if (o.state == 0) {
                return false;
            }
            ++o.state;
            if (o.state > 0x10) {
                kill_obj(i);
            }
            return true;

        case 25: {  // FALLDOOR (1644:3da3): drops and becomes a tile
            if (o.state == 0) {
                return false;
            }
            // The original computes tx/ty *after* _justmove: a successful 4 px
            // step can cross a tile boundary, and writing the pre-move row-1
            // left a one-tile gap / overwrote the previous tile on landing.
            if (!just_move(i, o.x, o.y + 4)) {
                sound(3, 0x0E);
                const int col = o.x >> 4;
                const int row = o.y >> 4;
                if (col >= 0 && col < Board::kCols && row >= 0 && row < Board::kRows) {
                    map_[col * Board::kRows + row] =
                        static_cast<uint16_t>((o.p13 & 0x3FFF) | 0xC000);
                }
                kill_obj(i);
            } else if ((o.y & 0x0F) == 0) {
                const int col = o.x >> 4;
                const int row = o.y >> 4;
                if (col >= 0 && col < Board::kCols && row >= 1 && row < Board::kRows) {
                    map_[col * Board::kRows + row - 1] =
                        static_cast<uint16_t>((o.p13 & 0x3FFF) | 0xC000);
                }
            }
            return true;
        }

        case 29:  // ANT (1644:15a8)
            if (o.state == 0) {
                o.p13 = (o.p13 + 1) % 4;
                if (crawl(i, o.dx, 0) == 0) {
                    o.state = 2;
                    o.dx = -o.dx;
                }
            } else {
                --o.state;
            }
            return true;

        case 30:  // PHOENIX (1644:198a): patrols horizontally
            if (cando(i, o.x, o.y, 1) == 0) {
                return false;
            }
            ++o.p13;
            if (o.p13 == 6 || o.p13 > 7) {
                o.p13 = 0;
            }
            if (!just_move(i, o.x + o.dx, o.y)) {
                o.dx = -o.dx;
                sound(1, 0x0F);
            } else if (cando(i, o.x + o.dx, o.y, 1) == 0) {
                o.p13 = 6;
            }
            return true;

        case 35: {  // BOULDER (1a41:05f6): rolls and falls
            if (cando(i, o.x, o.y + 1, 3) == 3) {
                o.dy += 2;
                if (o.dy > 0x0C) {
                    o.dy = 0x0C;
                }
                int ny = o.y + o.dy;
                if (move_obj(i, o.x + o.dx, ny) != 1) {
                    move_obj(i, o.x, ((ny - 1) & ~0x0F) + 0x10 - o.h);
                    o.dx = 0;
                }
            } else {
                if (o.dy != 0) {
                    sound(2, 0x2D);
                }
                o.dy = 0;
                if (o.dx == 0) {
                    int sx = 0;
                    int sy = 0;
                    pointvect(i, sx, sy);
                    o.dx = sx << 2;
                }
                o.p13 = (o.p13 + (o.dx < 1 ? -1 : 1)) & 3;
                o.dy = 0;
                if (move_obj(i, o.x + o.dx, o.y) != 1) {
                    o.dx = -o.dx;
                }
            }
            return true;
        }

        case 37:  // EXPL2 (1a41:0b91): stationary burst
            ++o.p13;
            if (o.p13 > 8 || !onscreen(i)) {
                kill_obj(i);
            }
            return true;

        case 38:  // STALAG (1a41:0c54): falls once a trigger sets dy
            if (o.dy == 0) {
                return false;
            }
            if (!just_move(i, o.x, o.y + o.dy)) {
                sound(2, 0x1B);
                kill_obj(i);
            }
            o.dy += 2;
            if (o.dy > 0x10) {
                o.dy = 0x10;
            }
            return true;

        case 42:  // MEGA (1a41:165a): bouncing block, started by trigger
            if (o.state == 0) {
                return false;
            }
            o.dy += 2;
            if (o.dy > 0x10) {
                o.dy = 0x10;
            }
            if (!just_move(i, o.x, o.y + o.dy)) {
                o.dy = 2 - o.dy;
                if (o.dy == 0) {
                    return false;
                }
                sound(2, 0x1C);
            }
            return true;

        case 43:  // BAT (1a41:17ee): hangs, then flutters
            o.p13 = (o.p13 + 1) & 7;
            if (o.state == 0) {
                if (rnd(0x28) != 0) {
                    return false;
                }
                o.state = 1;
                o.dx = (rnd(2) * 8) - 4;
                o.dy = 2;
            } else {
                int moved = move_obj(i, o.x + o.dx, o.y + o.dy);
                if (moved == 1) {
                    if (rnd(0x23) == 0) {
                        o.dx = -o.dx;
                    }
                    if (rnd(0x14) == 0) {
                        o.dy = -o.dy;
                    }
                } else if (moved == 2) {
                    o.dx = -o.dx;
                } else {
                    o.dx = -o.dx;
                    if (rnd(3) == 0 && o.dy < 0) {
                        o.state = 0;
                        move_obj(i, o.x, o.y & ~0x0F);
                    } else {
                        o.dy = -o.dy;
                    }
                }
            }
            return true;

        case 47:  // CRAB (1a41:22f3): walks, sometimes drops a ledge row
            o.p13 = (o.p13 + 1) & 3;
            if (o.state == 0) {
                if (o.dx == 0) {
                    o.dx = (rnd(2) * 8) - 4;
                }
                if ((o.x & 0x0F) == 0 && cando(i, o.x, o.y, 4) == 0 &&
                    rnd(2) == 0) {
                    o.state = 1;
                }
                if (o.state == 0 && crawl(i, o.dx, 0) == 0) {
                    o.dx = -o.dx;
                }
            }
            if (o.state == 1) {
                if (o.dy == 0) {
                    o.dy = (rnd(2) * 4) - 2;
                }
                if (!just_move(i, o.x, o.y + o.dy)) {
                    o.dy = -o.dy;
                    just_move(i, o.x, o.y + o.dy);
                }
                if ((o.y & 0x0F) == 0) {
                    if (crawl(i, o.dx, 0) == 0) {
                        if (crawl(i, -o.dx, 0) != 0) {
                            o.state = 0;
                            o.dx = -o.dx;
                        }
                    } else {
                        o.state = 0;
                    }
                }
            }
            return true;

        case 52:  // BUTTON (1a41:3261): debounce timer
            if (o.p0f > 0) {
                --o.p0f;
            }
            return false;

        case 16:  // WISEMAN (1644:234b): pace, one step every other tick
            if (o.p13 == 0) {
                o.state = (o.state + 1) & 3;
                o.p13 = 1;
                if (crawl(i, o.dx, 0) == 0) {
                    o.dx = -o.dx;
                }
            } else {
                --o.p13;
            }
            return true;

        case 20:  // TEXT6 (1644:3371): static board text, p13 = lifetime
        case 21:  // TEXT8 (1644:35df)
            if (o.p13 > 0) {
                --o.p13;
                if (o.p13 == 0) {
                    kill_obj(i);
                    return true;
                }
            }
            return false;

        case 34:  // TXTMSG (1a41:4c8f): message cooldown
            if (o.state > 0) {
                --o.state;
                return true;
            }
            return false;

        case 64: {  // EYE (1a53:483a): pupil follows the player
            int dxv = 0;
            int dyv = 0;
            vectdist(0, i, dxv, dyv, 3);
            const int ny = (dyv >= 1) ? 1 : -1;
            const int nx = std::max(dxv, -2);
            if (nx != o.dx || ny != o.dy) {
                o.dx = nx;
                o.dy = ny;
                return true;
            }
            return false;
        }

        case 65:  // VINECLIMB (1a53:49b1): patrol the climbable span
            o.p13 = (o.p13 + 1) & 7;
            // The handler only seeds dy when it is zero; it does NOT restart a
            // downward stroke every 8 ticks (the earlier port read p13 here,
            // which made the sparks jitter instead of travelling the vine).
            if (o.dy == 0) {
                o.dy = 2;
            }
            if (cando(i, o.x, o.y + o.dy, 4) || o.y + o.dy < 0 ||
                o.y + o.dy > Board::kRows * 16) {
                o.dy = -o.dy;
            } else {
                set_origin(i, o.x, o.y + o.dy);
            }
            return true;

        case 66:  // FLAG (1a53:4baa): 6-tick animation, no movement
            o.p13 = (o.p13 + 1) % 6;
            return (o.p13 & 1) == 0;

        case 67:  // MAPDEMO (1a53:4df2): demo watermark, pinned to the viewport
            // Original msg_mapdemo() pins it unless designflag is set; it has
            // no map-mode guard at all (JOBJ2.C:1561-1567).
            if (!design_mode_) {
                o.x = cam_x_ + 0x10;
                o.y = cam_y_ + 4;
            }
            return true;

        case 68:  // ROMAN (1650:2f6b): ground walker, re-aims occasionally
            o.p13 = (o.p13 + 1) & 7;
            if (rnd(30) == 0) {
                int sx = 0;
                int sy = 0;
                pointvect(i, sx, sy);
                o.dx = sx;
            }
            o.dy = 0;
            if (crawl(i, o.dx, 0) != 0) {
                sound(1, 0x11);
            } else {
                o.dx = -o.dx;
            }
            return true;

        case 31:  // FIRE (1a41:0160): six-frame flame, expires after 0x0B
            ++o.p13;
            if (o.p13 > 0x0B || o.p13 < 0) {
                kill_obj(i);
            }
            return (o.p13 & 1) == 0;

        case 39:  // SNAKE (1a41:0dcb): three-part crawler
            if (o.state > 0) {
                --o.state;
            }
            o.p13 = (o.p13 + 1) & 3;
            if (crawl(i, o.dx, 0) == 0) {
                o.dx = -o.dx;
            }
            return true;

        case 40:  // SEAROCK (1a41:46d5): bubble emitter
            if (rnd(12) == 0) {
                add_obj(0x3A, o.x + 2, o.y + 4);
                return true;
            }
            return false;

        case 41: {  // BOLL (1a41:1261): seeks the next boll, rolls downhill
            const HandlerTables& t = *profile_->tables;
            int ti = o.p13;
            if (ti < 0 || ti > 5) {
                ti = 0;
            }
            o.w = t.boll[ti];
            o.h = t.boll[ti];
            int target = -1;
            int best = 0x60;
            for (int j : active_) {
                if (j == i || objects_[static_cast<size_t>(j)].kind != 41) {
                    continue;
                }
                if (objects_[static_cast<size_t>(j)].p13 <= o.p13) {
                    continue;
                }
                const int d = dist(i, j);
                if (d < best) {
                    best = d;
                    target = j;
                }
            }
            int vx = o.dx;
            int vy = 1;
            if (target >= 0) {
                vectdist(target, i, vx, vy, 1);
            }
            o.dx += vx;
            o.dy += vy;
            o.dx = std::max(-0x0C, std::min(o.dx, 0x0C));
            o.dy = std::max(-0x0C, std::min(o.dy, 0x0C));
            if (!just_move(i, o.x + o.dx, o.y)) {
                o.dx = -o.dx;
            }
            if (!just_move(i, o.x, o.y + o.dy)) {
                int ny = ((o.y + o.dy) & ~0x0F) + 0x10 - o.h;
                if (!just_move(i, o.x, ny)) {
                    o.dy = -o.dy;
                    sound(1, 9);
                }
            }
            return true;
        }

        case 44:  // KNIGHT (1a41:1bb4): lever-driven swing, never moves
            o.state = (o.p11 == 6) ? 1 : 0;
            if ((frame_ & 1) == 0) {
                return false;
            }
            if (o.p11 == o.dx) {
                return false;
            }
            ++o.p11;
            if (o.p11 >= 0x0A) {
                o.p11 = 0;
                o.dx = 0;
                return true;
            }
            return false;

        case 45: {  // BEENEST (1a41:1e13): aims, then spits a BEESWARM
            if ((frame_ & 3) != 2) {
                return true;
            }
            if (o.p13 == 0) {
                if (rnd(0x20) == 0) {
                    int sx = 0;
                    int sy = 0;
                    pointvect(i, sx, sy);
                    o.dx = sx;
                    o.dy = sy;
                    o.p13 = 1;
                }
            } else {
                ++o.p13;
                if (o.p13 > 2) {
                    o.p13 = 0;
                    add_obj(0x2E, o.x + o.dx * 8, o.y);
                }
            }
            return true;
        }

        case 46: {  // BEESWARM (1a41:2069): jittered homing, ignores walls
            const HandlerTables& t = *profile_->tables;
            ++o.state;
            if (o.state >= 0xA1) {
                kill_obj(i);
                return true;
            }
            o.p13 = (o.p13 + 1) % 3;
            int sx = 0;
            int sy = 0;
            pointvect(i, sx, sy);
            o.dx = sx;
            o.dy = sy;
            o.dx = (o.dx * 2 + rnd(2)) * t.beeswarm[o.state & 31] / 2;
            o.dy = (o.dy * 2 + rnd(2)) * t.beeswarm[(o.state + 16) & 31] / 2;
            just_move(i, o.x + o.dx, o.y + o.dy);
            return true;
        }

        case 48:  // CROC (1a41:269f): two-part crawler, only moves while awake
            if (o.state > 0) {
                --o.state;
            }
            o.p13 = (o.p13 + 1) & 3;
            if (crawl(i, o.dx, 0) == 0) {
                o.dx = -o.dx;
            }
            return true;

        case 51:  // SKULL (1a41:3029): frozen until triggered
            if (o.state == 0) {
                return false;
            }
            o.p11 = (o.p11 + 1) & 7;
            return true;

        case 53: {  // PAC (1a41:3402): corridor follower on tile centres
            if ((o.x & 0x0F) != 0 || (o.y & 0x0F) != 0) {
                move_obj(i, o.x + o.dx, o.y + o.dy);
                return true;
            }
            int col = o.x >> 4;
            int row = o.y >> 4;
            auto cell = [&](int c, int r) -> int {
                if (c < 0 || c >= Board::kCols || r < 0 || r >= Board::kRows) {
                    return -1;
                }
                return map_[c * Board::kRows + r] & 0x3FFF;
            };
            const int cur = cell(col, row);
            int sx = (o.dx > 0) - (o.dx < 0);
            int sy = (o.dy > 0) - (o.dy < 0);
            if (sx == 0 && sy == 0) {
                if (rnd(2) == 0) {
                    sx = 1;
                } else {
                    sy = 1;
                }
            }
            // 1a41:3402: the forward test rejects a different tile, then the
            // turn tests ACCEPT a candidate whose tile equals the current one
            // (the corridor is a run of identical tile ids).
            if (cell(col + sx, row + sy) != cur) {
                int sign = rnd(2) * 2 - 1;
                int tx = sy * sign;
                int ty = sx * sign;
                if (cell(col + tx, row + ty) != cur) {
                    if (cell(col - tx, row - ty) != cur) {
                        if (cell(col - sx, row - sy) != cur) {
                            sx = 0;
                            sy = 0;
                        } else {
                            sx = -sx;
                            sy = -sy;
                        }
                    } else {
                        sx = -tx;
                        sy = -ty;
                    }
                } else {
                    sx = tx;
                    sy = ty;
                }
            }
            o.dx = o.p13 * sx;
            o.dy = o.p13 * sy;
            move_obj(i, o.x + o.dx, o.y + o.dy);
            return true;
        }

        case 58:  // BUBBLE (1a41:3834): grows, wobbles, pops out of water
            if (rnd(15) == 0) {
                ++o.p13;
            }
            if (o.p13 < 3 && onscreen(i)) {
                // msg_bubble() moves to (x + wobble, y - counter - 1): the
                // bubble rises 1..3 px a tick until _fishdo hits a blocking
                // tile or it leaves the water.  Dropping the Y term left it
                // wobbling in place until its animation counter expired.
                if (!fishdo(i, o.x + (rnd(3) - 1), o.y - o.p13 - 1)) {
                    kill_obj(i);
                }
            } else {
                kill_obj(i);
            }
            return true;

        case 59:  // JELLYFISH (1a41:3957): drifting kick, bounces off walls
            ++o.p13;
            if (o.p13 > 9) {
                o.p13 = 0;
                o.dx += (rnd(3) - 1) * ((std::abs(o.dx) < 3) ? 2 : 1);
                o.dx = std::max(-6, std::min(o.dx, 6));
                o.dy += (rnd(3) - 1) * (((o.dy < 2) ? 1 : 0) + 1);
                o.dy = std::max(-6, std::min(o.dy, 6));
                if (!fishdo(i, o.x + o.dx, o.y)) {
                    o.dx = -o.dx;
                }
                if (!fishdo(i, o.x, o.y + o.dy)) {
                    o.dy = -o.dy;
                }
            }
            return true;

        case 60:  // BADFISH (1a41:3d03): swims, blows bubbles
            ++o.p13;
            if (rnd(20) == 0) {
                o.dx = rnd(3) * 4 - 4;
                o.dy = (o.dx == 0) ? (rnd(2) * 4 - 2) : (rnd(3) * 2 - 2);
            }
            if (!fishdo(i, o.x + o.dx, o.y)) {
                o.dx = -o.dx;
            }
            if (!fishdo(i, o.x, o.y + o.dy)) {
                o.dy = -o.dy;
            }
            if (rnd(4) == 0) {
                add_obj(0x3A, o.x + 6, o.y - 2);
            }
            return true;

        case 61: {  // ELEV (1a41:3fe8): carries the 0x8A floor tile
            if (o.state > 0) {
                --o.state;
            }
            int col = o.x >> 4;
            int row = o.y >> 4;
            if (o.state == 0 && o.p13 != 0xFFFF && col >= 0 &&
                col < Board::kCols && row + 1 < Board::kRows &&
                (map_[col * Board::kRows + row + 1] & 0x3FFF) == 0x8A) {
                map_[col * Board::kRows + row + 1] =
                    static_cast<uint16_t>((map_[col * Board::kRows + row] & 0x3FFF) | 0xC000);
                set_origin(i, o.x, o.y + 0x10);
                return true;
            }
            return false;
        }

        default:
            return false;
    }
}

// Actions 3/4/5: the three _sendtrig codes.  Returns true when the handler
// reported "blocked/done" (the pass then marks 0xC000).
bool Engine::trig_object(int i, int code, int self) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    switch (o.kind) {
        case 24: {  // DOOR (1644:3a00): key or gem
            if (code != 3 || o.state != 0) {
                return false;
            }
            int col = o.x >> 4;
            int row = o.y >> 4;
            if (col < 0 || col >= Board::kCols || row < 0 || row >= Board::kRows) {
                return false;
            }
            uint16_t& cell = map_[col * Board::kRows + row];
            if ((cell & 0x3FFF) == 0x0BE) {
                if (!del_item(3)) {
                    return false;
                }
                sound(3, 0x24);
                int sc = col + o.dx;
                int sr = row + o.dy;
                uint16_t v = 0;
                if (sc >= 0 && sc < Board::kCols && sr >= 0 && sr < Board::kRows) {
                    v = static_cast<uint16_t>(map_[sc * Board::kRows + sr] & 0x3FFF);
                }
                cell = static_cast<uint16_t>(v | 0xC000);
                kill_obj(i);
                return true;
            }
            if (!del_item(1)) {
                return false;
            }
            sound(3, 0x0C);
            o.state = 1;
            for (int k = 0; k < 2; ++k) {
                int r = row + k;
                if (col >= 1 && r >= 0 && r < Board::kRows) {
                    uint16_t v = static_cast<uint16_t>(
                        map_[(col - 1) * Board::kRows + r] & 0x3FFF);
                    map_[col * Board::kRows + r] =
                        static_cast<uint16_t>(v | 0xC000);
                }
            }
            return true;
        }

        case 25: {  // FALLDOOR (1644:3da3)
            if (code != 3) {
                return false;
            }
            o.state = 1;
            int col = o.x >> 4;
            int row = o.y >> 4;
            if (col >= 0 && col < Board::kCols && row >= 1 && row < Board::kRows) {
                o.p13 = map_[col * Board::kRows + row - 1] & 0x3FFF;
            }
            return true;
        }

        case 26: {  // BRIDGER (1644:2503): build / erase a run of tiles
            int col = o.x >> 4;
            int row = o.y >> 4;
            int stepc = (o.dx > 0) - (o.dx < 0);
            int stepr = (o.dy > 0) - (o.dy < 0);
            int newtile = (o.dx == 0) ? 0x8C : 0x1B0;
            if (stepc == 0 && stepr == 0) {
                return false;
            }
            bool neutral = (code == 3);
            if (neutral) {
                bool has = col >= 0 && col < Board::kCols && row >= 0 &&
                           row < Board::kRows &&
                           (map_[col * Board::kRows + row] & 0x3FFF) == newtile;
                code = has ? 4 : 5;
            }
            if (code == 5) {
                uint16_t startid = 0;
                if (col >= 0 && col < Board::kCols && row >= 0 && row < Board::kRows) {
                    startid = static_cast<uint16_t>(
                        map_[col * Board::kRows + row] & 0x3FFF);
                }
                for (int c = col, r = row;
                     c >= 0 && c < Board::kCols && r >= 0 && r < Board::kRows;
                     c += stepc, r += stepr) {
                    uint16_t& cell = map_[c * Board::kRows + r];
                    if ((cell & 0x3FFF) != startid) {
                        break;
                    }
                    cell = static_cast<uint16_t>(newtile | 0xC000);
                }
            } else if (code == 4) {
                uint16_t restore = 0;
                int nc = col + stepr;
                int nr = row + stepc;
                if (nc >= 0 && nc < Board::kCols && nr >= 0 && nr < Board::kRows) {
                    uint16_t id = map_[nc * Board::kRows + nr] & 0x3FFF;
                    if ((tiles_.at(id).flags & 3) == 3) {
                        restore = id;
                    }
                }
                if (restore == 0) {
                    nc = col - stepr;
                    nr = row - stepc;
                    if (nc >= 0 && nc < Board::kCols && nr >= 0 && nr < Board::kRows) {
                        uint16_t id = map_[nc * Board::kRows + nr] & 0x3FFF;
                        if ((tiles_.at(id).flags & 3) == 3) {
                            restore = id;
                        }
                    }
                }
                for (int c = col, r = row;
                     c >= 0 && c < Board::kCols && r >= 0 && r < Board::kRows;
                     c += stepc, r += stepr) {
                    uint16_t& cell = map_[c * Board::kRows + r];
                    if ((cell & 0x3FFF) != newtile) {
                        break;
                    }
                    cell = static_cast<uint16_t>(restore | 0xC000);
                }
            }
            if (neutral && self >= 0 && self < static_cast<int>(objects_.size()) &&
                objects_[static_cast<size_t>(self)].kind == 15) {
                kill_obj(self);
            }
            return true;
        }

        case 38:  // STALAG (1a41:0c54): actions 3/5 release the stalactite
            if (code != 3 && code != 5) {
                return false;  // action 4 returns immediately
            }
            if (o.dy == 0) {
                o.dy = 2;
                sound(3, 0x2F);
            }
            if (self >= 0 && self < static_cast<int>(objects_.size())) {
                kill_obj(self);
            }
            return true;

        case 42:  // MEGA (1a41:165a): trigger starts the fall
            if (code == 3) {
                o.state = 1;
                return true;
            }
            return false;

        case 44:  // KNIGHT (1a41:1bb4): lever selects the swing hold frame
            if (code == 3) {
                o.dx = 0x0A;
                return true;
            }
            if (code == 4) {
                o.dx = 0;
                return true;
            }
            if (code == 5) {
                o.dx = 6;
                return true;
            }
            return false;

        case 51:  // SKULL (1a41:3029): action 3 starts the animation
            if (code == 3 && o.state == 0) {
                o.state = 1;
                o.p11 = 0;
                sound(4, 0x21);
                return true;
            }
            return false;

        default:
            return false;
    }
}

// Action 1 ("was hit by other") for one side of an overlap.  Returns true when
// the original handler's return value is non-zero (the pass then marks 0xC000).
bool Engine::on_hit(int a, int b) {
    if (a < 0 || b < 0 || a == b) {
        return false;
    }
    BoardObject& o = objects_[static_cast<size_t>(a)];
    BoardObject& other = objects_[static_cast<size_t>(b)];
    const int other_kind = other.kind;

    switch (o.kind) {
        case 0:  // PLAYER: action 1 just reports the other object's kind
            return other_kind != 0;

        case 1:  // APPLE (1644:0e14)
            if (o.state < 1) {
                if (b == 0) {
                    if (!apple_hint_) {
                        put_bottom_msg("APPLES GIVE YOU HEALTH");
                        apple_hint_ = true;
                    }
                    int hp = health();
                    if (hp < 8) {
                        header_[2] = static_cast<uint8_t>(hp + 1);
                        header_[3] = 0;
                    }
                    add_score(profile_->kind(1).count, o.x, o.y);
                    objects_[static_cast<size_t>(a)].flags |= 0xC000;
                    sound(2, 0x0B);
                    kill_obj(a);
                    return true;
                }
                return false;
            }
            if (o.ttl == 0) {
                sound(6, 0x19);
                // Page apple: state is a .vcl text page number (the "News
                // bulletin" and the Onesimus verses are placed this way).
                show_text_page(o.state);
            }
            o.ttl = 4;
            kill_obj(a);
            return true;

        case 2:  // KNIFE (1644:0fff)
            if (b == 0) {
                if ((o.p11 < 1 || o.p11 > 10) && inv_count(2) < max_knives_) {
                    add_item(2);
                    sound(2, 7);
                    kill_obj(a);
                    return true;
                }
                return true;
            }
            if ((profile_->kind(other_kind).flags & 0x0080) && o.p11 > 0) {
                o.dx = 0;
                o.dy = 0;
                o.p11 = 0x0F;
                // _killaward: score + footprint + kill, exactly like every
                // other projectile hit.  The footprint matters because it is
                // part of the map state the board/checkpoint snapshot keeps.
                killaward(b);
                sound(3, 10);
            }
            return true;

        case 0x32:  // SPINBLAD (1a41:2b1a)
            if (b == 0) {
                // It never hurts Jill; after a few ticks it just expires on
                // contact.
                if (o.p0f > 7) {
                    kill_obj(a);
                }
                return true;
            }
            if (profile_->kind(other_kind).flags & 0x0400) {
                kill_obj(a);
                killaward(b);
                sound(3, 10);
            }
            return true;

        case 0x3E:  // FIREBULLET
            if (b != 0 && (profile_->kind(other_kind).flags & 0x0080)) {
                kill_obj(a);
                killaward(b);
                sound(3, 10);
            }
            return true;

        case 0x3F:  // FISHBULLET: no action-1 branch
            return true;

        case 12: {  // CHECKPT (1644:1fe2): entrance / level-exit trigger
            if (b != 0) {
                return false;
            }
            if (o.state == 3) {
                // Ending marker (50.jn1 / 14.jn3): the original calls
                // FUN_1415_06eb and sets the quit flag (DGROUP:0xBCAA = 2),
                // which fades back to the front end.  The app turns this into
                // a return to the main menu.
                ending_done_ = true;
                macro_playing_ = false;
                return true;
            }
            // p13 == 0 is the map music trigger, not a level entrance; it
            // always fires even when the hub's stored level id is also 0.
            // Music triggers (`*track.ddt`) must also fire when their p13
            // matches the current level: board entrances place Jill on the
            // checkpoint that carries the level's start track.
            const bool music_cmd = !o.text.empty() && o.text[0] == '*';
            if (music_cmd) {
                // A music checkpoint only changes the track.  Do NOT move or
                // re-enter the player: the spawn checkpoint is touched every
                // tick, and resetting state 4 there left Jill stuck in the
                // entrance rise (and hidden under the floor) forever.
                pending_warp_ = o.text;
                return true;
            }
            if (o.p13 != 0 && o.p13 == level_id()) {
                return false;
            }
            // Snapshot the fields before touching the player record.
            const int level = o.p13;
            const int cx = o.x;
            const int cy = o.y;
            const int sx = o.dx;
            const int sy = o.dy;
            const std::string text = o.text;
            sound(4, level == 0 ? 5 : level + 0x32);
            if (level != 0) {
                header_[0] = static_cast<uint8_t>(level & 0xFF);
                header_[1] = static_cast<uint8_t>((level >> 8) & 0xFF);
            }
            BoardObject& p = objects_[0];
            if (p.kind == 0x17) {
                // Map Jill: checkpoint dx/dy is a respawn cache.  The shipped
                // map boards leave it (0,0) until it is filled, so only honour
                // a populated value; otherwise the avatar was being moved to
                // (0,0), which is not map-walkable and left her stuck there
                // after returning from a level.
                if (sx != 0 || sy != 0) {
                    set_origin(0, sx, sy);
                }
            } else {
                p.x = cx;
                p.y = cy - 0x10;
                p.state = 4;
                p.p11 = 0;
                p.dx = 0;
                p.dy = 0;
            }
            // Touching a checkpoint makes it the respawn point: dying restarts
            // Jill at the last CHECKPT she reached, not at the board entry.
            spawn_x_ = p.x;
            spawn_y_ = p.y;
            // Register the level status at this checkpoint (elevator/platform
            // positions, collected pickups, header inventory).  Death can then
            // reset the board to exactly this moment.
            capture_checkpoint_snapshot();
            if (!text.empty()) {
                pending_warp_ = text;
            }
            return true;
        }

        case 14:  // KEY (1644:2790)
            if (b == 0) {
                add_item(1);
                sound(3, 6);
                kill_obj(a);
                return true;
            }
            return false;

        case 33:  // GEM (1a41:04b2)
            if (b == 0) {
                add_item(3);
                sound(3, 0x10);
                add_score(profile_->kind(33).count, o.x, o.y);
                kill_obj(a);
                return true;
            }
            return false;

        case 28: {  // TOKEN (1a41:000f): p13 = item id
            // p13 1/2/3/8/9/10 add a key/knife/gem/spinblade/feather/shield
            // (the first pickup of each type also shows a hint in the original;
            // the port has no message line).
            if (b != 0) {
                // msg_token(): a TOKEN touching a DEMON or ROMAN is consumed
                // and sets that enemy's info1, which stops it attacking.
                // The port stores info1 in p1b.
                BoardObject& other = objects_[static_cast<size_t>(b)];
                if (other.kind == 7 || other.kind == 68) {
                    other.p1b = 1;
                    kill_obj(a);
                    other.flags |= 0xC000;
                    return true;
                }
                return false;
            }
            // First pickup of an item type shows the original hint line
            // (DGROUP:0x0F00 far-pointer table; values documented in
            // docs/jill1-kind-handlers.md #28).
            static const char* const kHints[16] = {
                "FOOF!",
                "USE KEYS TO OPEN DOORS",
                "YOU FOUND A KNIFE",
                "YOU FOUND A GEM",
                nullptr, nullptr, nullptr, nullptr,
                "YOU FOUND A SPINNING BLADE",
                "EXTRA JUMPING POWER",
                "SHIELD OF INVINCIBILITY",
                nullptr, nullptr, nullptr, nullptr, nullptr,
            };
            if (o.p13 >= 0 && o.p13 < 16 && !item_hint_[o.p13] &&
                kHints[o.p13]) {
                put_bottom_msg(kHints[o.p13]);
                item_hint_[o.p13] = true;
            }
            if (o.p13 == 0 || (o.p13 >= 4 && o.p13 <= 7)) {
                // 1A41:0099 -> 1FAE:2E61: transformation tokens morph Jill
                // back / into the fish, spider, bird or frog form, then jump
                // straight to the handler tail.  The original does **not**
                // add the item to the inventory and does **not** remove the
                // token, so it stays on the board and can be touched again
                // to re-activate the form.  (A repeat touch is a no-op while
                // Jill is already in that form - 1FAE:005E returns early.)
                morph_player(o.p13);
                o.flags |= 0xC000;
                return true;
            }
            add_item(o.p13);
            sound(3, 0x19);
            kill_obj(a);
            return true;
        }

        case 49:  // EPIC (1a41:29fa): eleven player touches, then it explodes
            if (b == 0) {
                add_score(profile_->epic_score, o.x, o.y);
                o.state = static_cast<uint16_t>(o.state + 1);
                if (o.state < 0x0B) {
                    sound(2, 0x20);
                } else {
                    explode1(o.x, o.y, 10);
                    kill_obj(a);
                    sound(3, 0x30);
                }
                return true;
            }
            return false;

        case 4:   // BIGANT
        case 8:   // BUNNY
        case 9:   // INCHWORM
        case 11:  // BOBSLUG
        case 17:  // FATSO
        case 22:  // FROG
        case 29:  // ANT
        case 43:  // BAT
        case 47:  // CRAB
            if (b == 0) {
                hit_player(a);
                return true;
            }
            return false;

        case 5:  // FLY (1644:1789)
            if (b == 0) {
                explode1(o.x, o.y, 4);
                player_kill(1, 0);
                kill_obj(a);
                return true;
            }
            return false;

        case 7:  // DEMON (1644:2974)
            if (b == 0) {
                if (o.p1b == 0) {  // info1: pacified by a TOKEN
                    hit_player(a);
                }
                return true;
            }
            if (profile_->kind(other_kind).flags & 0x4000) {
                if (o.state == 0) {
                    ++o.p11;
                    if (o.p11 < 6) {
                        explode1(o.x, o.y, 4);
                    } else {
                        explode2(a);
                        kill_obj(a);
                        return true;
                    }
                }
                o.state = 4;
                return true;
            }
            return false;

        case 10:  // ZAPPER (1644:1d91): lethal, no cooldown check
            if (b == 0) {
                player_kill(0x10, 2);
                return true;
            }
            return false;

        case 31:  // FIRE (1a41:0160): one-shot burn
            if (b == 0 && o.state != 1) {
                player_kill(2, 0);
                explode2(0);
                objects_[static_cast<size_t>(a)].state = 1;
                return true;
            }
            return false;

        case 39:  // SNAKE (1a41:0dcb)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            if ((profile_->kind(other_kind).flags & 0x4000) && o.state == 0) {
                stamp_footprint(a);
                o.state = 0x10;
                // msg_snake() subtracts 8 from XL on every weapon hit and
                // kills only when it drops *below* 24.  Stopping at 24 and
                // killing on <= made it die one hit early.
                o.w -= 8;
                if (o.w < 0x18) {
                    killaward(a);
                } else {
                    // The original plays the segment-hit sound only when the
                    // snake survives (JOBJ2.C:420-423).
                    sound(3, 0x1F);
                }
                return true;
            }
            return false;

        case 41:  // BOLL (1a41:1261)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            return false;

        case 44:  // KNIGHT (1a41:1bb4): hazard, immune to weapons
            if (b == 0) {
                if (o.state == 1) {
                    const char* message = game_.id == "onesimus"
                                              ? "Try to avoid the knights"
                                              : "The knight slices Jill in half";
                    put_bottom_msg(message, 7);
                    player_kill(0x10, 2);
                }
                return true;
            }
            if (profile_->kind(other_kind).flags & 0x4000) {
                if (!knight_hint_) {
                    put_bottom_msg("YOUR FEEBLE ATTEMPT FAILS.", 2);
                    knight_hint_ = true;
                }
                return false;
            }
            return false;

        case 45:  // BEENEST (1a41:1e13)
            if (profile_->kind(other_kind).flags & 0x4000) {
                add_score(profile_->kind(45).count, o.x, o.y);
                explode1(o.x, o.y, 10);
                kill_obj(a);
                sound(3, 0x20);
                return true;
            }
            return false;

        case 46:  // BEESWARM (1a41:2069)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            return false;

        case 48:  // CROC (1a41:269f)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            if ((profile_->kind(other_kind).flags & 0x4000) && o.state == 0) {
                stamp_footprint(a);
                o.state = 0x10;
                int sx = 0;
                int sy = 0;
                pointvect(a, sx, sy);
                if (o.dx * sx < 1) {
                    killaward(a);
                } else {
                    o.dx = -o.dx;
                }
                return true;
            }
            return false;

        case 51:  // SKULL (1a41:3029): no hit branch
            return false;

        case 53:  // PAC (1a41:3402)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            if (other_kind == 0x3E) {  // FIREBULLET
                kill_obj(a);
                return true;
            }
            return false;

        case 58:  // BUBBLE (1a41:3834): no hit branch
            return true;

        case 59:  // JELLYFISH (1a41:3957)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            if (profile_->kind(other_kind).flags & 0x4000) {
                explode1(o.x, o.y, 0x14);
                kill_obj(a);
                return true;
            }
            return false;

        case 60:  // BADFISH (1a41:3d03)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            if (profile_->kind(other_kind).flags & 0x4000) {
                killaward(a);
                return true;
            }
            return false;

        case 61: {  // ELEV (1a41:3fe8): ride up/down on contact
            if (b != 0) {
                return false;
            }
            const int col = o.x >> 4;
            const int row = o.y >> 4;
            o.state = 6;
            if (!elev_hint_) {
                put_bottom_msg("Press UP/DOWN to use elevator", 2);
                elev_hint_ = true;
            }
            BoardObject& p = objects_[0];
            const int px = p.x;
            if (in_.v < 0) {
                p.dy = 0;
                if (o.p0f != in_.v) {
                    sound(2, 0x1D);
                }
                if (just_move(0, px, (row - 2) << 4)) {
                    set_origin(a, o.x, o.y - 0x10);
                    if (col >= 0 && col < Board::kCols && row >= 0 &&
                        row < Board::kRows) {
                        map_[col * Board::kRows + row] = 0xC08A;
                    }
                }
            } else if (in_.v > 0) {
                p.dy = 0;
                if (o.p0f != in_.v) {
                    sound(2, 0x1E);
                }
                if (col >= 0 && col < Board::kCols && row + 1 < Board::kRows &&
                    (map_[col * Board::kRows + row + 1] & 0x3FFF) == 0x8A) {
                    map_[col * Board::kRows + row + 1] = static_cast<uint16_t>(
                        (map_[col * Board::kRows + row] & 0x3FFF) | 0xC000);
                    set_origin(a, o.x, o.y + 0x10);
                    just_move(0, px, row << 4);
                }
            }
            o.p0f = in_.v;
            return true;
        }

        case 6:  // MACROTRIG (1a41:4c75): blocks the player
            return true;

        case 15:  // PAD (1644:28a4): tells its trigger channel it was touched
            if (b == 0) {
                int code = (o.state == -1) ? 4 : (o.state == 1 ? 5 : 3);
                send_trig(o.p13, code, a);
                return true;
            }
            return false;

        case 18:  // FIREBALL (1644:3105)
            if (b == 0) {
                hit_player(a);
                explode2(0);  // original: _explode2(0) = at the player
                return true;
            }
            return false;

        case 30:  // PHOENIX (1644:198a)
            if (b == 0) {
                explode1(o.x, o.y, 4);
                player_kill(1, 0);
                explode2(0);  // original: _explode2(0) = at the player
                kill_obj(a);
                return true;
            }
            return false;

        case 32:  // SWITCH (1a41:02ab): up/down toggles the channel
            if (b != 0) {
                return false;
            }
            if (in_.v != 0) {
                objects_[0].dy = 0;
                if (!switch_hint_) {
                    put_bottom_msg("PRESS UP/DOWN TO TOGGLE SWITCH");
                    switch_hint_ = true;
                }
            }
            if (in_.v < 0 && o.state == 1) {
                o.state = 0;
                sound(2, 0x17);
                send_trig(o.p13, o.dx == 1 ? 3 : 5, a);
            } else if (in_.v > 0 && o.state == 0) {
                o.state = 1;
                sound(2, 0x18);
                send_trig(o.p13, o.dx == 1 ? 3 : 4, a);
            }
            return true;

        case 35:  // BOULDER (1a41:05f6)
            if (b == 0) {
                hit_player(a);
                return true;
            }
            return false;

        case 38:  // STALAG (1a41:0c54): 2 damage
            if (b == 0) {
                player_kill(2, 2);
                return true;
            }
            return false;

        case 52:  // BUTTON (1a41:3261)
            if (o.p0f == 0) {
                o.state = 1 - o.state;
                if (o.state == 1) {
                    send_trig(o.p13, 4, a);
                    sound(3, 0x2C);
                } else {
                    send_trig(o.p13, 5, a);
                    sound(3, 0x2C);
                }
            }
            o.p0f = 3;
            return true;

        case 23:  // TINY (map Jill): handler ignores the hit action
            return true;

        case 16:  // WISEMAN (1644:234b): talking NPC
            if (b == 0 && o.ttl == 0) {
                put_bottom_msg(o.text, 7);
                o.ttl = 3;
                return true;
            }
            return false;

        case 34:  // TXTMSG (1a41:4c8f): per-board message, gated by state
            if (b == 0 && o.state == 0) {
                put_bottom_msg(o.text, 7);
                sound(3, 0x14);
                o.state = 8;
                return true;
            }
            return false;

        case 65: {  // VINECLIMB (Jill 1 1a41:48f9, Jill 2/3 1a53:49b1)
            if (b != 0) {
                return false;
            }
            BoardObject& p = objects_[0];
            static const uint16_t kFlags[6] = {1, 0, 1, 0, 2, 2};
            const bool invulnerable =
                p.state >= 0 && p.state < 6 && (kFlags[p.state] & 2) != 0;
            if (game_.id == "jill1") {
                // Jill 1: the invulnerability bit gates the whole block; push
                // left and fall back to the right when that side is blocked.
                // There is no p13 stun here (that is the Jill 2/3 variant).
                if (!invulnerable) {
                    if (!just_move(0, p.x - 8, p.y)) {
                        just_move(0, p.x + 8, p.y);
                    }
                    p.state = 0;
                    p.p1b = 0;
                    hit_player(a);
                }
            } else {
                just_move(0, p.x + (invulnerable ? 8 : -8), p.y);
                p.state = 0;
                p.p13 += 0x0F;
                hit_player(a);
            }
            return true;
        }

        case 66:  // FLAG (1a53:4baa): one-shot score pickup
            if (b == 0 && o.state == 0) {
                o.state = 1;
                add_score(6, o.x, o.y);
                sound(2, 0x20);
                explode1(o.x, o.y, 5);
                return true;
            }
            return false;

        case 68:  // ROMAN (1650:2f6b): contact damage, guarded by p1b
            if (b == 0) {
                if (o.p1b == 0) {
                    hit_player(a);
                }
                return true;
            }
            return false;

        case 64:  // EYE: scenery, no hit response
        case 67:  // MAPDEMO: overlay, no hit response
            return false;

        default:
            return false;
    }
}

void Engine::kill_obj(int i) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    o.flags |= 0xC000;
    o.kind = 3;  // KILLME
}

// FUN_26f4_2506: at the end of the frame the original compacts the object
// array, dropping every kind-3 record.  Without this the port keeps corpses
// forever, so add_obj eventually hits the 0x100 cap and weapons/particles stop
// appearing.  Called at the start of tick(), when the previous frame's render
// has finished and no stale index is in use.
void Engine::compact_objects() {
    size_t w = 0;
    for (size_t r = 0; r < objects_.size(); ++r) {
        if (objects_[r].kind == 3) {
            continue;
        }
        if (w != r) {
            objects_[w] = std::move(objects_[r]);
        }
        ++w;
    }
    if (w != objects_.size()) {
        objects_.resize(w);
    }
}

void Engine::add_score(int n, int x, int y) {
    uint32_t s = score() + static_cast<uint32_t>(n);
    header_[0x26] = static_cast<uint8_t>(s & 0xFF);
    header_[0x27] = static_cast<uint8_t>((s >> 8) & 0xFF);
    header_[0x28] = static_cast<uint8_t>((s >> 16) & 0xFF);
    header_[0x29] = static_cast<uint8_t>((s >> 24) & 0xFF);

    int idx = add_obj(27, x, y);
    if (idx < 0) {
        return;
    }
    BoardObject& p = objects_[static_cast<size_t>(idx)];
    p.state = n;
    p.p13 = 0x10;
    int px = has_player_ ? objects_[0].x : 0;
    p.dy = ((px < x) ? 1 : 0) - ((x < px) ? 1 : 0);
    p.dy *= 2;
    // _setobjsize: SCORE width follows the digit count.
    int digits = 1;
    for (int v = n; v >= 10; v /= 10) {
        ++digits;
    }
    p.w = static_cast<uint16_t>(digits * 4);
}

// 1A41:09A8: spawn `n` EXPL1 objects (kind 36) with a random spread.
void Engine::explode1(int x, int y, int n) {
    for (int i = 0; i < n; ++i) {
        int idx = add_obj(36, x, y);
        if (idx < 0) {
            return;
        }
        BoardObject& e = objects_[static_cast<size_t>(idx)];
        e.dx = rnd(7) - 3;
        e.dy = rnd(0x0B) - 8;
        e.state = static_cast<uint16_t>(rnd(3));
    }
}

int Engine::rnd(int mod) {
    // 2CA6:0015: Turbo C rand() - 32-bit seed, seed = seed * 0x015A4E35 + 1,
    // result = (seed >> 16) & 0x7FFF.  Recorded macros reseed to 12345
    // (0x3039, 1415:05B2), so using the real generator is what keeps enemy
    // and caption randomness in step with the recording.
    rng_ = rng_ * 0x015A4E35u + 1u;
    const uint32_t value = (rng_ >> 16) & 0x7FFFu;
    if (mod <= 0) {
        return 0;
    }
    return static_cast<int>(value % static_cast<uint32_t>(mod));
}

int Engine::view_x() const {
    if (view_ox_ >= 0) {
        return view_ox_;
    }
    if (force_full_view_) {
        return 0;
    }
    return (hud_classic_ && !hud_hidden_) ? classic_view_x() : 0;
}

int Engine::modern_hud_height() const {
    if (hud_font_scale_ == 100) {
        return kModernBarH + kModernBarShadow;
    }
    const int glyph = std::max(8, (8 * hud_font_scale_ + 99) / 100);
    const int pad = std::max(2, (2 * hud_font_scale_ + 50) / 100);
    return std::max(kModernBarH, glyph + 2 * pad) + kModernBarShadow;
}

int Engine::view_y() const {
    if (view_oy_ >= 0) {
        return view_oy_;
    }
    if (force_full_view_) {
        return 0;
    }
    if (hud_classic_ && !hud_hidden_) {
        return kClassicViewY;
    }
    return hud_hidden_ ? 0 : modern_hud_height();
}

int Engine::view_w() const {
    if (view_ow_ > 0) {
        return view_ow_;
    }
    if (force_full_view_) {
        return Framebuffer::W;
    }
    return (hud_classic_ && !hud_hidden_) ? classic_view_w() : Framebuffer::W;
}

int Engine::view_h() const {
    if (view_oh_ > 0) {
        return view_oh_;
    }
    if (force_full_view_) {
        return Framebuffer::H;
    }
    if (hud_classic_ && !hud_hidden_) {
        return classic_view_h();
    }
    return hud_hidden_ ? Framebuffer::H : Framebuffer::H - modern_hud_height();
}

int Engine::view_center_x() const {
    return view_w() / 2;
}

int Engine::view_center_y() const {
    return view_h() / 2;
}

void Engine::clamp_camera() {
    const int max_x = std::max(0, Board::kCols * 16 - view_w());
    const int max_y = std::max(0, Board::kRows * 16 - view_h());
    cam_x_ = std::max(0, std::min(max_x, cam_x_));
    cam_y_ = std::max(0, std::min(max_y, cam_y_));
}

void Engine::follow_camera() {
    if (!has_player_) {
        return;
    }
    const BoardObject& p = objects_[0];
    // Recorded macros were made with the original edge-triggered scroll, and
    // that camera rect decides which off-screen objects (VINECLIMB sparks,
    // etc.) update each tick.  A centred follow therefore changes their phase
    // and eventually the demo path, so macro playback always uses it.
    if (classic_camera_ || macro_playing_) {
        // 1FAE:000D: the original only scrolls when the player leaves a dead
        // zone.  View w/h are the scroll-window tile counts set by the view
        // mode (15 x 11 for normal play); the horizontal step is 8 px (4 for
        // the 4-px-wide TINY form) and the vertical step is the update result.
        const int vw = view_w();
        // Widescreen widens the dead zone with the view; the original 320-px
        // path keeps its exact 15-tile / 0x58 / 0x68 constants so demos and
        // normal play are unchanged.
        const int scroll_w = vw <= 240 ? 15 * 16 : vw;
        const int left_zone = vw <= 240 ? 0x58 : 0x58 * vw / 240;
        const int right_zone = vw <= 240 ? 0x68 : 0x68 * vw / 240;
        if (p.x < cam_x_ + left_zone) {
            if (cam_x_ >= 8) {
                cam_x_ -= 8;
            }
        } else if (p.x > cam_x_ + scroll_w - right_zone) {
            const int tiles = (scroll_w + 15) / 16 + 1;
            const int limit = (Board::kCols - tiles - 1) * 16;
            if (cam_x_ < limit) {
                cam_x_ += 8;
            }
        }
        // Vertical dead zone (1FAE:000D): keep the player between 0x20 and
        // 0x50 px below the viewport top.  Inside the zone the camera moves by
        // the step the player's crouch/vertical-input branch stored in
        // DGROUP:0xBAB2 (+/-2 from that dy); outside it snaps to the nearest
        // edge.  The bounds are clamped to 0x360 ((0x41 - 11) << 4), which is
        // the original's hard camera-y limit.
        const int y_limit = 0x360;
        const int lo = std::max(0, std::min(y_limit, p.y - 0x50));
        const int hi = std::max(0, std::min(y_limit, p.y - 0x20));
        const int target = cam_y_ + cam_step_;
        if (target >= lo && target <= hi) {
            cam_y_ = target;
        } else if (cam_y_ > hi) {
            cam_y_ = hi;
        } else if (cam_y_ < lo) {
            cam_y_ = lo;
        }
        clamp_camera();
        return;
    }
    int tx = p.x + 8 - sim_center_x();
    int ty = p.y + 16 - sim_center_y();
    tx = std::max(0, std::min(tx, Board::kCols * 16 - sim_view_w()));
    ty = std::max(0, std::min(ty, Board::kRows * 16 - sim_view_h()));
    // Follow fast movement without the old +/-8 px/tick lag.  Horizontal
    // walking is 8 px/tick, but a fall reaches 16 px/tick and the speed cheat
    // can move faster, so the vertical step is larger.  A large jump (respawn,
    // warp) snaps immediately instead of scrolling across the board.
    auto follow = [](int target, int cam, int max_step, int snap) {
        const int d = target - cam;
        if (d > snap || d < -snap) {
            return d;
        }
        return std::max(-max_step, std::min(max_step, d));
    };
    cam_x_ += follow(tx, cam_x_, 16, 96);
    if (cam_step_ != 0) {
        // Looking up/down (crouch branch) stores +/-2 in cam_step_.  The
        // original scrolls the camera with it even outside the edge zones;
        // the centred follow above cannot see that input because the player
        // itself does not move while crouching.
        const int y_limit = 0x360;
        const int lo = std::max(0, std::min(y_limit, p.y - 0x50));
        const int hi = std::max(0, std::min(y_limit, p.y - 0x20));
        const int target = cam_y_ + cam_step_;
        if (target >= lo && target <= hi) {
            cam_y_ = target;
        } else if (cam_y_ > hi) {
            cam_y_ = hi;
        } else if (cam_y_ < lo) {
            cam_y_ = lo;
        }
    } else {
        cam_y_ += follow(ty, cam_y_, 24, 96);
    }
    clamp_camera();
}

void Engine::render_at(Framebuffer& fb, int x, int y, bool with_hud) {
    // Explicit camera for menu/splash/editor backdrops: these deliberately crop
    // arbitrary board areas (e.g. the classic menu panel at 1808,864), so do
    // not apply the gameplay camera clamp here.
    cam_x_ = x;
    cam_y_ = y;
    prev_cam_x_ = x;
    prev_cam_y_ = y;
    order_.clear();
    order_.reserve(objects_.size());
    for (int i = 0; i < static_cast<int>(objects_.size()); ++i) {
        order_.push_back(i);
    }
    std::stable_sort(order_.begin(), order_.end(), [this](int a, int b) {
        const BoardObject& oa = objects_[static_cast<size_t>(a)];
        const BoardObject& ob = objects_[static_cast<size_t>(b)];
        const auto layer = [](const BoardObject& o) {
            if (o.kind == 20 || o.kind == 21 || o.kind == 32 || o.kind == 61) {
                return -0x10000;
            }
            if (o.kind == 27) {
                return 0x10000;  // score popups over other objects
            }
            return static_cast<int>(o.y);
        };
        return layer(oa) < layer(ob);
    });
    // Backdrop renders (menu, splash, ending, editor) must always cover the
    // whole frame; the in-game HUD offset belongs only to the live viewport.
    const bool saved_full = force_full_view_;
    force_full_view_ = !with_hud;
    render(fb, with_hud, 1.0f);
    force_full_view_ = saved_full;
}

// Sample a wider world render into the playfield rect with full bilinear
// filtering.  The camera was widened before the source was drawn, so the result
// shows more of the level.  Sharpness is an unsharp mask applied AFTER bilinear
// sampling (never a change of sampling weights): reducing the weights made
// pixels pop between palette entries as the camera moved, which is the visible
// horizontal/vertical shimmer.  The filter below is continuous in sub-pixel
// phase, so edges get crisper without temporal aliasing.
static void blit_antialiased(Framebuffer& dst, const Framebuffer& src,
                             int dx, int dy, int dw, int dh, int sharpness,
                             const uint8_t pal[768],
                             const uint8_t lut[32768]) {
    const int sw = src.w;
    const int sh = src.h;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) {
        return;
    }
    const int sharp = std::max(0, std::min(100, sharpness));
    // Sampling tables are recomputed only when the rect size changes, not per
    // pixel/frame.  On slow targets this removes all float work from the blit.
    static std::vector<int> tx0, tx1, twx, ty0, ty1, twy;
    static int c_src_w = 0, c_src_h = 0, c_dst_w = 0, c_dst_h = 0;
    auto build_axis = [](std::vector<int>& lo, std::vector<int>& hi,
                         std::vector<int>& weight, int src_n, int dst_n) {
        lo.resize(dst_n);
        hi.resize(dst_n);
        weight.resize(dst_n);
        for (int d = 0; d < dst_n; ++d) {
            const float f = ((static_cast<float>(d) + 0.5f) * src_n / dst_n)
                            - 0.5f;
            const int i0 = std::max(0, static_cast<int>(f));
            lo[d] = i0;
            hi[d] = std::min(i0 + 1, src_n - 1);
            int w = static_cast<int>((f - i0) * 256.0f + 0.5f);
            weight[d] = std::max(0, std::min(256, w));
        }
    };
    if (sw != c_src_w || sh != c_src_h || dw != c_dst_w || dh != c_dst_h) {
        build_axis(tx0, tx1, twx, sw, dw);
        build_axis(ty0, ty1, twy, sh, dh);
        c_src_w = sw; c_src_h = sh; c_dst_w = dw; c_dst_h = dh;
    }
    auto quant = [&](int r, int g, int b) {
        return lut[((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)];
    };
    for (int y = 0; y < dh; ++y) {
        const int y0 = ty0[static_cast<size_t>(y)];
        const int y1 = ty1[static_cast<size_t>(y)];
        const int wy = twy[static_cast<size_t>(y)];
        for (int x = 0; x < dw; ++x) {
            const int x0 = tx0[static_cast<size_t>(x)];
            const int x1 = tx1[static_cast<size_t>(x)];
            const int wx = twx[static_cast<size_t>(x)];
            const uint8_t c00 = src.get(x0, y0);
            const uint8_t c10 = src.get(x1, y0);
            const uint8_t c01 = src.get(x0, y1);
            const uint8_t c11 = src.get(x1, y1);
            int r = pal[c00 * 3 + 0] * (256 - wx) / 256;
            int g = pal[c00 * 3 + 1] * (256 - wx) / 256;
            int b = pal[c00 * 3 + 2] * (256 - wx) / 256;
            if (wx) {
                r += pal[c10 * 3 + 0] * wx / 256;
                g += pal[c10 * 3 + 1] * wx / 256;
                b += pal[c10 * 3 + 2] * wx / 256;
            }
            const int r0 = r;
            const int g0 = g;
            const int b0 = b;
            r = r0 * (256 - wy) / 256;
            g = g0 * (256 - wy) / 256;
            b = b0 * (256 - wy) / 256;
            if (wy) {
                int rl = pal[c01 * 3 + 0] * (256 - wx) / 256;
                int gl = pal[c01 * 3 + 1] * (256 - wx) / 256;
                int bl = pal[c01 * 3 + 2] * (256 - wx) / 256;
                if (wx) {
                    rl += pal[c11 * 3 + 0] * wx / 256;
                    gl += pal[c11 * 3 + 1] * wx / 256;
                    bl += pal[c11 * 3 + 2] * wx / 256;
                }
                r += rl * wy / 256;
                g += gl * wy / 256;
                b += bl * wy / 256;
            }
            if (sharp > 0) {
                // Contrast gain around mid grey is independent of the sample
                // phase, unlike an unsharp mask (whose 2x2 neighbourhood
                // changes as the camera moves, producing shimmer).
                const int gain = 100 + sharp;  // 100..200 percent
                r = 128 + (r - 128) * gain / 100;
                g = 128 + (g - 128) * gain / 100;
                b = 128 + (b - 128) * gain / 100;
                r = std::max(0, std::min(255, r));
                g = std::max(0, std::min(255, g));
                b = std::max(0, std::min(255, b));
            }
            dst.put(dx + x, dy + y, quant(r, g, b));
        }
    }
}

void Engine::set_display_palette(const uint8_t rgb[768]) {
    if (std::memcmp(display_palette_, rgb, 768) == 0) {
        return;
    }
    std::memcpy(display_palette_, rgb, 768);
    for (int key = 0; key < 32768; ++key) {
        const int r = ((key >> 10) & 31) << 3;
        const int g = ((key >> 5) & 31) << 3;
        const int b = (key & 31) << 3;
        long long best = (1LL << 62);
        int pick = 0;
        for (int i = 0; i < 256; ++i) {
            const long long dr = r - display_palette_[i * 3 + 0];
            const long long dg = g - display_palette_[i * 3 + 1];
            const long long db = b - display_palette_[i * 3 + 2];
            const long long d = dr * dr + dg * dg + db * db;
            if (d < best) {
                best = d;
                pick = i;
            }
        }
        palette_lut_[key] = static_cast<uint8_t>(pick);
    }
    palette_lut_dirty_ = false;
}

void Engine::compose_zoomed_world(Framebuffer& fb) {
    const int vx = view_x();
    const int vy = view_y();
    const int vw = view_w();
    const int vh = view_h();
    if (vw <= 0 || vh <= 0) {
        return;
    }
    // At 70% the view covers 1/0.7 ~= 1.43x more board in each axis.
    const int zw = std::min(Framebuffer::W * 2, vw * 100 / playfield_zoom_);
    const int zh = std::min(Framebuffer::H * 2, vh * 100 / playfield_zoom_);
    Framebuffer world;
    world.resize(zw, zh);

    const int saved_cam_x = cam_x_;
    const int saved_cam_y = cam_y_;
    // Keep the normal playfield centre fixed while widening the camera.
    cam_x_ = std::max(0, std::min(
        Board::kCols * 16 - zw, saved_cam_x + vw / 2 - zw / 2));
    cam_y_ = std::max(0, std::min(
        Board::kRows * 16 - zh, saved_cam_y + vh / 2 - zh / 2));
    view_ox_ = 0;
    view_oy_ = 0;
    view_ow_ = zw;
    view_oh_ = zh;
    composing_zoomed_ = true;
    suppress_ui_ = true;
    const bool saved_skip_world = skip_world_;
    skip_world_ = false;  // this is the one and only world render
    render(world, false, 1.0f);
    skip_world_ = saved_skip_world;
    suppress_ui_ = false;
    composing_zoomed_ = false;
    view_ox_ = view_oy_ = view_ow_ = view_oh_ = -1;
    cam_x_ = saved_cam_x;
    cam_y_ = saved_cam_y;

    if (palette_lut_dirty_) {
        uint8_t fallback[768];
        vga_default_palette(fallback);
        set_display_palette(fallback);
    }
    blit_antialiased(fb, world, vx, vy, vw, vh, ant_sharpness_,
                     display_palette_, palette_lut_);
}

void Engine::render(Framebuffer& fb, bool with_hud, float alpha) {
    float a = std::max(0.0f, std::min(1.0f, alpha));
    if (turtle_) {
        // A turtle update covers two 18.2 Hz periods: the first presentation
        // tick blends 0..0.5, the skipped one 0.5..1.
        a = (slow_phase_ ? 0.5f : 0.0f) + a * 0.5f;
    }
    const bool blend = a < 0.999f;
    std::vector<std::pair<int, int>>& saved = interp_saved_;
    saved.clear();
    const int saved_cam_x = cam_x_;
    const int saved_cam_y = cam_y_;
    if (blend) {
        saved.reserve(objects_.size());
        auto mix = [a](int prev, int cur) {
            return prev + static_cast<int>(
                              (static_cast<float>(cur - prev) * a) +
                              (cur >= prev ? 0.5f : -0.5f));
        };
        for (BoardObject& o : objects_) {
            saved.emplace_back(o.x, o.y);
            // An ELEV car is locked to the 0x8A shaft tiles, which are copied
            // down/up on the logic tick.  Sliding the 20x28 car (with its
            // stalk) between ticks while the tiles snap makes its top detach
            // from the shaft and the tiles appear to flicker.  Keep the car
            // snapped to the same tick as its shaft.
            if (o.kind == 61) {
                continue;
            }
            o.x = mix(o.prev_x, o.x);
            o.y = mix(o.prev_y, o.y);
        }
        cam_x_ = std::max(0, std::min(Board::kCols * 16 - sim_view_w(),
                                     mix(prev_cam_x_, cam_x_)));
        cam_y_ = std::max(0, std::min(Board::kRows * 16 - sim_view_h(),
                                     mix(prev_cam_y_, cam_y_)));
    }

    fb.clear(0);
    // An external pack can supply a whole-board backdrop.  Tiles are then
    // drawn with colour 0 treated as transparent so the picture shows through
    // the open areas of the art.
    const std::vector<uint8_t>* bg = nullptr;
    if (ext_visuals_) {
        bg = ext_visuals_->board(board_name_);
    }
    const bool bg_ok = bg && bg->size() == fb.px.size();
    // Separate the eye separation from convergence.  The backdrop is normally
    // at the screen plane, tiles get half the separation and objects the full
    // separation.  Positive convergence pulls every layer inward, including the
    // backdrop, so the whole view can be made comfortable on a given display.
    const int eye = stereo_shift_ < 0 ? -1 : (stereo_shift_ > 0 ? 1 : 0);
    const int depth = std::abs(stereo_shift_);
    const int bg_shift = eye * stereo_convergence_;
    const int tile_shift = eye * (depth / 2 + stereo_convergence_);
    const int object_shift = eye * (depth + stereo_convergence_);

    if (!skip_world_) {
    if (bg_ok) {
        if (bg_shift == 0) {
            fb.px = *bg;
        } else {
            for (int y = 0; y < Framebuffer::H; ++y) {
                for (int x = 0; x < Framebuffer::W; ++x) {
                    int sx = x - bg_shift;
                    sx = std::max(0, std::min(Framebuffer::W - 1, sx));
                    fb.px[static_cast<size_t>(y) * Framebuffer::W + x] =
                        (*bg)[static_cast<size_t>(y) * Framebuffer::W + sx];
                }
            }
        }
    }
    int c0 = cam_x_ >> 4;
    int c1 = std::min(Board::kCols - 1, (cam_x_ + view_w()) >> 4);
    int r0 = cam_y_ >> 4;
    int r1 = std::min(Board::kRows - 1, (cam_y_ + view_h()) >> 4);
    // Resolve a tile id to its shape, honouring external pack overrides.
    auto shape_for = [&](uint16_t tile_id) -> uint16_t {
        uint16_t sh = tiles_.at(tile_id).shape;
        if (ext_visuals_) {
            // Tile animation rewrites the live record's shape, so fall back to
            // the pack override of the tile's original shape.
            const int entry = (sh >> 8) & 0x3F;
            const int index = sh & 0xFF;
            if (!ext_visuals_->shape((entry << 8) | index)) {
                const uint16_t base = tiles_.base_shape(tile_id);
                const int bentry = (base >> 8) & 0x3F;
                const int bindex = base & 0xFF;
                if (ext_visuals_->shape((bentry << 8) | bindex)) {
                    sh = base;
                }
            }
        }
        return sh;
    };
    for (int c = c0; c <= c1; ++c) {
        for (int r = r0; r <= r1; ++r) {
            const uint16_t id = map_[c * Board::kRows + r] & 0x3FFF;
            const int sx = c * 16 - cam_x_ + view_x() + tile_shift;
            const int sy = r * 16 - cam_y_ + view_y();
            // msg_block() draws the tile to the left (pillars) or above (red
            // platforms) first as a backdrop, then the tile's masked shape.
            if (id >= 100 && id <= 102) {
                if (c > 0) {
                    const uint16_t bg =
                        map_[(c - 1) * Board::kRows + r] & 0x3FFF;
                    draw_shape(fb, shape_for(bg), sx, sy, bg_ok);
                }
                draw_shape(fb,
                           static_cast<uint16_t>(shape_for(id) ^ 0x4000),
                           sx, sy, true);
            } else if (id >= 103 && id <= 105) {
                if (r > 0) {
                    const uint16_t bg =
                        map_[c * Board::kRows + (r - 1)] & 0x3FFF;
                    draw_shape(fb, shape_for(bg), sx, sy, bg_ok);
                }
                draw_shape(fb,
                           static_cast<uint16_t>(shape_for(id) ^ 0x4000),
                           sx, sy, true);
            } else {
                draw_shape(fb, shape_for(id), sx, sy, bg_ok);
            }
        }
    }

    const int object_cam_x = cam_x_;
    cam_x_ -= object_shift;
    for (int i : order_) {
        const BoardObject& o = objects_[static_cast<size_t>(i)];
        if (hide_text_kinds_ && (o.kind == 20 || o.kind == 21)) {
            continue;
        }
        if (o.kind == 0) {
            player_draw(i, fb);
        } else if (o.kind >= 54 && o.kind <= 57) {
            form_draw(i, fb);
        } else if (o.kind == 23) {
            // TINY: 4x10 sheet 0x10, drawn 2 px below the origin.
            int entry = profile_->kind(23).tileset;  // 0x10
            int frame;
            if (o.dx == 0) {
                frame = (o.dy < 0 ? 6 : 4) + (o.p11 & 1);
            } else {
                frame = (o.dx < 0 ? 8 : 0) + (o.p11 & 3);
            }
            draw_shape(fb, (entry << 8) | frame, o.x - cam_x_ + view_x(),
                       o.y - cam_y_ + view_y() + 2, true);
        } else {
            draw_object(i, fb);
        }
    }
    cam_x_ = object_cam_x;
    }  // !skip_world_

    // At 100% Ant Mode is off: no offscreen render, no camera shift, no
    // bilinear composite -- the original 1:1 world rendering path is used.
    if (kAntModeEnabled && with_hud && !force_full_view_ &&
        !composing_zoomed_ && playfield_zoom_ < 100) {
        // compose_zoomed_world renders again with alpha 1; that nested render
        // reuses interp_saved_ and would otherwise erase this frame's saved
        // positions before the restore below (visible as drift at high fps).
        const auto saved_positions = saved;
        skip_world_ = true;  // avoid drawing the world twice this frame
        compose_zoomed_world(fb);
        skip_world_ = false;
        saved = saved_positions;
    }

    if (with_hud) {
        if (hud_classic_) {
            render_hud_classic_centered(fb);
        } else {
            render_hud_modern(fb);
        }
        if (minimap_) {
            draw_minimap(fb);
        }
    }
    // The bottom message is game UI, not HUD art, so it is drawn in both HUD
    // styles (and skipped only for the menu theme backdrops, which render with
    // with_hud=false and have no message anyway).
    if (!suppress_ui_) {
        draw_bottom_msg(fb);
        draw_caption(fb);
        draw_message_box(fb);
        draw_text_page(fb);
    }

    if (blend) {
        for (size_t i = 0; i < objects_.size() && i < saved.size(); ++i) {
            objects_[i].x = saved[i].first;
            objects_[i].y = saved[i].second;
        }
        cam_x_ = saved_cam_x;
        cam_y_ = saved_cam_y;
    }
    clamp_camera();
}

// Palette-indexed external overlays (HUD panels, text-page art).  Transparent
// pixels in the source leave the framebuffer untouched.
static void blit_external_picture(Framebuffer& fb, int x, int y,
                                  const ExternalPicture& pic) {
    for (int sy = 0; sy < pic.h; ++sy) {
        for (int sx = 0; sx < pic.w; ++sx) {
            const size_t i = static_cast<size_t>(sy) * pic.w + sx;
            if (i < pic.mask.size() && pic.mask[i]) {
                fb.put(x + sx, y + sy, pic.px[i]);
            }
        }
    }
}

void Engine::draw_classic_backdrop(Framebuffer& fb, const std::string& title,
                                   bool menu) {
    const uint8_t label = static_cast<uint8_t>(hud_text_);
    // Entry 3 frame pieces, matching the measured 320x190 layout:
    //   2/3 top corners, 4 top edge, 10 top junction,
    //   5/6/7/8 bottom corners/edge, 1/0 vertical edges, 13 divider-row edge,
    //   12/11 horizontal divider band, 10 the 16x16 fill.
    auto frame = [&](int entry, int index) {
        return menu ? classic_frame_shape(entry, index)
                    : classic_hud_shape(entry, index);
    };
    const ShapeFrame* fill = frame(3, 0x0A);
    const ShapeFrame* top_left = frame(3, 0x02);
    const ShapeFrame* top_right = frame(3, 0x03);
    const ShapeFrame* top_edge = frame(3, 0x04);
    const ShapeFrame* top_junction = frame(3, 0x0A);
    const ShapeFrame* bottom_left = frame(3, 0x05);
    const ShapeFrame* bottom_edge = frame(3, 0x06);
    const ShapeFrame* bottom_right = frame(3, 0x07);
    const ShapeFrame* bottom_junction = frame(3, 0x08);
    const ShapeFrame* edge_a = frame(3, 0x01);
    const ShapeFrame* edge_b = frame(3, 0x00);
    const ShapeFrame* edge_band = frame(3, 0x0D);
    const ShapeFrame* right_notch_a = frame(3, 0x0E);
    const ShapeFrame* right_notch_b = frame(3, 0x0F);
    const ShapeFrame* band = frame(3, 0x0C);
    const ShapeFrame* band_end = frame(3, 0x0B);

    auto put = [&](const ShapeFrame* f, int x, int y, int sx, int sy) {
        if (!f || f->w <= 0 || f->h <= 0) {
            fb.put(x, y, (((x >> 1) + (y >> 1)) & 1) ? 7 : 8);
            return;
        }
        fb.put(x, y, f->px[(sy % f->h) * f->w + (sx % f->w)]);
    };

    for (int y = 0; y < Framebuffer::H; ++y) {
        for (int x = 0; x < Framebuffer::W; ++x) {
            // Below the frame is the plain hint strip.
            if (y >= classic_frame_h()) {
                fb.put(x, y, 0);
                continue;
            }
            const bool in_view = x >= classic_view_x() &&
                                 x < classic_view_x() + classic_view_w() &&
                                 y >= kClassicViewY &&
                                 y < kClassicViewY + classic_view_h();
            if (in_view) {
                continue;
            }
            if (y < kClassicBorderTop) {
                if (x < classic_panel_x()) {
                    put(top_left, x, y, x, y);
                } else if (x >= Framebuffer::W - kClassicBorderX) {
                    put(top_right, x, y, x - (Framebuffer::W -
                                              kClassicBorderX), y);
                } else {
                    put(top_edge, x, y, x, y);
                }
                continue;
            }
            if (y >= classic_frame_h() - kClassicBorderBottom) {
                if (y >= classic_frame_h() - 2) {
                    fb.put(x, y, 0);
                } else if (x < classic_panel_x()) {
                    put(bottom_left, x, y, x,
                        y - (classic_frame_h() - kClassicBorderBottom));
                } else if (x >= Framebuffer::W - kClassicBorderX) {
                    put(bottom_right, x, y,
                        x - (Framebuffer::W - kClassicBorderX),
                        y - (classic_frame_h() - kClassicBorderBottom));
                } else if (x >= classic_divider_x() &&
                           x < classic_divider_x() + 16) {
                    put(bottom_junction, x, y, x - classic_divider_x(),
                        y - (classic_frame_h() - kClassicBorderBottom));
                } else {
                    put(bottom_edge, x, y, x,
                        y - (classic_frame_h() - kClassicBorderBottom));
                }
                continue;
            }
            const int row = (y - kClassicBorderTop) / 16;
            const int sy = (y - kClassicBorderTop) % 16;
            if (x < classic_panel_x()) {
                if (y >= 80 && y < 96) {
                    put(edge_band, x, y, x, y - 80);
                } else {
                    put(row % 2 == 0 ? edge_a : edge_b, x, y, x, sy);
                }
                continue;
            }
            if (x >= Framebuffer::W - kClassicBorderX) {
                const ShapeFrame* edge = row % 2 == 0 ? edge_a : edge_b;
                if (y >= 32 && y < 48) {
                    edge = right_notch_a;
                } else if (y >= 144 && y < 160) {
                    edge = right_notch_b;
                }
                put(edge, x, y,
                    x - (Framebuffer::W - kClassicBorderX), sy);
                continue;
            }
            if (x >= classic_divider_x() && x < classic_view_x()) {
                if (y >= 80 && y < 96) {
                    put(band_end, x, y, x - classic_divider_x(), y - 80);
                } else {
                    put(row % 2 == 0 ? edge_a : edge_b, x, y,
                        x - classic_divider_x(), sy);
                }
                continue;
            }
            if (x < classic_view_x()) {
                if (y >= 80 && y < 96) {
                    put(band, x, y, x - classic_panel_x(), y - 80);
                } else {
                    put(fill, x, y, x, y);
                }
                continue;
            }
        }
    }

    // The top/bottom strips have a junction tile at the panel/view divider.
    for (int y = 0; y < kClassicBorderTop; ++y) {
        for (int x = classic_divider_x(); x < classic_divider_x() + 16; ++x) {
            put(top_junction, x, y, x - classic_divider_x(), y);
        }
    }
    const int bottom_top = classic_frame_h() - kClassicBorderBottom;  // 176
    for (int y = bottom_top; y < classic_frame_h() - 2; ++y) {
        for (int x = classic_divider_x(); x < classic_divider_x() + 16; ++x) {
            put(bottom_junction, x, y, x - classic_divider_x(),
                y - bottom_top);
        }
    }

    int adv = 8;
    int bank = 1;
    if (static_cast<int>(title.size()) * adv > classic_view_w() - 10) {
        adv = 6;
        bank = 2;
    }
    const int tw = static_cast<int>(title.size()) * adv;
    const int tx = classic_view_x() + (classic_view_w() - tw) / 2;
    const int clean_x = std::max(classic_view_x() + 2, tx);
    if (adv == 8) {
        draw_text_font(fb, clean_x, 4, label, bank, adv, title.c_str());
    } else {
        draw_text_font(fb, clean_x + 1, 6, 0, bank, adv, title.c_str());
        draw_text_font(fb, clean_x, 5, label, bank, adv, title.c_str());
    }
}

void Engine::draw_menu_window(Framebuffer& fb, int x, int y, int w, int h) {
    if (w < 16 || h < 16) {
        return;
    }
    auto part = [&](int index, int px, int py) {
        const ShapeFrame* f = classic_menu_shape(7, index);
        if (!f) {
            return;
        }
        for (int sy = 0; sy < f->h; ++sy) {
            for (int sx = 0; sx < f->w; ++sx) {
                fb.put(px + sx, py + sy,
                       f->px[static_cast<size_t>(sy) * f->w + sx]);
            }
        }
    };
    // Interior: the checkerboard fill (frame 9), tiled in 8x8 cells.
    const ShapeFrame* fill = classic_menu_shape(7, 9);
    for (int yy = y + 8; yy < y + h - 8; yy += 8) {
        for (int xx = x + 8; xx < x + w - 8; xx += 8) {
            if (fill && fill->w > 0 && fill->h > 0) {
                for (int sy = 0; sy < 8 && yy + sy < y + h - 8; ++sy) {
                    for (int sx = 0; sx < 8 && xx + sx < x + w - 8; ++sx) {
                        fb.put(xx + sx, yy + sy,
                               fill->px[(sy % fill->h) * fill->w +
                                        (sx % fill->w)]);
                    }
                }
            } else {
                fb.fill_rect(xx, yy, 8, 8, 0);
            }
        }
    }
    // Frames 1..8 are a scan-order nine-slice: 1/2/3 top row, 4/5 middle
    // edges, 6/7/8 bottom row.  (The old mapping used 5/7 as corners and
    // therefore put the right edge and bottom row in the wrong places.)
    for (int xx = x + 8; xx < x + w - 8; xx += 8) {
        part(2, xx, y);
        part(7, xx, y + h - 8);
    }
    for (int yy = y + 8; yy < y + h - 8; yy += 8) {
        part(4, x, yy);
        part(5, x + w - 8, yy);
    }
    part(1, x, y);
    part(3, x + w - 8, y);
    part(8, x + w - 8, y + h - 8);
    part(6, x, y + h - 8);
}

// Original HUD (22ab:05dd), the optional CLASSIC style.  The board still fills
// the 320x200 buffer; this draws the original screen presentation over it: a
// dithered border/title strip, a 64-px status column (health, level/score,
// inventory) and the INVENTORY caption.  The MODERN style is separate.
void Engine::classic_panel_box(Framebuffer& fb, int x, int y, int w, int h,
                               uint8_t accent) {
    classic_box(fb, x, y, w, h, accent);
    if (hud_flash_ticks_ > 0 && w > 2 && h > 2) {
        // The original switches the panel fill to colour 4 for the damage beat.
        fb.fill_rect(x + 1, y + 1, w - 2, h - 2, 4);
    }
}

void Engine::render_hud_classic_centered(Framebuffer& fb) {
    // The classic HUD geometry now follows Framebuffer::W: the 64-px status
    // panel sits at the left edge, the right border stays 8 px at the far
    // right, and the top/bottom frame rows repeat across the whole width.  So
    // render straight into the wide frame instead of centre-blitting 320 px.
    render_hud_classic(fb);
}

void Engine::render_hud_classic(Framebuffer& fb) {
    if (hud_hidden_) {
        return;
    }
    const uint8_t label = static_cast<uint8_t>(hud_text_);
    const int px = classic_panel_x();
    const int py = kClassicPanelY;
    const int hp = std::max(0, std::min(8, health()));
    // Damage flash: the original swaps the panel fill to colour 4 for a beat.
    const bool flash = hud_flash_ticks_ > 0;
    const uint8_t panel = static_cast<uint8_t>(flash ? 4 : 8);

    if (ext_visuals_ && !hud_layout_.empty()) {
        if (const HudLayout* layout = ext_visuals_->layout(hud_layout_)) {
            draw_hud_layout(fb, *layout);
            return;
        }
    }

    if (ext_visuals_) {
        const ExternalPicture* panel = ext_visuals_->hud(hud_panel_, true);
        if (!panel && !hud_panel_.empty()) {
            panel = ext_visuals_->hud(std::string(), true);
        }
        if (panel) {
            // A pack supplies the original 64x84 panel.  Keep the legacy
            // placement so existing HUD packs still line up.
            blit_external_picture(fb, 0, 0, *panel);
            draw_text(fb, 2, 2, label, "HEALTH");
            if (hp > 0) {
                for (int i = 0; i < hp - 1; ++i) {
                    draw_health_pip(fb, 0x2A, i * 3 + 0x2A, 2);
                }
                draw_health_pip(fb, 0x2B, (hp - 1) * 3 + 0x28, 2);
            }
            char buf[16];
            int len = 0;
            uint32_t s = score();
            do {
                buf[len++] = static_cast<char>('0' + (s % 10));
                s /= 10;
            } while (s != 0);
            draw_text(fb, 0x21, 10, label, "SCORE");
            int sx = 0x40 - (len * 6 + 1);
            for (int i = 0; i < len; ++i) {
                char ch[2] = {buf[len - 1 - i], 0};
                draw_text(fb, sx + i * 6, 0x10, label, ch);
            }
            draw_text(fb, 1, 10, label, "LEVEL");
            int level = level_id();
            if (level != 0x7F) {
                std::snprintf(buf, sizeof(buf), "%d", level);
                draw_text(fb, 1, 0x10, label, buf);
            }
            const int n = header_[4] | (header_[5] << 8);
            for (int i = 0; i < n && i < 15; ++i) {
                const int id = header_[6 + i * 2] | (header_[7 + i * 2] << 8);
                if (id < 0 || id >= 16) {
                    continue;
                }
                const int frame = profile_->item_icons[id];
                if (!frame) {
                    continue;
                }
                draw_shape(fb, icon_shape(frame), (i / 3) * 0x0E + 1,
                           (i % 3) * 0x0E + 0x1A, true);
            }
            return;
        }
    }

    draw_classic_backdrop(fb, game_.title);

    // Status column: HEALTH on top, LEVEL/SCORE below it, then the inventory
    // panel and the INVENTORY caption at the bottom.  The coordinates follow
    // games/Classic.hudlayout (health bar 46,27 23x7; score right edge 70).
    classic_panel_box(fb, px, py, kClassicPanelW, 32, static_cast<uint8_t>(flash ? 4 : 12));
    draw_text(fb, px, py + 12, label, "HEALTH");
    const int barX = px + 38;   // 46
    const int barY = py + 11;   // 27
    constexpr int kBarW = 23;
    constexpr int kBarH = 7;
    fb.fill_rect(barX, barY, kBarW, kBarH, 0);
    fb.fill_rect(barX, barY, kBarW, 1, 8);
    fb.fill_rect(barX, barY + kBarH - 1, kBarW, 1, 8);
    fb.fill_rect(barX, barY, 1, kBarH, 8);
    fb.fill_rect(barX + kBarW - 1, barY, 1, kBarH, 8);
    if (hp > 0) {
        const int fillW = std::max(1, (kBarW - 2) * hp / 8);
        const uint8_t barColour =
            static_cast<uint8_t>(hud_health_ >= 0 ? hud_health_ : 4);
        fb.fill_rect(barX + 1, barY + 1, fillW, kBarH - 2, barColour);
    }

    // LEVEL / SCORE.
    classic_panel_box(fb, px, py + 32, kClassicPanelW, 37, panel);
    const int ry = py + 40;
    draw_text(fb, px, ry, label, "LEVEL");
    draw_text(fb, px + 34, ry, label, "SCORE");
    char buf[24];
    const int level = level_id();
    if (level == 0) {
        std::snprintf(buf, sizeof(buf), "MAP");
    } else if (level == 0x7F) {
        buf[0] = '\0';
    } else {
        std::snprintf(buf, sizeof(buf), "%d", level);
    }
    draw_text(fb, px, ry + 10, label, buf);
    std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(score()));
    const int slen = static_cast<int>(std::strlen(buf));
    draw_text(fb, px + 62 - slen * 6, ry + 10, label, buf);

    // INVENTORY panel at the bottom and its caption strip.
    classic_panel_box(fb, px, py + 75, kClassicPanelW, 71, panel);
    const int invY = py + 81;
    const int n = header_[4] | (header_[5] << 8);
    for (int i = 0; i < n && i < 15; ++i) {
        const int id = header_[6 + i * 2] | (header_[7 + i * 2] << 8);
        if (id < 0 || id >= 16) {
            continue;
        }
        const int frame = profile_->item_icons[id];
        if (!frame) {
            continue;
        }
        draw_shape(fb, icon_shape(frame), px + 1 + (i / 3) * 16,
                   invY + (i % 3) * 16, true);
    }

    // INVENTORY caption in its own bottom strip.
    const int cap_y = py + 146;
    classic_panel_box(fb, px, cap_y, kClassicPanelW, 14, panel);
    draw_text_font(fb, px + 1, cap_y + 7, 0, 2, 6, "INVENTORY");
    draw_text_font(fb, px, cap_y + 6, label, 2, 6, "INVENTORY");
}

// External `.hudlayout` presentation: the layout's entry-3 frame tiles plus
// live parts.  Reserved part names drive the live values; everything else is
// drawn as authored.
void Engine::draw_hud_layout(Framebuffer& fb, const HudLayout& layout) {
    int vx = classic_view_x();
    int vy = kClassicViewY;
    int vw = classic_view_w();
    int vh = classic_view_h();
    for (const HudLayoutPart& part : layout.parts) {
        if (part.kind == "rect" && part.name == "view") {
            vx = part.x;
            vy = part.y;
            vw = part.w;
            vh = part.h;
            break;
        }
    }
    // Black presentation area outside the playfield (the tool's preview).
    if (vy > 0) {
        fb.fill_rect(0, 0, Framebuffer::W, vy, 0);
    }
    if (vy + vh < Framebuffer::H) {
        fb.fill_rect(0, vy + vh, Framebuffer::W,
                     Framebuffer::H - (vy + vh), 0);
    }
    if (vx > 0) {
        fb.fill_rect(0, vy, vx, vh, 0);
    }
    if (vx + vw < Framebuffer::W) {
        fb.fill_rect(vx + vw, vy, Framebuffer::W - (vx + vw), vh, 0);
    }

    for (const HudLayoutTile& tile : layout.tiles) {
        draw_shape(fb, (tile.entry << 8) | tile.frame, tile.x, tile.y, true);
    }

    const int hp = std::max(0, std::min(8, health()));
    auto draw_value = [&](const HudLayoutPart& part, const std::string& text,
                          bool right) {
        if (text.empty()) {
            return;
        }
        int x = part.x;
        if (right) {
            x = part.x + part.w - static_cast<int>(text.size()) * 6;
        }
        draw_text(fb, x, part.y,
                  static_cast<uint8_t>(part.colour & 0xFF), text.c_str());
    };

    bool has_title = false;
    for (const HudLayoutPart& part : layout.parts) {
        if (part.name == "title") {
            has_title = true;
        }
        if (part.kind == "box") {
            classic_panel_box(fb, part.x, part.y, part.w, part.h,
                              static_cast<uint8_t>(hud_flash_ticks_ > 0
                                                       ? 4
                                                       : (part.colour & 0xFF)));
            continue;
        }
        if (part.kind == "rect") {
            if (part.name == "health-bar") {
                const int w = std::max(1, part.w);
                const int h = std::max(1, part.h);
                fb.fill_rect(part.x, part.y, w, h, 0);
                fb.fill_rect(part.x, part.y, w, 1, 8);
                fb.fill_rect(part.x, part.y + h - 1, w, 1, 8);
                fb.fill_rect(part.x, part.y, 1, h, 8);
                fb.fill_rect(part.x + w - 1, part.y, 1, h, 8);
                if (hp > 0 && w > 2 && h > 2) {
                    const uint8_t colour = static_cast<uint8_t>(
                        hud_health_ >= 0 ? hud_health_ : part.colour);
                    fb.fill_rect(part.x + 1, part.y + 1,
                                 std::max(1, (w - 2) * hp / 8), h - 2,
                                 colour);
                }
            } else if (part.name == "hint-strip") {
                fb.fill_rect(part.x, part.y, part.w, part.h, 0);
            }
            continue;
        }
        if (part.kind == "pips") {
            if (hp > 0) {
                for (int i = 0; i < hp - 1; ++i) {
                    draw_health_pip(fb, 0x2A, part.x + i * 3, part.y);
                }
                draw_health_pip(fb, 0x2B, part.x + (hp - 1) * 3 - 2,
                                part.y);
            }
            continue;
        }
        if (part.kind == "grid") {
            const int n = header_[4] | (header_[5] << 8);
            const int rows = std::max(1, part.rows);
            for (int i = 0; i < n && i < 15; ++i) {
                const int id = header_[6 + i * 2] |
                               (header_[7 + i * 2] << 8);
                if (id < 0 || id >= 16) {
                    continue;
                }
                const int frame = profile_->item_icons[id];
                if (!frame) {
                    continue;
                }
                draw_shape(fb, icon_shape(frame),
                           part.x + (i / rows) * part.cell_w,
                           part.y + (i % rows) * part.cell_h, true);
            }
            continue;
        }
        if (part.kind != "text") {
            continue;
        }
        std::string role = part.role;
        if (role.empty()) {
            if (part.name.find("level-value") != std::string::npos) {
                role = "level";
            } else if (part.name.find("score-value") != std::string::npos) {
                role = "score";
            } else if (part.name == "title") {
                role = "title";
            }
        }
        if (role == "level") {
            const int level = level_id();
            std::string text;
            if (level == 0) {
                text = "MAP";
            } else if (level != 0x7F) {
                text = std::to_string(level);
            }
            draw_value(part, text, false);
        } else if (role == "score") {
            draw_value(part,
                       std::to_string(static_cast<unsigned>(score())), true);
        } else if (role == "health") {
            draw_value(part, std::to_string(hp), false);
        } else if (role == "title") {
            draw_value(part, game_.title, false);
        } else if (!part.text.empty()) {
            draw_value(part, part.text, false);
        }
    }

    if (!has_title) {
        // Keep the classic title in the strip above the viewport.
        const std::string& title = game_.title;
        int adv = 8;
        int bank = 1;
        if (static_cast<int>(title.size()) * adv > vw - 10) {
            adv = 6;
            bank = 2;
        }
        const int tw = static_cast<int>(title.size()) * adv;
        const int tx = vx + (vw - tw) / 2;
        const int clean_x = std::max(vx + 2, tx);
        const int ty = std::max(0, (vy - 8) / 2);
        if (adv == 8) {
            draw_text_font(fb, clean_x, ty,
                           static_cast<uint8_t>(hud_text_), bank, adv,
                           title.c_str());
        } else {
            draw_text_font(fb, clean_x + 1, ty + 1, 0, bank, adv,
                           title.c_str());
            draw_text_font(fb, clean_x, ty,
                           static_cast<uint8_t>(hud_text_), bank, adv,
                           title.c_str());
        }
    }
}

// MODERN/MINIMAL HUD (the default): one horizontal strip across the top.
//   LEVEL n   <item icon><count> ...   HEALTH <pips>   SCORE n
void Engine::render_hud_modern(Framebuffer& fb) {
    if (hud_hidden_) {
        return;
    }
    if (hud_font_scale_ != 100) {
        render_hud_modern_scaled(fb, hud_font_scale_);
        return;
    }
    const uint8_t kLabel = static_cast<uint8_t>(hud_text_);
    constexpr int kBarH = 12;

    bool external_panel = false;
    if (ext_visuals_) {
        const ExternalPicture* panel = ext_visuals_->hud(hud_panel_, false);
        if (!panel && !hud_panel_.empty()) {
            panel = ext_visuals_->hud(std::string(), false);
        }
        if (panel) {
            blit_external_picture(fb, 0, 0, *panel);
            external_panel = true;
        } else {
            fb.fill_rect(0, 0, Framebuffer::W, kBarH,
                         static_cast<uint8_t>(hud_bg_colour()));
        }
    } else {
        fb.fill_rect(0, 0, Framebuffer::W, kBarH,
                     static_cast<uint8_t>(hud_bg_colour()));
    }
    if (hud_flash_ticks_ > 0) {
        fb.fill_rect(0, 0, Framebuffer::W, kBarH, 4);
    }

    // The SUIT background is the only solid-colour modern bar, so give it a
    // drop shadow: a hard dark edge plus a 50% checker row that lets the board
    // show through.  Pack-supplied HUD panels keep their own art untouched.
    if (hud_bg_ == -2 && !external_panel) {
        fb.fill_rect(0, kBarH, Framebuffer::W, 1, 0);
        for (int x = 1; x < Framebuffer::W; x += 2) {
            fb.put(x, kBarH + 1, 0);
        }
    }

    char buf[32];

    // Level number is the first field (blank at 0x7F, like the original).
    int level = level_id();
    if (level == 0x7F) {
        std::snprintf(buf, sizeof(buf), "LEVEL");
    } else {
        std::snprintf(buf, sizeof(buf), "LEVEL %d", level);
    }
    draw_text(fb, 2, 3, kLabel, buf);
    int x = 2 + 6 * static_cast<int>(std::strlen(buf)) + 10;

    // Inventory: one icon per distinct item id, then the picked-up count.
    for (int id = 0; id < 16; ++id) {
        int count = inv_count(id);
        if (count <= 0) {
            continue;
        }
        int frame = profile_->item_icons[id];
        if (!frame) {
            continue;
        }
        draw_shape(fb, icon_shape(frame), x, 0, true);
        std::snprintf(buf, sizeof(buf), "%d", count);
        draw_text(fb, x + 13, 3, kLabel, buf);
        x += 13 + 6 * static_cast<int>(std::strlen(buf)) + 9;
    }

    // Health pips live in a fixed slot so taking damage or gaining health does
    // not move the bar.  The score is right-aligned at the very end.
    constexpr int kHpX = 203;  // left edge of the 8-pip slot
    int hp = std::max(0, std::min(8, health()));
    if (x <= kHpX - 36) {
        draw_text(fb, kHpX - 40, 3, kLabel, "HEALTH");
    }
    if (hp > 0) {
        for (int i = 0; i < hp - 1; ++i) {
            draw_health_pip(fb, 0x2A, kHpX + 2 + i * 3, 3);
        }
        draw_health_pip(fb, 0x2B, kHpX, 3);
    }

    std::snprintf(buf, sizeof(buf), "SCORE %u",
                  static_cast<unsigned>(score()));
    int score_w = 6 * static_cast<int>(std::strlen(buf));
    draw_text(fb, Framebuffer::W - 2 - score_w, 3, kLabel, buf);
}

// Scaled modern bar: same fields as above, measured with the scaled advance so
// the bar grows with the font.  The HEALTH word is dropped when the scaled
// layout leaves no room for it; the pips still carry the value.
void Engine::render_hud_modern_scaled(Framebuffer& fb, int pct) {
    const uint8_t label = static_cast<uint8_t>(hud_text_);
    const int adv = text_advance_pct(6, pct);
    const int glyph_h = std::max(8, (8 * pct + 99) / 100);
    const int pad = std::max(2, (2 * pct + 50) / 100);
    const int bar_h = std::max(12, glyph_h + 2 * pad);
    const int ty = (bar_h - glyph_h) / 2;
    // Gaps scale with the text so the packing stays proportional.
    const int gap = std::max(2, (2 * pct + 50) / 100);

    bool external_panel = false;
    if (ext_visuals_) {
        const ExternalPicture* panel = ext_visuals_->hud(hud_panel_, false);
        if (!panel && !hud_panel_.empty()) {
            panel = ext_visuals_->hud(std::string(), false);
        }
        if (panel) {
            blit_external_picture(fb, 0, 0, *panel);
            external_panel = true;
        }
    }
    if (!external_panel) {
        fb.fill_rect(0, 0, Framebuffer::W, bar_h,
                     static_cast<uint8_t>(hud_bg_colour()));
    }
    if (hud_flash_ticks_ > 0) {
        fb.fill_rect(0, 0, Framebuffer::W, bar_h, 4);
    }
    if (hud_bg_ == -2 && !external_panel) {
        fb.fill_rect(0, bar_h, Framebuffer::W, 1, 0);
        for (int x = 1; x < Framebuffer::W; x += 2) {
            fb.put(x, bar_h + 1, 0);
        }
    }

    char buf[32];
    const int level = level_id();
    if (level == 0x7F) {
        std::snprintf(buf, sizeof(buf), "LEVEL");
    } else {
        std::snprintf(buf, sizeof(buf), "LEVEL %d", level);
    }
    draw_text_pct(fb, pad, ty, label, buf, pct);
    int x = pad + adv * static_cast<int>(std::strlen(buf)) + 5 * gap;

    const int icon_y = std::max(0, (bar_h - 16) / 2);
    for (int id = 0; id < 16; ++id) {
        const int count = inv_count(id);
        if (count <= 0) {
            continue;
        }
        const int frame = profile_->item_icons[id];
        if (!frame) {
            continue;
        }
        draw_shape(fb, icon_shape(frame), x, icon_y, true);
        std::snprintf(buf, sizeof(buf), "%d", count);
        draw_text_pct(fb, x + (13 * pct + 50) / 100, ty, label, buf, pct);
        x += (13 * pct + 50) / 100 + adv * static_cast<int>(std::strlen(buf)) +
             4 * gap;
    }

    std::snprintf(buf, sizeof(buf), "SCORE %u",
                  static_cast<unsigned>(score()));
    const int score_w = adv * static_cast<int>(std::strlen(buf));
    draw_text_pct(fb, Framebuffer::W - pad - score_w, ty, label, buf, pct);

    const int hp = std::max(0, std::min(8, health()));
    constexpr int kPipBlockW = 26;
    const int hp_x =
        Framebuffer::W - pad - score_w - 4 * gap - kPipBlockW;
    const int pip_y = std::max(0, (bar_h - 7) / 2);
    if (hp > 0) {
        for (int i = 0; i < hp - 1; ++i) {
            draw_health_pip(fb, 0x2A, hp_x + 2 + i * 3, pip_y);
        }
        draw_health_pip(fb, 0x2B, hp_x, pip_y);
    }
    const int health_w = adv * 6;
    if (hp_x - health_w - gap >= x) {
        draw_text_pct(fb, hp_x - health_w - gap, ty, label, "HEALTH", pct);
    }
}

// Enhancement: one pixel per 16x16 tile, lower-right corner.  Solid cells are
// light grey, open cells dark blue, water cyan, lava/spikes red; checkpoints
// green and the player bright white.  Drawn in both HUD styles, beneath the
// bottom message line.
void Engine::draw_minimap(Framebuffer& fb) {
    constexpr int kMapW = Board::kCols;   // 128
    constexpr int kMapH = Board::kRows;   // 64
    const int x0 = Framebuffer::W - kMapW - 4;
    const int y0 = Framebuffer::H - kMapH - 4;
    fb.fill_rect(x0 - 2, y0 - 2, kMapW + 4, kMapH + 4, 0);
    fb.fill_rect(x0 - 1, y0 - 1, kMapW + 2, kMapH + 2, 8);
    for (int c = 0; c < Board::kCols; ++c) {
        for (int r = 0; r < Board::kRows; ++r) {
            const uint16_t id = map_[c * Board::kRows + r] & 0x3FFF;
            uint8_t col = (tiles_.at(id).flags & 1) ? 1 : 7;
            if (id >= 0x186 && id <= 0x18B) {
                col = 12;  // lava
            } else if (id >= 0x190 && id <= 0x1A5) {
                col = 9;   // water
            } else if (id == 0xA6 || id == 0x141 || id == 0x142 ||
                       id == 0x155 || id == 0x156) {
                col = 13;  // spikes / thorns / stalactites
            }
            fb.put(x0 + c, y0 + r, col);
        }
    }
    for (const BoardObject& o : objects_) {
        if (o.kind == 12) {
            fb.fill_rect(x0 + (o.x >> 4) - 1, y0 + (o.y >> 4) - 1, 3, 3, 10);
        }
    }
    if (has_player_) {
        const BoardObject& p = objects_[0];
        fb.fill_rect(x0 + (p.x >> 4) - 1, y0 + (p.y >> 4) - 1, 3, 3, 15);
    }
}

int Engine::hud_bg_colour() {
    if (hud_bg_ == -2) {
        return suit_colour();
    }
    if (hud_bg_ == -3) {
        return suit_vibrant_colour();
    }
    if (hud_bg_ < 0) {
        return 0;  // black
    }
    return hud_bg_ & 0xFF;
}

void Engine::set_external_palette(const uint8_t rgb[768]) {
    std::memcpy(ext_palette_, rgb, 768);
}

bool Engine::apply_external(const ExternalAssets& assets, const uint8_t rgb[768]) {
    set_external_palette(rgb);
    if (!assets.mounted()) {
        ext_visuals_.reset();
        return false;
    }
    auto visuals = std::make_shared<ExternalVisuals>();
    visuals->build(assets, shapes_, tiles_, *profile_, ext_palette_,
                   Framebuffer::W, Framebuffer::H);
    if (visuals->empty() && visuals->themes().empty()) {
        ext_visuals_.reset();
        return false;
    }
    ext_visuals_ = std::move(visuals);
    return true;
}

// The front end frames its menu with the theme board's own tiles: the most
// common blocking tile becomes the frame and the most common walkable tile the
// panel background.  Counting the loaded map keeps it data-driven (no per-game
// tile ids), and a board with no tiles falls back to the plain panel.
int Engine::theme_tile(bool solid) const {
    int counts[TileDefs::kCount] = {};
    for (uint16_t cell : board_.map) {
        const int id = cell & 0x3FFF;
        if (id < TileDefs::kCount) {
            ++counts[id];
        }
    }
    // A manifest can name the frame tile explicitly (Jill 3 uses the red brick
    // instead of the grey castle block that dominates its intro board).  The
    // name is matched case-insensitively against the .dma table.
    if (solid && !game_.menu_block.empty()) {
        for (int id = 0; id < TileDefs::kCount; ++id) {
            const std::string& n = tiles_.at(id).name;
            if (n.size() != game_.menu_block.size()) {
                continue;
            }
            bool same = true;
            for (size_t k = 0; k < n.size(); ++k) {
                char a = n[k];
                char b = game_.menu_block[k];
                if (a >= 'a' && a <= 'z') a = static_cast<char>(a - 'a' + 'A');
                if (b >= 'a' && b <= 'z') b = static_cast<char>(b - 'a' + 'A');
                if (a != b) {
                    same = false;
                    break;
                }
            }
            if (same && counts[id] > 0) {
                return id;
            }
        }
    }
    // Tile class is `flags & 7` (docs/jill1-player-physics.md #5): 6 = solid,
    // 7 = open/walkable.  Tile 0 is the board filler, so prefer a real tile.
    for (int pass = 0; pass < 2; ++pass) {
        int best = -1;
        int best_count = 0;
        for (int id = 0; id < TileDefs::kCount; ++id) {
            if (counts[id] == 0 || (pass == 0 && id == 0)) {
                continue;
            }
            const bool is_solid = (tiles_.at(id).flags & 0x0007) == 0x0006;
            if (is_solid != solid) {
                continue;
            }
            if (counts[id] > best_count) {
                best_count = counts[id];
                best = id;
            }
        }
        if (best >= 0) {
            return best;
        }
    }
    return solid ? theme_tile(false) : -1;
}

bool Engine::tile_pixels(int tile_id, std::vector<uint8_t>& px, int& w,
                         int& h) {
    if (tile_id < 0) {
        return false;
    }
    const int shape = tiles_.at(tile_id).shape;
    const ShapeFrame* f = shape_frame((shape >> 8) & 0x3F, shape & 0xFF);
    if (!f || f->w <= 0 || f->h <= 0) {
        return false;
    }
    w = f->w;
    h = f->h;
    px = f->px;
    return true;
}

// The player art (tileset 0x08, idle frame 0x10) uses three shades for Jill's
// leotard.  The torso box rows 11..18 / cols 4..11 is dominated by the darkest
// of them; the palette indices differ per episode (Jill 1 green, Jill 2 red,
// Jill 3 blue), so derive it from the loaded shape bank instead of hardcoding.
// Jill Select.  The player art is the same 4-bpp sheet in every episode; only
// the embedded 16-entry colour table differs (Jill 1 green, Jill 2 red,
// Jill 3 blue, Onesimus grey).  We read another episode's table and remap the
// current palette indices at draw time, so no second shape bank is needed.
bool Engine::set_player_look(int look, const std::string& shape_path) {
    if (look < 0) {
        set_player_look_external(true);
        return true;
    }
    player_look_external_ = false;
    player_look_ = look;
    player_raw_xlate_ = player_base_xlate_;
    if (player_look_ > 0 && shape_path.empty()) {
        player_look_ = 0;
    }
    if (player_look_ > 0) {
        uint8_t table[16];
        if (!read_entry_xlate(shape_path, 8, table)) {
            player_look_ = 0;
            return false;
        }
        for (int i = 0; i < 16; ++i) {
            player_raw_xlate_[static_cast<size_t>(i)] = table[i];
        }
    }
    build_player_remap();
    return true;
}

void Engine::set_player_look_external(bool on) {
    player_look_external_ = on;
    if (!on) {
        return;
    }
    // The pack's sheet supplies its own colours, so keep the game's base
    // translation table and rely on the external frames being drawn as-is.
    player_look_ = -1;
    player_raw_xlate_ = player_base_xlate_;
    build_player_remap();
}

void Engine::set_player_suit(int suit) {
    player_suit_ = suit < 0 ? 0 : (suit > 8 ? 8 : suit);
    build_player_remap();
}

void Engine::build_player_remap() {
    static const uint8_t kSuit[9][3] = {
        {0, 0, 0},        // 0: keep the selected look's own colours
        {28, 2, 10},      // 1: green (Jill 1)
        {58, 60, 61},     // 2: red (Jill 2)
        {176, 216, 228},  // 3: blue (Jill 3)
        {30, 55, 14},     // 4: yellow
        {24, 39, 45},     // 5: orange
        {3, 11, 15},      // 6: cyan
        {57, 180, 221},   // 7: purple
        {17, 22, 23}      // 8: silver
    };
    player_look_xlate_ = player_raw_xlate_;
    if (player_suit_ > 0 && player_suit_ <= 8) {
        const uint8_t* s = kSuit[player_suit_];
        player_look_xlate_[1] = s[0];   // dark leotard shade
        player_look_xlate_[2] = s[1];   // main leotard colour
        player_look_xlate_[10] = s[2];  // highlight shade
    }
    for (int i = 0; i < 256; ++i) {
        player_remap_[i] = static_cast<uint8_t>(i);
    }
    bool active = false;
    for (int slot = 0; slot < 16; ++slot) {
        const int src = player_base_xlate_[static_cast<size_t>(slot)];
        const int dst = player_look_xlate_[static_cast<size_t>(slot)];
        if (src != dst) {
            player_remap_[src] = static_cast<uint8_t>(dst);
            active = true;
        }
    }
    player_remap_active_ = active;
    suit_colour_ = -1;
    suit_vibrant_ = -1;
}

int Engine::suit_colour() {
    auto out = [this](int c) {
        return player_remap_active_ ? player_remap_[c & 0xFF] : c;
    };
    if (suit_colour_ >= 0) {
        return out(suit_colour_);
    }
    if (game_.suit_index >= 0) {
        suit_colour_ = game_.suit_index & 0xFF;
        return out(suit_colour_);
    }
    suit_colour_ = 8;
    const ShapeFrame* f = shapes_.frame(0x08, 0x10);
    if (!f) {
        return out(suit_colour_);
    }
    int counts[256] = {};
    for (int y = 11; y <= 18; ++y) {
        for (int x = 4; x <= 11; ++x) {
            if (x < f->w && y < f->h) {
                ++counts[f->px[static_cast<size_t>(y) * f->w + x]];
            }
        }
    }
    counts[0] = 0;
    int best = 0;
    for (int i = 1; i < 256; ++i) {
        if (counts[i] > best) {
            best = counts[i];
            suit_colour_ = i;
        }
    }
    return out(suit_colour_);
}

// The vibrant HUD background is the brightest leotard shade in the same hue
// family as the base suit colour (Jill 1's muted green becomes the bright
// green highlight, Jill 2's dark red the bright red, etc.).  Skin/face tones
// share the torso box but are rejected by hue distance.
int Engine::suit_vibrant_colour() {
    if (suit_vibrant_ >= 0) {
        return suit_vibrant_;
    }
    const int base = suit_colour();
    suit_vibrant_ = base;
    const ShapeFrame* f = shapes_.frame(0x08, 0x10);
    if (!f) {
        return suit_vibrant_;
    }
    int counts[256] = {};
    for (int y = 11; y <= 18; ++y) {
        for (int x = 4; x <= 11; ++x) {
            if (x < f->w && y < f->h) {
                ++counts[f->px[static_cast<size_t>(y) * f->w + x]];
            }
        }
    }
    counts[0] = 0;

    auto rgb = [](int i, int c) {
        return static_cast<int>(kDefaultPalette[i * 3 + c]);
    };
    auto lum = [&](int i) { return rgb(i, 0) + rgb(i, 1) + rgb(i, 2); };
    auto hue = [&](int i, int c) {
        const int sum = lum(i);
        return sum > 0 ? rgb(i, c) * 100 / sum : 0;
    };
    auto hue_dist = [&](int a, int b) {
        return std::abs(hue(a, 0) - hue(b, 0)) +
               std::abs(hue(a, 1) - hue(b, 1)) +
               std::abs(hue(a, 2) - hue(b, 2));
    };

    const int base_lum = lum(base);
    int best_score = -10000;
    for (int i = 1; i < 256; ++i) {
        if (i == base || counts[i] == 0) {
            continue;
        }
        const int l = lum(i);
        if (l <= base_lum) {
            continue;
        }
        const int dist = hue_dist(i, base);
        if (dist > 40) {
            continue;
        }
        const int score = l * 4 - dist;
        if (score > best_score) {
            best_score = score;
            suit_vibrant_ = i;
        }
    }
    return suit_vibrant_;
}

void Engine::draw_shape_text(Framebuffer& fb, int shape, int x, int y,
                             uint8_t colour) {
    // Bit 0x4000 is not a mirror flag: it is part of the tileset byte
    // (tilesets 0x40..0x7F map onto shape entries 0x00..0x3F).  The original
    // blitter also draws every shape unmirrored - left/right facing uses
    // separate frames - so the entry alone selects the art.
    int entry = (shape >> 8) & 0x3F;
    int index = shape & 0xFF;
    const ShapeFrame* f = shape_frame(entry, index);
    if (!f) {
        return;
    }
    for (int sy = 0; sy < f->h; ++sy) {
        for (int sx = 0; sx < f->w; ++sx) {
            uint8_t c = f->px[static_cast<size_t>(sy) * f->w + sx];
            if (c == 0 || c == 3) {
                continue;
            }
            fb.put(x + sx, y + sy, colour);
        }
    }
}

void Engine::draw_text_font(Framebuffer& fb, int x, int y, uint8_t colour,
                            int bank, int advance, const char* s) {
    for (int i = 0; s[i]; ++i) {
        draw_shape_text(fb, (bank << 8) | (static_cast<uint8_t>(s[i]) & 0x7F),
                        x + i * advance, y, colour);
    }
}

void Engine::draw_text(Framebuffer& fb, int x, int y, uint8_t colour,
                       const char* s) {
    draw_text_font(fb, x, y, colour, 2, 6, s);
}

void Engine::draw_text_8(Framebuffer& fb, int x, int y, uint8_t colour,
                         const char* s) {
    draw_text_font(fb, x, y, colour, 1, 8, s);
}

// Nearest-neighbour scaled glyph.  The cell size is rounded up so a glyph
// never disappears at small percentages; 100 maps one source pixel to one
// destination pixel.
void Engine::draw_shape_text_pct(Framebuffer& fb, int shape, int x, int y,
                                 uint8_t colour, int pct) {
    if (pct <= 0) {
        return;
    }
    const int entry = (shape >> 8) & 0x3F;
    const int index = shape & 0xFF;
    const ShapeFrame* f = shape_frame(entry, index);
    if (!f || f->w <= 0 || f->h <= 0) {
        return;
    }
    if (pct == 100) {
        for (int sy = 0; sy < f->h; ++sy) {
            for (int sx = 0; sx < f->w; ++sx) {
                const uint8_t c = f->px[static_cast<size_t>(sy) * f->w + sx];
                if (c == 0 || c == 3) {
                    continue;
                }
                fb.put(x + sx, y + sy, colour);
            }
        }
        return;
    }
    const int dw = std::max(1, (f->w * pct + 99) / 100);
    const int dh = std::max(1, (f->h * pct + 99) / 100);
    for (int dy = 0; dy < dh; ++dy) {
        const int sy = std::min(f->h - 1, dy * f->h / dh);
        for (int dx = 0; dx < dw; ++dx) {
            const int sx = std::min(f->w - 1, dx * f->w / dw);
            const uint8_t c = f->px[static_cast<size_t>(sy) * f->w + sx];
            if (c == 0 || c == 3) {
                continue;
            }
            fb.put(x + dx, y + dy, colour);
        }
    }
}

void Engine::draw_text_pct_font(Framebuffer& fb, int x, int y, uint8_t colour,
                                int bank, int advance, const char* s, int pct) {
    const int adv = text_advance_pct(advance, pct);
    for (int i = 0; s[i]; ++i) {
        draw_shape_text_pct(
            fb, (bank << 8) | (static_cast<uint8_t>(s[i]) & 0x7F),
            x + i * adv, y, colour, pct);
    }
}

void Engine::draw_text_pct(Framebuffer& fb, int x, int y, uint8_t colour,
                           const char* s, int pct) {
    draw_text_pct_font(fb, x, y, colour, 2, 6, s, pct);
}

void Engine::draw_text_hud(Framebuffer& fb, int x, int y, uint8_t colour,
                           const char* s) {
    draw_text_pct(fb, x, y, colour, s, hud_font_scale_);
}

void Engine::put_bottom_msg(const std::string& text, int colour) {
    if (text.empty()) {
        return;
    }
    const uint8_t c =
        static_cast<uint8_t>((colour > 0 && colour < 16) ? colour : 7);
    // While the level-title caption is up, queue the message instead of
    // starting its 0x50-tick life behind the card; advance_dialog_timers
    // activates it when the caption expires.
    if (caption_ttl_ > 0) {
        pending_msg_text_ = text;
        pending_msg_colour_ = c;
        return;
    }
    pending_msg_text_.clear();
    msg_text_ = text;
    msg_colour_ = c;
    // Original timing: shown in full for 0x50 ticks (DGROUP:0xB6B4 = 0x50).
    msg_ttl_ = 0x50;
    msg_shown_ = msg_text_.size();
}

void Engine::draw_frame(Framebuffer& fb, int x, int y, int w, int h) {
    fb.fill_rect(x, y, w, h, 8);
    fb.fill_rect(x + 1, y + 1, w - 2, h - 2, 0);
}

void Engine::draw_bottom_msg(Framebuffer& fb) {
    if (msg_text_.empty() || msg_ttl_ <= 0) {
        return;
    }
    size_t len = std::min(msg_shown_, msg_text_.size());
    if (len == 0) {
        return;
    }
    const std::string shown = msg_text_.substr(0, len);
    if (hud_classic_) {
        // Classic HUD: the bottom hint line lives in the plain strip below the
        // frame (draw_classic_backdrop clears it to black).
        const int max_chars = Framebuffer::W / 6;
        const std::string line =
            shown.substr(0, static_cast<size_t>(max_chars));
        const int w = static_cast<int>(line.size()) * 6;
        const int x = (Framebuffer::W - w) / 2;
        draw_text(fb, x, classic_frame_h() + 1, msg_colour_, line.c_str());
        return;
    }
    int w = static_cast<int>(shown.size()) * 6;
    int x = (Framebuffer::W - w) / 2;
    int y = Framebuffer::H - 14;
    // Plain line (the original look) with a 1 px shadow so the text stays
    // readable over bright tiles.
    draw_text(fb, x + 1, y + 1, 0, shown.c_str());
    draw_text(fb, x, y, msg_colour_, shown.c_str());
}

// Level-title dialog box.  Text lines come from the 36-entry title table and
// are revealed at the dialog speed, so FASTER DIALOG BOXES also speeds this up.
void Engine::draw_portrait(Framebuffer& fb, int x, int y) {
    // A pack's portrait.<ext> is a hand-authored replacement and wins.
    const ExternalPicture* ext_portrait =
        ext_visuals_ ? ext_visuals_->portrait() : nullptr;
    if (ext_portrait) {
        // Older reference packs exported a 64x84 portrait; clip it to the
        // original 64x70 card so it cannot spill over the window border.
        const int w = std::min(ext_portrait->w, 64);
        const int h = std::min(ext_portrait->h, 70);
        for (int sy = 0; sy < h; ++sy) {
            for (int sx = 0; sx < w; ++sx) {
                const size_t i = static_cast<size_t>(sy) * ext_portrait->w + sx;
                if (i < ext_portrait->mask.size() && ext_portrait->mask[i]) {
                    fb.put(x + sx, y + sy, ext_portrait->px[i]);
                }
            }
        }
        return;
    }
    // The original title/menu portrait is shape entry 24: sixteen 16x16 (the
    // bottom row is 16x22/16x20) tiles arranged as a 4-wide grid.  Jill 1/2/3
    // all ship it; Onesimus has no equivalent.
    bool drew = false;
    for (int i = 0; i < 16; ++i) {
        const ShapeFrame* f = shape_frame(24, i);
        if (!f || f->w <= 0 || f->h <= 0) {
            continue;
        }
        drew = true;
        const int ox = x + (i % 4) * 16;
        const int oy = y + (i / 4) * 16;
        for (int sy = 0; sy < f->h; ++sy) {
            for (int sx = 0; sx < f->w; ++sx) {
                fb.put(ox + sx, oy + sy,
                       f->px[static_cast<size_t>(sy) * f->w + sx]);
            }
        }
    }
    if (drew) {
        return;
    }
    // Fallback for a game without entry 24: the player's idle sprite, 2x.
    draw_frame(fb, x, y, 64, 70);
    const ShapeFrame* pf = shape_frame(8, 0x10);
    if (pf) {
        const int ox = x + (64 - pf->w * 2) / 2;
        const int oy = y + (70 - pf->h * 2) / 2;
        for (int sy = 0; sy < pf->h; ++sy) {
            for (int sx = 0; sx < pf->w; ++sx) {
                const uint8_t c = pf->px[static_cast<size_t>(sy) * pf->w + sx];
                if (c == 0) {
                    continue;
                }
                fb.fill_rect(ox + sx * 2, oy + sy * 2, 2, 2, c);
            }
        }
    }
}

void Engine::draw_caption(Framebuffer& fb) {
    if (caption_.empty() || caption_ttl_ <= 0) {
        return;
    }
    std::vector<std::string> lines;
    std::string cur;
    for (char c : caption_) {
        if (c == '\n') {
            if (!cur.empty()) {
                lines.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) {
        lines.push_back(cur);
    }
    if (lines.empty()) {
        return;
    }
    draw_caption_classic(fb, lines);
}

// Original level-title card: a shape-7 window with the 64x70 Jill portrait on
// the left and a blue text plate on the right (the "JILL BOUNDS THROUGH THE
// BOULDERS" box).
void Engine::draw_caption_classic(Framebuffer& fb,
                                  const std::vector<std::string>& lines) {
    constexpr int kBoxW = 200;
    constexpr int kBoxH = 88;
    const int centre =
        hud_classic_ ? view_x() + view_w() / 2 : Framebuffer::W / 2;
    int bx = centre - kBoxW / 2;
    bx = std::max(0, std::min(bx, Framebuffer::W - kBoxW));
    const int by = (Framebuffer::H - kBoxH) / 2;

    draw_menu_window(fb, bx, by, kBoxW, kBoxH);

    const int panel_x = hud_portrait_ ? bx + 80 : bx + 10;
    const int panel_y = by + 9;
    const int panel_w = hud_portrait_ ? kBoxW - 88 : kBoxW - 20;
    const int panel_h = 70;
    if (hud_portrait_) {
        draw_portrait(fb, bx + 8, by + 9);
    }
    fb.fill_rect(panel_x, panel_y, panel_w, panel_h, 0);
    fb.fill_rect(panel_x + 1, panel_y + 1, panel_w - 2, panel_h - 2, 1);

    const int line_h = 9;
    int ty = panel_y + (panel_h - static_cast<int>(lines.size()) * line_h) / 2;
    size_t budget = caption_shown_;
    for (const std::string& line : lines) {
        const size_t n = std::min(budget, line.size());
        if (n > 0) {
            const std::string part = line.substr(0, n);
            const int tx =
                panel_x + (panel_w - static_cast<int>(part.size()) * 6) / 2;
            draw_text(fb, tx + 1, ty + 1, 4, part.c_str());
            draw_text(fb, tx, ty, 15, part.c_str());
            budget -= n;
        }
        ty += line_h;
    }
}

// Classic titled card (the original "Reminder" window).
void Engine::show_message_box(const std::string& title, const std::string& text,
                              int ticks) {
    box_title_ = title;
    box_text_ = text;
    box_ttl_ = ticks > 0 ? ticks : 0x78;
    box_hold_ = 8;
}

void Engine::close_message_box() {
    box_ttl_ = 0;
    box_hold_ = 0;
}

void Engine::draw_message_box(Framebuffer& fb) {
    if (box_ttl_ <= 0 || box_text_.empty()) {
        return;
    }
    if (caption_ttl_ > 0) {
        return;  // let the level-title card finish first
    }
    std::vector<std::string> lines;
    std::string cur;
    auto flush = [&]() {
        while (!cur.empty() && cur.front() == ' ') {
            cur.erase(cur.begin());
        }
        lines.push_back(cur);
        cur.clear();
    };
    // Word wrap at 24 characters (6 px font), matching the original card.
    for (size_t i = 0; i < box_text_.size(); ++i) {
        const char c = box_text_[i];
        if (c == '\n') {
            flush();
            continue;
        }
        cur.push_back(c);
        if (cur.size() >= 24) {
            size_t sp = cur.find_last_of(' ');
            if (sp != std::string::npos) {
                const std::string rest = cur.substr(sp + 1);
                cur.resize(sp);
                flush();
                cur = rest;
            } else {
                flush();
            }
        }
    }
    if (!cur.empty()) {
        flush();
    }
    if (lines.empty()) {
        return;
    }

    constexpr int kBoxW = 200;
    const int line_h = 9;
    const int content_h = static_cast<int>(lines.size()) * line_h;
    const int kBoxH = std::max(96, content_h + 52);
    const int centre =
        hud_classic_ ? view_x() + view_w() / 2 : Framebuffer::W / 2;
    int bx = centre - kBoxW / 2;
    bx = std::max(0, std::min(bx, Framebuffer::W - kBoxW));
    const int by = (Framebuffer::H - kBoxH) / 2;

    draw_menu_window(fb, bx, by, kBoxW, kBoxH);

    if (!box_title_.empty()) {
        const int tw = static_cast<int>(box_title_.size()) * 8;
        const int tx = bx + (kBoxW - tw) / 2;
        draw_text_8(fb, tx + 1, by + 9, 1, box_title_.c_str());
        draw_text_8(fb, tx, by + 8, 13, box_title_.c_str());
    }

    const int panel_x = bx + 10;
    const int panel_y = by + 22;
    const int panel_w = kBoxW - 20;
    const int panel_h = kBoxH - 32;
    fb.fill_rect(panel_x, panel_y, panel_w, panel_h, 0);
    fb.fill_rect(panel_x + 1, panel_y + 1, panel_w - 2, panel_h - 2, 1);

    int ty = panel_y + (panel_h - content_h) / 2;
    for (const std::string& line : lines) {
        const int tx =
            panel_x + (panel_w - static_cast<int>(line.size()) * 6) / 2;
        draw_text(fb, tx + 1, ty + 1, 4, line.c_str());
        draw_text(fb, tx, ty, 15, line.c_str());
        ty += line_h;
    }
}


void Engine::draw_text_page(Framebuffer& fb) {
    if (!page_open_) {
        return;
    }
    const TextPage* page = pages_.page(page_number_);
    if (!page) {
        page_open_ = false;
        return;
    }
    const std::vector<TextPage::Line> body = page_body(*page);

    // Title (the page's first line); its colour digit follows the same 0-7
    // rule as the body but colour 1 is remapped so it stays readable.
    std::string title = page->lines.empty() ? std::string() : page->lines[0].text;
    const uint8_t title_colour =
        page->lines.empty() ? 7 : page_colour(page->lines[0].colour);

    const int visible = kPageVisibleLines;
    const int max_scroll = std::max(0, static_cast<int>(body.size()) - visible);
    page_scroll_ = std::max(0, std::min(page_scroll_, max_scroll));
    const int count = std::min(visible,
                               static_cast<int>(body.size()) - page_scroll_);

    int maxlen = static_cast<int>(title.size());
    for (int i = page_scroll_; i < page_scroll_ + count; ++i) {
        maxlen = std::max(
            maxlen, static_cast<int>(body[static_cast<size_t>(i)].text.size()));
    }
    maxlen = std::max(1, std::min(maxlen, 48));

    // Footer text shared by both styles.  The original text-page presentation
    // does not show a page number, so only the scroll position and close hint
    // are drawn.
    char info[48];
    std::string screen_label;
    if (max_scroll > 0) {
        const int boxes = (static_cast<int>(body.size()) + visible - 1) / visible;
        std::snprintf(info, sizeof(info), "SCREEN %d/%d",
                      page_scroll_ / visible + 1, boxes);
        screen_label = info;
    }

    auto draw_footer = [&](int x, int y, int w, uint8_t colour) {
        if (!screen_label.empty()) {
            const int sw = static_cast<int>(screen_label.size()) * 6;
            draw_text_font(fb, x + (w - sw) / 2, y, colour, 2, 6,
                           screen_label.c_str());
        }
        const char* close = "ESC/ENTER CLOSE";
        const int cw = static_cast<int>(std::strlen(close)) * 6;
        draw_text_font(fb, x + w - cw - 2, y, colour, 2, 6, close);
    };

    // A pack's `pages/page_<n>` is a full-page backdrop; the text stays drawn
    // over it (docs/port-external-assets.md).  Keep the original full-page
    // layout for that case, independent of the message-box style.
    const ExternalPicture* ext_page =
        ext_visuals_ ? ext_visuals_->text_page(page_number_) : nullptr;
    if (ext_page) {
        fb.fill_rect(0, 0, Framebuffer::W, Framebuffer::H, 0);
        blit_external_picture(fb, 0, 0, *ext_page);
        const int title_x =
            (Framebuffer::W - static_cast<int>(title.size()) * 6) / 2;
        draw_text_font(fb, std::max(12, title_x), 11, title_colour, 2, 6,
                       title.c_str());
        fb.fill_rect(14, 21, Framebuffer::W - 28, 1, 8);
        int y = 27;
        for (int i = page_scroll_; i < page_scroll_ + count; ++i) {
            const TextPage::Line& line = body[static_cast<size_t>(i)];
            if (!line.text.empty()) {
                const int x =
                    (Framebuffer::W -
                     static_cast<int>(line.text.size()) * 6) / 2;
                draw_text_font(fb, std::max(10, x), y,
                               page_colour(line.colour), 2, 6,
                               line.text.c_str());
            }
            y += 9;
        }
        draw_footer(12, Framebuffer::H - 13, Framebuffer::W - 24, 8);
        return;
    }

    {
        // CLASSIC: the original news-bulletin window - a shape-7 patterned
        // frame, a blue title, then a blue plate with the page text.
        constexpr int kLineH = 8;
        const int bw = std::max(200, std::min(300, maxlen * 6 + 40));
        const int bh = std::max(120, count * kLineH + 58);
        const int bx = (Framebuffer::W - bw) / 2;
        const int by = (Framebuffer::H - bh) / 2;

        draw_menu_window(fb, bx, by, bw, bh);

        const int tw8 = static_cast<int>(title.size()) * 8;
        const bool title_big = tw8 <= bw - 20;
        const int adv = title_big ? 8 : 6;
        const int bank = title_big ? 1 : 2;
        const int tw = static_cast<int>(title.size()) * adv;
        const int tx = std::max(bx + 10, bx + (bw - tw) / 2);
        draw_text_font(fb, tx + 1, by + 12, 0, bank, adv, title.c_str());
        draw_text_font(fb, tx, by + 11, title_colour, bank, adv,
                       title.c_str());

        const int panel_x = bx + 10;
        const int panel_y = by + 22;
        const int panel_w = bw - 20;
        const int panel_h = bh - 32;
        fb.fill_rect(panel_x, panel_y, panel_w, panel_h, 0);
        fb.fill_rect(panel_x + 1, panel_y + 1, panel_w - 2, panel_h - 2, 1);

        int y = panel_y + 5;
        for (int i = page_scroll_; i < page_scroll_ + count; ++i) {
            const TextPage::Line& line = body[static_cast<size_t>(i)];
            if (!line.text.empty()) {
                const int x =
                    panel_x + (panel_w -
                               static_cast<int>(line.text.size()) * 6) / 2;
                draw_text_font(fb, std::max(panel_x + 2, x), y,
                               page_colour(line.colour), 2, 6,
                               line.text.c_str());
            }
            y += kLineH;
        }
        draw_footer(panel_x, panel_y + panel_h - 10, panel_w, 15);
        return;
    }
}

void Engine::show_text_page(int number) {
    if (!pages_.page(number)) {
        return;
    }
    page_open_ = true;
    page_number_ = number;
    page_scroll_ = 0;
    caption_ttl_ = 0;
    msg_ttl_ = 0;
}

void Engine::close_text_page() {
    page_open_ = false;
    page_scroll_ = 0;
}

void Engine::scroll_text_page(int delta) {
    if (!page_open_ || delta == 0) {
        return;
    }
    const TextPage* page = pages_.page(page_number_);
    if (!page) {
        return;
    }
    const int max_scroll = std::max(
        0, static_cast<int>(page_body(*page).size()) - kPageVisibleLines);
    page_scroll_ = std::max(0, std::min(page_scroll_ + delta, max_scroll));
}

void Engine::cycle_text_page(int dir) {
    if (!page_open_ || dir == 0) {
        return;
    }
    const TextPage* page = pages_.page(page_number_);
    if (page) {
        const int lines = static_cast<int>(page_body(*page).size());
        const int visible = kPageVisibleLines;
        if (dir > 0 && page_scroll_ + visible < lines) {
            page_scroll_ += visible;  // next screenful ("box") of this page
            return;
        }
        if (dir < 0 && page_scroll_ > 0) {
            page_scroll_ = std::max(0, page_scroll_ - visible);
            return;
        }
    }
    int n = page_number_;
    for (int i = 0; i < 40; ++i) {
        n += (dir > 0) ? 1 : -1;
        if (n < 0) {
            n = 39;
        } else if (n > 39) {
            n = 0;
        }
        if (pages_.page(n)) {
            show_text_page(n);
            if (dir < 0) {
                // Entering a page backwards: land on its last screenful.
                const TextPage* p = pages_.page(n);
                const int lines = static_cast<int>(page_body(*p).size());
                page_scroll_ = std::max(0, ((lines - 1) / kPageVisibleLines) *
                                               kPageVisibleLines);
            }
            return;
        }
    }
}

const ShapeFrame* Engine::shape_frame(int entry, int index) {
    if (ext_visuals_) {
        // A selected font set replaces only the two text banks (1 and 2), so
        // sprites/tiles keep using the normal pack overrides.
        if (!font_name_.empty() && (entry == 1 || entry == 2)) {
            if (const ShapeFrame* f =
                    ext_visuals_->font_shape(font_name_, entry, index)) {
                return f;
            }
        }
        if (const ShapeFrame* f = ext_visuals_->shape((entry << 8) | index)) {
            return f;
        }
    }
    return shapes_.frame(entry, index);
}

bool Engine::set_hud_frame_game(const GameDef* game, std::string& err) {
    hud_frame_custom_ = false;
    hud_frame_shapes_ = ShapeBank{};
    if (!game || game->id == game_.id) {
        return true;  // current game: use the normal shape lookup
    }
    if (!hud_frame_shapes_.load(join(game->data_dir, game->shape_file), err)) {
        return false;
    }
    hud_frame_custom_ = true;
    return true;
}

bool Engine::set_classic_frame_game(const GameDef* game, std::string& err) {
    classic_frame_custom_ = false;
    classic_frame_shapes_ = ShapeBank{};
    if (!game || game->id == game_.id) {
        return true;
    }
    if (!classic_frame_shapes_.load(join(game->data_dir, game->shape_file),
                                    err)) {
        return false;
    }
    classic_frame_custom_ = true;
    return true;
}

bool Engine::set_menu_frame_game(const GameDef* game, std::string& err) {
    menu_frame_custom_ = false;
    menu_frame_shapes_ = ShapeBank{};
    if (!game || game->id == game_.id) {
        return true;
    }
    if (!menu_frame_shapes_.load(join(game->data_dir, game->shape_file), err)) {
        return false;
    }
    menu_frame_custom_ = true;
    return true;
}

const ShapeFrame* Engine::classic_hud_shape(int entry, int index) {
    if (hud_frame_custom_) {
        if (const ShapeFrame* f = hud_frame_shapes_.frame(entry, index)) {
            return f;
        }
    }
    return shape_frame(entry, index);
}

const ShapeFrame* Engine::classic_frame_shape(int entry, int index) {
    if (classic_frame_custom_) {
        if (const ShapeFrame* f = classic_frame_shapes_.frame(entry, index)) {
            return f;
        }
    }
    return shape_frame(entry, index);
}

const ShapeFrame* Engine::classic_menu_shape(int entry, int index) {
    if (entry == 7 && menu_border_ext_ >= 0 && ext_visuals_) {
        if (const ShapeFrame* f =
                ext_visuals_->border_shape(menu_border_ext_, index)) {
            return f;
        }
    }
    if (menu_frame_custom_) {
        if (const ShapeFrame* f = menu_frame_shapes_.frame(entry, index)) {
            return f;
        }
    }
    return shape_frame(entry, index);
}

void Engine::draw_player_shape(Framebuffer& fb, int shape, int x, int y,
                               bool transparent) {
    const int entry = (shape >> 8) & 0x3F;
    const int index = shape & 0xFF;
    // The external pack look uses its own `sprites/player` sheet first, then
    // falls back to the running game's (possibly pack-overridden) art.
    const ShapeFrame* f = nullptr;
    bool external = false;
    if (player_look_external_ && ext_visuals_) {
        f = ext_visuals_->player_shape(index);
        external = f != nullptr;
    }
    if (!f) {
        f = shape_frame(entry, index);
        if (!f) {
            return;
        }
        external = ext_visuals_ &&
                   ext_visuals_->shape((entry << 8) | index) != nullptr;
    }
    for (int sy = 0; sy < f->h; ++sy) {
        for (int sx = 0; sx < f->w; ++sx) {
            uint8_t c = f->px[static_cast<size_t>(sy) * f->w + sx];
            if (transparent && c == 0) {
                continue;
            }
            // Damage feedback: a red checkerboard stipple keeps the sprite
            // readable while it flashes.
            if (jill_flash_ticks_ > 0 && c != 0 && ((sx + sy) & 1) == 0) {
                c = 4;
            }
            if (!external && player_remap_active_ && c != 0) {
                c = player_remap_[c];
            }
            fb.put(x + sx, y + sy, c);
        }
    }
}

void Engine::draw_flash_overlay(Framebuffer& fb, int shape, int x, int y) {
    if (jill_flash_ticks_ <= 0) {
        return;
    }
    const int entry = (shape >> 8) & 0x3F;
    const int index = shape & 0xFF;
    const ShapeFrame* f = shape_frame(entry, index);
    if (!f) {
        return;
    }
    for (int sy = 0; sy < f->h; ++sy) {
        for (int sx = 0; sx < f->w; ++sx) {
            if (f->px[static_cast<size_t>(sy) * f->w + sx] != 0 &&
                ((sx + sy) & 1) == 0) {
                fb.put(x + sx, y + sy, 4);
            }
        }
    }
}

void Engine::draw_shape(Framebuffer& fb, int shape, int x, int y,
                        bool transparent) {
    // See draw_shape_text: 0x4000 selects the shape entry, it is not a flip.
    int entry = (shape >> 8) & 0x3F;
    int index = shape & 0xFF;
    const ShapeFrame* f = shape_frame(entry, index);
    if (!f) {
        return;
    }
    for (int sy = 0; sy < f->h; ++sy) {
        for (int sx = 0; sx < f->w; ++sx) {
            uint8_t c = f->px[static_cast<size_t>(sy) * f->w + sx];
            if (transparent && c == 0) {
                continue;
            }
            fb.put(x + sx, y + sy, c);
        }
    }
}

void Engine::draw_shape_tint(Framebuffer& fb, int shape, int x, int y,
                             uint8_t colour) {
    int entry = (shape >> 8) & 0x3F;
    int index = shape & 0xFF;
    const ShapeFrame* f = shape_frame(entry, index);
    if (!f) {
        return;
    }
    for (int sy = 0; sy < f->h; ++sy) {
        for (int sx = 0; sx < f->w; ++sx) {
            uint8_t c = f->px[static_cast<size_t>(sy) * f->w + sx];
            if (c == 0) {
                continue;
            }
            fb.put(x + sx, y + sy, colour);
        }
    }
}

void Engine::draw_health_pip(Framebuffer& fb, int frame, int x, int y) {
    const int shape = icon_shape(frame);
    if (hud_health_ < 0) {
        draw_shape(fb, shape, x, y, true);
        return;
    }
    draw_shape_tint(fb, shape, x, y, static_cast<uint8_t>(hud_health_ & 0xFF));
}

void Engine::draw_shape_mirrored(Framebuffer& fb, int shape, int x, int y,
                                 bool transparent) {
    int entry = (shape >> 8) & 0x3F;
    int index = shape & 0xFF;
    const ShapeFrame* f = shape_frame(entry, index);
    if (!f) {
        return;
    }
    for (int sy = 0; sy < f->h; ++sy) {
        for (int sx = 0; sx < f->w; ++sx) {
            uint8_t c = f->px[static_cast<size_t>(sy) * f->w + sx];
            if (transparent && c == 0) {
                continue;
            }
            fb.put(x + (f->w - 1 - sx), y + sy, c);
        }
    }
}

void Engine::draw_object(int i, Framebuffer& fb) {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    int x = o.x - cam_x_ + view_x();
    int y = o.y - cam_y_ + view_y();

    switch (o.kind) {
        case 1:  // APPLE: tileset 0x09, frames 0..3
            draw_shape(fb, 0x0900 | ((o.p13 / 2) & 3), x, y, true);
            return;
        case 2:  // KNIFE: fixed frame
            draw_shape(fb, 0x0D00, x, y, true);
            return;
        case 14:  // KEY: absolute shape 0x0E06 + p13/2
            draw_shape(fb, icon_shape(0x06) + ((o.p13 / 2) & 3), x, y, true);
            return;
        case 33: {  // GEM: tileset 0x09, frames 4..7
            int ts = profile_->kind(33).tileset;
            draw_shape(fb, (ts << 8) | (((o.p13 / 2) & 3) + 4), x, y, true);
            return;
        }
        case 28: {  // TOKEN: shape bank 0x0E, icon frame from item_icons[p13]
            int id = o.p13 & 0x0F;
            int frame = profile_->item_icons[id];
            if (frame) {
                draw_shape(fb, icon_shape(frame & 0xFF), x, y, true);
            }
            return;
        }
        case 49: {  // EPIC: 8-frame spin driven by the global frame counter
            int ts = profile_->kind(49).tileset;
            draw_shape(fb, (ts << 8) | (frame_ & 7), x, y, true);
            return;
        }
        case 0x32: {  // SPINBLAD: 4-frame spin following travel direction
            int ts = profile_->kind(0x32).tileset;
            draw_shape(fb, (ts << 8) | (o.p13 & 3), x, y, true);
            return;
        }
        case 0x3E:  // FIREBULLET: 4-frame flame
            draw_shape(fb, 0x1A00 | (o.p13 & 3), x, y, true);
            return;
        case 0x3F:  // FISHBULLET: frames 0x15/0x16 by direction
            draw_shape(fb, 0x3300 | (0x15 + (o.dx > 0 ? 1 : 0)), x, y, true);
            return;
        case 36: {  // EXPL1: shrinking explosion sheet
            int frame = o.state + 0x0C - (o.p13 / 8) * 3;
            // The runtime globals DGROUP:0xBB86/0xBB88 are initialised from the
            // kind-table tilesets (0x2E / 0x0E), not 0x5A / 0x5C.
            int ts = profile_->kind(36).tileset;
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }
        case 27: {  // SCORE: one 4x5 digit glyph per character (font bank 4)
            int v = o.state;
            char buf[12];
            int n = 0;
            if (v < 0) {
                v = 0;
            }
            do {
                buf[n++] = static_cast<char>('0' + (v % 10));
                v /= 10;
            } while (v != 0 && n < 11);
            // Enhancement: the floating score blinks and every digit cycles
            // through all four bright palette pairs.  The font frames use
            // palette 1 for the stroke and 3 for the background box; index 3
            // must be skipped just like draw_shape_text(), otherwise every
            // digit is painted on an opaque coloured square.
            static const uint8_t kPairs[4][2] = {
                {11, 3},   // light cyan / cyan
                {14, 12},  // yellow / light red
                {10, 2},   // light green / green
                {13, 5},   // light magenta / magenta
            };
            // p13 counts down while frame_ counts up, so their sum is constant:
            // use frame_ alone or the popup never actually flashes.
            const int phase = frame_ / 2;
            if ((phase & 3) == 3) {
                return;  // blink off one frame in four
            }
            for (int d = 0; d < n; ++d) {
                int digit = buf[n - 1 - d] - '0';
                // Offset by the digit position so every glyph takes its own
                // colour, and advance with phase so each one cycles through
                // all four pairs during the popup's lifetime.
                const uint8_t* pair = kPairs[(phase + d) & 3];
                const uint8_t colour = pair[phase & 1];
                const ShapeFrame* f = shape_frame(4, digit);
                if (!f) {
                    continue;
                }
                for (int sy = 0; sy < f->h; ++sy) {
                    for (int sx = 0; sx < f->w; ++sx) {
                        const uint8_t c =
                            f->px[static_cast<size_t>(sy) * f->w + sx];
                        if (c == 0 || c == 3) {
                            continue;  // transparent: no background square
                        }
                        fb.put(x + d * 4 + sx, y + sy, colour);
                    }
                }
            }
            return;
        }

        case 4: {  // BIGANT (1644:13cf)
            int ts = profile_->kind(4).tileset;
            int frame;
            if (o.state == 0) {
                frame = (o.dx > 0 ? 10 : 0) + o.p13;
            } else {
                frame = (o.dx < 0) ? (o.state + 4) : (10 - o.state);
            }
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 5: {  // FLY (1644:1789)
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(5).tileset;
            int frame = t.fly_frame[o.p13 & 3] + (o.dx > 0 ? 4 : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 7: {  // DEMON (1644:2974)
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(7).tileset;
            int frame = t.demon_frame[(o.p13 / 2) % 6] + (o.dx < 0 ? 4 : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 8:    // BUNNY
        case 22: {  // FROG (1644:36ee)
            int ts = profile_->kind(o.kind).tileset;
            int frame = (o.dx < 0 ? 3 : 0);
            if (o.state == 1) {
                frame += (o.dy > 0 ? 2 : 0) + (o.dy < 1 ? 1 : 0);
            }
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 9: {  // INCHWORM (1644:1c33)
            int ts = profile_->kind(9).tileset;
            int frame = (o.dx < 0 ? 3 : 0) + o.p11;
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 10: {  // ZAPPER (1644:1d91)
            int ts = profile_->kind(10).tileset;
            draw_shape(fb, (ts << 8) | (o.p13 & 0xFF), x, y, true);
            return;
        }

        case 11: {  // BOBSLUG (1644:1e50)
            int ts = profile_->kind(11).tileset;
            int frame = (o.dx < 1) ? (6 - o.state) : o.state;
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 17: {  // FATSO (1644:2d43)
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(17).tileset;
            int frame = t.fatso_frame[(o.p13 / 4) % 4] + (o.dx > 0 ? 3 : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 18: {  // FIREBALL (1644:3105)
            int ts = profile_->kind(18).tileset;
            draw_shape(fb, (ts << 8) | ((o.p13 / 2) & 0xFF), x, y, true);
            return;
        }

        case 19:  // CLOUD (1644:324e)
            draw_shape(fb, 0x0E0A, x, y, true);
            return;

        case 24:  // DOOR (1644:3a00)
            // Reconstructed msg_door() draws the 0xE05 keyhole only when
            // `designflag` is set (JOBJ.C:1115-1119), i.e. in the built-in
            // level editor - not on the hub map.  The port's maker sets
            // design_mode_ while it is open (except during playtest).
            if (design_mode_) {
                draw_shape(fb, 0x0E05, x + 4, y + 0x0C, true);
            }
            if (o.state <= 0 || o.state > 0x10) {
                return;
            }
            {
                const int col = o.x >> 4;
                const int row = o.y >> 4;

                // Same resolution as render()'s shape_for(): pack override
                // first, then the tile's original (base) shape.
                auto door_shape = [&](uint16_t tile_id) -> uint16_t {
                    uint16_t sh = tiles_.at(tile_id).shape;
                    if (ext_visuals_) {
                        const int entry = (sh >> 8) & 0x3F;
                        const int index = sh & 0xFF;
                        if (!ext_visuals_->shape((entry << 8) | index)) {
                            const uint16_t base = tiles_.base_shape(tile_id);
                            const int be = (base >> 8) & 0x3F;
                            const int bi = base & 0xFF;
                            if (ext_visuals_->shape((be << 8) | bi)) {
                                sh = base;
                            }
                        }
                    }
                    return sh;
                };
                // 22AB:140B: re-lay a map cell.  Drawn after the panels, this
                // makes them disappear behind wall/floor tiles (correct z).
                auto redraw = [&](int cc, int rr) {
                    if (cc < 0 || cc >= Board::kCols || rr < 0 ||
                        rr >= Board::kRows) {
                        return;
                    }
                    const uint16_t id = map_[cc * Board::kRows + rr] & 0x3FFF;
                    draw_shape(fb, door_shape(id),
                               cc * 16 - cam_x_ + view_x(),
                               rr * 16 - cam_y_ + view_y(), true);
                };

                // 1644:3a00: repaint the two door cells (now the donor tiles
                // written by trig_object) before the panels.
                redraw(col, row);
                redraw(col, row + 1);

                // DOORT 0x0A1 is the top panel (slides up), DOORB 0x0A2 is
                // the bottom panel (slides down); the original read these
                // from DGROUP:0x88F4/0x88FC, which were zero on disk.
                draw_shape(fb, door_shape(0x0A1), x, y - o.state, true);
                draw_shape(fb, door_shape(0x0A2), x, y + o.state + 0x10, true);

                // 1644:3a00: refresh the next scenery rows LAST so the panels
                // are covered by the tile above/below as they slide away.
                redraw(col, row - 1);
                redraw(col, row + 2);
            }
            return;

        case 25:  // FALLDOOR (1644:3da3)
            draw_shape(fb, 0x0E10, x, y, true);
            return;

        case 29: {  // ANT (1644:15a8)
            int ts = profile_->kind(29).tileset;
            int frame;
            if (o.state == 0) {
                frame = (o.dx < 0 ? 5 : 0) + o.p13;
            } else {
                frame = (o.dx < 0) ? (0x0E - 5 * o.state) : (5 * o.state - 1);
            }
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 30: {  // PHOENIX (1644:198a)
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(30).tileset;
            int idx = o.p13 & 7;
            int frame = t.phoenix_frame[idx] +
                        (o.dx < 0 ? t.phoenix_mirror[idx] : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 32: {  // SWITCH (1a41:02ab)
            int ts = profile_->kind(32).tileset;
            draw_shape(fb, (ts << 8) | (o.state & 0xFF), x, y, true);
            return;
        }

        case 35:  // BOULDER (1a41:05f6)
            draw_shape(fb, 0x0E18 + (o.p13 & 3), x, y, true);
            return;

        case 37: {  // EXPL2 (1a41:0b91)
            const HandlerTables& t = *profile_->tables;
            int idx = o.p13 < 8 ? o.p13 : 7;
            int ts = profile_->kind(37).tileset;
            draw_shape(fb, (ts << 8) | (t.expl2_frame[idx] & 0xFF), x, y, true);
            return;
        }

        case 38:  // STALAG (1a41:0c54)
            draw_shape(fb, 0x0E21, x, y, true);
            return;

        case 42: {  // MEGA (1a41:165a): dx is the frame index
            int ts = profile_->kind(42).tileset;
            draw_shape(fb, (ts << 8) | (o.dx & 0xFF), x, y, true);
            return;
        }

        case 43: {  // BAT (1a41:17ee)
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(43).tileset;
            if (o.state == 0) {
                draw_shape(fb, (ts << 8) | 6, x, y + 2, true);
                return;
            }
            int idx = (o.p13 / 2) & 3;
            int frame = t.bat_y[idx] + (o.dx < 0 ? 3 : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x,
                       y + t.bat_frame[idx], true);
            return;
        }

        case 47: {  // CRAB (1a41:22f3)
            int ts = profile_->kind(47).tileset;
            draw_shape(fb, (ts << 8) | (o.p13 & 0xFF), x, y, true);
            return;
        }

        case 52: {  // BUTTON (1a41:3261)
            int ts = profile_->kind(52).tileset;
            int frame = 1 - o.state + (o.dx > 0 ? 2 : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 16: {  // WISEMAN (1644:234b)
            int ts = profile_->kind(16).tileset;
            int frame = (o.dx > 0 ? 5 : 0) + o.state;
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 20:  // TEXT6 (1644:3371): 6-pixel font, one pixel down
        case 21: {  // TEXT8 (1644:35df): 8-pixel font
            // Board text pages type out at the dialog speed (1 char/tick, or 4
            // with FASTER DIALOG BOXES); with no caption system they would
            // appear all at once.
            const bool eight = o.kind == 21;
            const size_t shown =
                std::min(o.text.size(), text_reveal_);
            const std::string part = o.text.substr(0, shown);
            // fontcolor() negates XD then maps it through (abs&7)+8 for both
            // EGA and VGA modes, so a stored dark-green 2 becomes light green
            // 10.  Using XD directly made board text on jill3's bushes dark.
            const int hi = -std::abs(o.dx);
            const uint8_t colour = static_cast<uint8_t>(
                hi >= 0 ? (hi & 7) + 8 : ((-hi) & 7) + 8);
            draw_text_font(fb, x, y + (eight ? 0 : 1), colour,
                           eight ? 1 : 2, eight ? 8 : 6, part.c_str());
            return;
        }

        case 64: {  // EYE (1a53:483a): body, then the pupil on top
            int ts = profile_->kind(64).tileset;
            draw_shape(fb, (ts << 8) | 0, x, y, true);
            draw_shape(fb, (ts << 8) | 1, x + o.dx + 5, y + o.dy + 4, true);
            return;
        }

        case 65: {  // VINECLIMB (1a53:49b1)
            int ts = profile_->kind(65).tileset;
            draw_shape(fb, (ts << 8) | ((o.p13 / 2) & 3), x, y, true);
            return;
        }

        case 66: {  // FLAG (1a53:4baa)
            int ts = profile_->kind(66).tileset;
            int frame = o.p13 / 2 + 1;
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x + 2, y, true);
            return;
        }

        case 67: {  // MAPDEMO (1a53:4df2): the "DEMO"/"MAP" watermark
            // Original msg_mapdemo() draws whenever the video mode is not
            // CGA (the port is always VGA-equivalent) and chooses the run by
            // DX: 0 = "DEMO" (4 frames at 0x10), 1 = "MAP" (3 at 0x14).
            // It has no map-mode guard - demos add the object on the fly.
            const int ts = profile_->kind(67).tileset;
            const bool show_demo = o.dx == 0;
            const int base = show_demo ? 0x10 : 0x14;
            const int len = show_demo ? 4 : 3;
            // Use absolute viewport coordinates, not the object's world x/y:
            // render_at() temporarily shifts cam_x_ for interpolated sprites,
            // which would make the watermark drift by `object_shift`.  In
            // design mode the object is not pinned, so draw at its own spot.
            const int sx = design_mode_ ? x : view_x() + 0x10;
            const int sy = design_mode_ ? y : view_y() + 4;
            for (int k = 0; k < len; ++k) {
                draw_shape(fb, (ts << 8) | ((base + k) & 0xFF),
                           sx + k * 16, sy, true);
            }
            return;
        }

        case 68: {  // ROMAN (1650:2f6b)
            int ts = profile_->kind(68).tileset;
            const ShapeEntry* art = shapes_.entry(ts & 0x3F);
            const int frames = art ? static_cast<int>(art->frames.size()) : 0;
            int frame = o.p13 & 7;
            bool mirror = false;
            if (o.dx > 0) {
                // Onesimus ships real right-facing frames 8..15; Jill 2/3's
                // 7-frame sheet has none, so mirror the left-facing art.
                if (frames > 8) {
                    frame += 8;
                } else {
                    mirror = true;
                }
            }
            if (frames > 0) {
                frame %= frames;
            }
            if (mirror) {
                draw_shape_mirrored(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            } else {
                draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            }
            return;
        }

        case 13: {  // PAUL (1644:22d0): one pose per state byte
            int ts = profile_->kind(13).tileset;
            draw_shape(fb, (ts << 8) | (o.state & 0xFF), x, y, true);
            return;
        }

        case 31: {  // FIRE (1a41:0160): 6 frames, second bank when falling
            int ts = profile_->kind(31).tileset;
            int frame = o.p13 / 2 + ((o.dy > 0) ? 6 : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 39: {  // SNAKE (1a41:0dcb): head / body run / tail
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(39).tileset;
            int p13 = o.p13 & 3;
            if (o.dx < 1) {
                draw_shape(fb, (ts << 8) | (t.snake_head[p13] + 9), x, y, true);
                for (int i = 1; i <= (o.w - 0x18) / 8; ++i) {
                    draw_shape(fb, (ts << 8) | t.snake_mid[p13],
                               x + (i + 1) * 8, y + 0x0C, true);
                }
                draw_shape(fb, (ts << 8) | (t.snake_tail[p13] + 5),
                           x + o.w - 8, y + 0x0C, true);
            } else {
                draw_shape(fb, (ts << 8) | t.snake_head[p13],
                           x + o.w - 0x10, y, true);
                for (int i = 1; i <= (o.w - 0x18) / 8; ++i) {
                    draw_shape(fb, (ts << 8) | t.snake_mid[p13], x + i * 8,
                               y + 0x0C, true);
                }
                draw_shape(fb, (ts << 8) | t.snake_tail[p13], x, y + 0x0C, true);
            }
            return;
        }

        case 40: {  // SEAROCK (1a41:46d5)
            int ts = profile_->kind(40).tileset;
            draw_shape(fb, (ts << 8) | 0x22, x, y, true);
            return;
        }

        case 41: {  // BOLL (1a41:1261)
            int ts = profile_->kind(41).tileset;
            draw_shape(fb, (ts << 8) | (o.p13 & 0xFF), x, y, true);
            return;
        }

        case 44: {  // KNIGHT (1a41:1bb4): 11-step swing loop
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(44).tileset;
            int p11 = o.p11;
            if (p11 < 0 || p11 > 10) {
                p11 = 0;
            }
            draw_shape(fb, (ts << 8) | (t.knight_frame[p11] & 0xFF),
                       x + t.knight_xoff[p11], y, true);
            return;
        }

        case 45: {  // BEENEST (1a41:1e13): three-frame opening nest
            int ts = profile_->kind(45).tileset;
            int frame = 0;
            if (o.p13 == 1) {
                frame = 1;
            } else if (o.p13 == 2) {
                frame = (o.dx < 1) ? 2 : 3;
            }
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 46: {  // BEESWARM (1a41:2069): frames 4..9
            int ts = profile_->kind(46).tileset;
            int frame = o.p13 + 4 + ((o.dx >= 1) ? 3 : 0);
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 48: {  // CROC (1a41:269f): head and tail halves
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(48).tileset;
            int p13 = o.p13 & 3;
            int flip = (o.dx < 1) ? 8 : 0;
            int hx = (o.dx < 1) ? x : x + 0x20;
            int tx = (o.dx < 1) ? x + 0x20 : x;
            draw_shape(fb, (ts << 8) | ((t.croc_head[p13] + flip) & 0xFF),
                       hx, y, true);
            draw_shape(fb, (ts << 8) | ((t.croc_tail[p13] + flip) & 0xFF),
                       tx, y, true);
            return;
        }

        case 51: {  // SKULL (1a41:3029): body plus two small sprites
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(51).tileset;
            int p11 = o.p11 & 7;
            draw_shape(fb, (ts << 8) | (t.skull_a[(p11 / 2) & 3] & 0xFF),
                       x, y, true);
            if (o.state != 0) {
                draw_shape(fb, (ts << 8) | (t.skull_b[p11] & 0xFF),
                           x, y + 5, true);
                draw_shape(fb, (ts << 8) | (t.skull_b[(p11 + 4) & 7] & 0xFF),
                           x + 10, y + 6, true);
            }
            return;
        }

        case 53: {  // PAC (1a41:3402)
            int ts = profile_->kind(53).tileset;
            int frame = 0;
            if (o.dx < 0) {
                frame = 1;
            } else if (o.dy < 1) {
                if (o.dy < 0) {
                    frame = 2;
                }
            } else {
                frame = 3;
            }
            draw_shape(fb, (ts << 8) | frame, x, y, true);
            return;
        }

        case 58: {  // BUBBLE (1a41:3834): frames 6..8
            int ts = profile_->kind(58).tileset;
            draw_shape(fb, (ts << 8) | ((o.p13 + 6) & 0xFF), x, y, true);
            return;
        }

        case 59: {  // JELLYFISH (1a41:3957)
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(59).tileset;
            int idx = o.p13 % 10;
            if (idx < 0) {
                idx += 10;
            }
            draw_shape(fb, (ts << 8) | (t.jelly[idx] & 0xFF), x, y, true);
            return;
        }

        case 60: {  // BADFISH (1a41:3d03)
            const HandlerTables& t = *profile_->tables;
            int ts = profile_->kind(60).tileset;
            int frame = t.badfish[o.p13 & 3] + ((o.dx > 0) ? 3 : 0) + 0x0F;
            draw_shape(fb, (ts << 8) | (frame & 0xFF), x, y, true);
            return;
        }

        case 61:  // ELEV (1a41:3fe8): plain 0xE2C platform
            draw_shape(fb, icon_shape(0x2C), x, y, true);
            return;

        default:
            break;
    }

    int tileset = profile_->kind(o.kind).tileset;
    if (!tileset) {
        return;
    }
    int shape = (tileset << 8) | ((o.p13 / 2) & 0xFF);
    draw_shape(fb, shape, x, y, true);
}

void Engine::clear_frame_marks() {
    for (uint16_t& cell : map_) {
        cell &= 0x3FFF;
    }
    for (BoardObject& o : objects_) {
        o.flags &= 0x3FFF;
    }
}

// --- engine services ------------------------------------------------------

int Engine::add_obj(int kind, int x, int y) {
    // The original stores up to 0x100 records; boards themselves may contain
    // at most 192.  Dead records are compacted at the start of every tick
    // (FUN_26f4_2506), so this is not a per-frame spawn budget.
    // The original has objtype objs[maxobjs+2] and always writes the new
    // record, even at the cap (returning maxobjs-1, a known off-by-one).  The
    // two spare slots are what let late score popups and explosion particles
    // appear during a heavy frame; refusing the spawn made them silently
    // vanish.  Keep the same behaviour here.
    const int max = kObjectLimit + 2;
    if (static_cast<int>(objects_.size()) >= max) {
        return -1;
    }
    const KindInfo& k = profile_->kind(kind);
    BoardObject o;
    o.kind = kind;
    o.x = x;
    o.y = y;
    o.w = k.width;
    o.h = k.height;
    o.prev_x = x;
    o.prev_y = y;
    objects_.push_back(o);
    const int idx = static_cast<int>(objects_.size()) - 1;
    // At the cap the original writes the spare slot but returns maxobjs-1.
    return idx >= kObjectLimit ? kObjectLimit - 1 : idx;
}

int Engine::map_tile(int col, int row) const {
    if (col < 0 || col >= Board::kCols || row < 0 || row >= Board::kRows) {
        return -1;
    }
    return map_[col * Board::kRows + row] & 0x3FFF;
}

uint16_t Engine::cando(int i, int x, int y, uint16_t mask) const {
    const BoardObject& o = objects_[static_cast<size_t>(i)];    int kind_h = profile_->kind(o.kind).height;
    uint16_t extra = 2;
    uint16_t result = 0xFFFF;

    int r0 = y >> 4;
    int r1 = (y + o.h + 0x0F) >> 4;
    int c0 = x >> 4;
    int c1 = (x + o.w + 0x0F) >> 4;
    // The bottom-edge test uses the object's *current* y (26F4:2227 reads
    // DGROUP:0x96AF), not the candidate position.
    int bottom = (o.y + kind_h + 0x0F) >> 4;

    for (int r = r0; r < r1; ++r) {
        if (bottom <= r) {
            extra = 0;
        }
        for (int c = c0; c < c1; ++c) {
            int cc = std::max(0, std::min(c, Board::kCols - 1));
            int rr = std::max(0, std::min(r, Board::kRows - 1));
            uint16_t id = map_[cc * Board::kRows + rr] & 0x3FFF;
            result &= static_cast<uint16_t>((tiles_.at(id).flags | extra) & mask);
        }
    }
    return result;
}

void Engine::set_origin(int i, int x, int y) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    if (y < 0) {
        y = 0;
    } else if (y > 0x3F0 - o.h) {
        y = 0x3F0 - o.h;
    }
    if (x < 0) {
        x = 0;
    } else if (x > 0x7F0 - o.w) {
        x = 0x7F0 - o.w;
    }
    o.x = x;
    o.y = y;
}

bool Engine::try_move(int i, int x, int y) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    if (cando(i, x, y, 3) == 3) {
        set_origin(i, x, y);
        o.dx = in_.h;
        return true;
    }
    if (cando(i, o.x, y, 3) == 3) {
        set_origin(i, o.x, y);
        o.dx = 0;
        return true;
    }
    o.dx = 0;
    return false;
}

bool Engine::just_move(int i, int x, int y) {
    if (cando(i, x, y, 1) != 0) {
        set_origin(i, x, y);
        return true;
    }
    return false;
}

// 26F4:1C89 _trymove: full move, then x-only, then y-only.  The mask is 1 for
// horizontal/upward moves and 3 when moving down (mask 3 also requires the
// "blocked from above" bit).  Returns 1/2/4 for the axis that worked, 0 when
// every candidate is blocked.
//
// `exact` keeps the original's unconditional third probe.  That probe is the
// object's *current* cell whenever x did not change, so a blocked fall returns
// 4 instead of 0 and the caller keeps its "falling" state.  KNIFE (2) needs
// this: a knife whose fall is blocked by a moving temporary wall (another
// object's 0xC000 cells) must keep retrying and drop again once the wall
// leaves, instead of snapping onto p11 == 0 and resting in mid-air forever.
int Engine::move_obj(int i, int x, int y, bool exact) {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    int mask = 1;
    if (o.y < y) {
        mask |= 2;
    }
    if (cando(i, x, y, static_cast<uint16_t>(mask)) == mask) {
        set_origin(i, x, y);
        return 1;
    }
    if (cando(i, o.x, y, static_cast<uint16_t>(mask)) == mask) {
        set_origin(i, o.x, y);
        return 2;
    }
    // Do not report a horizontal-only move when x did not change: the frog
    // form relies on a 0 result to snap onto the floor when a fall is blocked.
    if ((exact || x != o.x) &&
        cando(i, x, o.y, static_cast<uint16_t>(mask)) == mask) {
        set_origin(i, x, o.y);
        return 4;
    }
    return 0;
}

// 26F4:1F35 _crawl: only move when the object's bottom edge sits on a tile
// boundary and the row underneath every destination column is solid.  This is
// what keeps walking enemies on the floor instead of walking off ledges.
int Engine::crawl(int i, int dx, int dy) {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    int nx = o.x + dx;
    int ny = o.y + dy;
    if (((o.h + ny) & 0x0F) != 0) {
        return 0;
    }
    int c0 = nx >> 4;
    int c1 = (o.w + nx + 0x0F) >> 4;
    int r = (o.h + ny) >> 4;
    for (int c = c0; c < c1; ++c) {
        int cc = std::max(0, std::min(c, Board::kCols - 1));
        int rr = std::max(0, std::min(r, Board::kRows - 1));
        uint16_t id = map_[cc * Board::kRows + rr] & 0x3FFF;
        // Spikes/thorns carry the "passable + stand" bit pair (they are only
        // deadly through the player's tile-contact hook), so the original's
        // crawl treats them as holes: a crawler paces at the pit edge instead
        // of walking over it.  Do not exempt them here - that deviation let
        // Jill 3's crab cross the level-1 thorn pit, which pulled every later
        // demo event out of sync with the recording (JN3DEM1's returning
        // knife then dipped into the pit instead of flying back to Jill).
        if ((tiles_.at(id).flags & 3) == 3) {
            return 0;
        }
    }
    if (cando(i, nx, ny, 1) != 1) {
        return 0;
    }
    set_origin(i, nx, ny);
    return 1;
}

// 26F4:2605 _fishdo: move test that treats water (0x2000) as walkable.
bool Engine::fishdo(int i, int x, int y) {
    if (cando(i, x, y, 0x2001) == 0x2001) {
        set_origin(i, x, y);
        return true;
    }
    return false;
}

// 26F4:1DA8 _onscreen: object AABB against the camera rect.
bool Engine::onscreen(int i) const {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    return !(o.x + o.w < cam_x_ || o.y + o.h < cam_y_ ||
             cam_x_ + sim_view_w() < o.x ||
             cam_y_ + sim_view_h() < o.y);
}

// 26F4:06B4 _pointvect: sign of the direction from object i to the player.
void Engine::pointvect(int i, int& dx, int& dy) const {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    const BoardObject& p = objects_[0];
    dx = (o.x < p.x) - (p.x < o.x);
    dy = (o.y < p.y) - (p.y < o.y);
}

// 26F4:263A _vectdist: velocity of magnitude `speed` from b towards a.
void Engine::vectdist(int a, int b, int& dx, int& dy, int speed) const {
    const BoardObject& oa = objects_[static_cast<size_t>(a)];
    const BoardObject& ob = objects_[static_cast<size_t>(b)];
    int ox = oa.x - ob.x;
    int oy = oa.y - ob.y;
    int ax = ox < 0 ? -ox : ox;
    int ay = oy < 0 ? -oy : oy;
    if (ox == 0) {
        dy = oy == 0 ? 0 : ((oy > 0 ? 1 : -1) * speed);
        dx = 0;
        return;
    }
    if (oy == 0) {
        dx = (ox > 0 ? 1 : -1) * speed;
        dy = 0;
        return;
    }
    if (ay < ax) {
        dy = (oy * speed) / ax;
        dx = (ox > 0 ? 1 : -1) * speed;
    } else {
        dx = (ox * speed) / ay;
        dy = (oy > 0 ? 1 : -1) * speed;
    }
}

// 26F4:2772 _dist: Manhattan distance.
int Engine::dist(int a, int b) const {
    const BoardObject& oa = objects_[static_cast<size_t>(a)];
    const BoardObject& ob = objects_[static_cast<size_t>(b)];
    return std::abs(oa.x - ob.x) + std::abs(oa.y - ob.y);
}

// 26F4:25B8 _hitplayer: damage the player unless it is briefly invulnerable.
void Engine::hit_player(int i) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    static const uint16_t kStateFlags[6] = {1, 0, 1, 0, 2, 2};
    bool invulnerable = false;
    if (has_player_) {
        const BoardObject& p = objects_[0];
        invulnerable = p.kind == 0 && p.state >= 0 && p.state < 6 &&
                       (kStateFlags[p.state] & 2) != 0;
    }
    if (o.ttl == 0 && !invulnerable) {
        const BoardObject& pl = objects_[0];
        jill_paths::trace(
            "hit tick=%d obj=%d kind=%d at %d,%d player=%d,%d state=%d hp=%d",
            macro_tick_, i, o.kind, o.x, o.y, pl.x, pl.y, pl.state, health());
        player_kill(1, 0);
    }
    o.ttl = 3;
}

// 26F4:0091 _killaward: score, footprint, then the poof state.
void Engine::killaward(int i) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    add_score(profile_->kind(o.kind).count, o.x, o.y);
    stamp_footprint(i);
    kill_obj(i);
}

// 26F4:012D _stampfootprint: mark every covered cell as blocked.
void Engine::stamp_footprint(int i) {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    int r0 = o.y >> 4;
    int r1 = (o.y + o.h + 0x0F) >> 4;
    int c0 = o.x >> 4;
    int c1 = (o.x + o.w + 0x0F) >> 4;
    for (int r = r0; r < r1; ++r) {
        for (int c = c0; c < c1; ++c) {
            if (c >= 0 && c < Board::kCols && r >= 0 && r < Board::kRows) {
                map_[c * Board::kRows + r] |= 0xC000;
            }
        }
    }
}

// 26F4:020C _setobjsize: reset the AABB from the kind table.
void Engine::set_obj_size(int i) {
    BoardObject& o = objects_[static_cast<size_t>(i)];
    const KindInfo& k = profile_->kind(o.kind);
    o.w = k.width;
    o.h = k.height;
}

// 26F4:27DD _touchbkgnd: eat 0xA7 tiles under the given corner.
int Engine::touch_bkgnd(int i, int x, int y) {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    int n = 0;
    int c1 = (x + o.w) >> 4;
    int r1 = (y + o.h) >> 4;
    for (int c = x >> 4; c <= c1; ++c) {
        for (int r = y >> 4; r <= r1; ++r) {
            if (c < 0 || c >= Board::kCols || r < 0 || r >= Board::kRows) {
                continue;
            }
            uint16_t& cell = map_[c * Board::kRows + r];
            if ((cell & 0x3FFF) == 0xA7) {
                cell = 0xC000;
                if (n == 0) {
                    explode1(c << 4, r << 4, 5);
                    sound(2, 0x31);
                }
                ++n;
            }
        }
    }
    return n;
}

// 26F4:20EF _sendtrig: call every object on the matching trigger channel.
void Engine::send_trig(int trig, int code, int self) {
    int count = static_cast<int>(objects_.size());
    for (int i = 0; i < count; ++i) {
        const BoardObject& o = objects_[static_cast<size_t>(i)];
        if (o.kind < profile_->kind_limit() &&
            (profile_->kind(o.kind).flags & 0x0100) && o.p13 == trig) {
            trig_object(i, code, self);
        }
    }
}

// 1A41:0930 _explode2: single EXPL2 particle centred on the object.  The
// original centres a fixed 16x32 sprite (the EXPL2 kind size is 16x32).
void Engine::explode2(int i) {
    const BoardObject& o = objects_[static_cast<size_t>(i)];
    const KindInfo& e = profile_->kind(37);
    add_obj(37, o.x + (o.w - e.width) / 2, o.y + o.h - e.height);
}

int Engine::inv_count(int id) const {
    int n = header_[4] | (header_[5] << 8);
    int count = 0;
    for (int i = 0; i < n && i < 16; ++i) {
        if ((header_[6 + i * 2] | (header_[7 + i * 2] << 8)) == id) {
            ++count;
        }
    }
    return count;
}

void Engine::add_item(int id) {
    int n = header_[4] | (header_[5] << 8);
    if (n >= kMaxInventory) {
        return;
    }
    header_[4] = static_cast<uint8_t>(n + 1);
    header_[5] = 0;
    header_[6 + n * 2] = static_cast<uint8_t>(id);
    header_[7 + n * 2] = 0;
    if (id == 3) {
        ++gems_;
    }
}

bool Engine::del_item(int id) {
    int n = header_[4] | (header_[5] << 8);
    for (int i = 0; i < n && i < 16; ++i) {
        if ((header_[6 + i * 2] | (header_[7 + i * 2] << 8)) != id) {
            continue;
        }
        for (int j = i; j + 1 < n; ++j) {
            header_[6 + j * 2] = header_[6 + (j + 1) * 2];
            header_[7 + j * 2] = header_[7 + (j + 1) * 2];
        }
        header_[4] = static_cast<uint8_t>(n - 1);
        if (id == 3 && gems_ > 0) {
            --gems_;
        }
        return true;
    }
    return false;
}

void Engine::sync_gems_from_header() {
    gems_ = inv_count(3);
}

void Engine::apply_gem_count(int n) {
    if (n < 0) {
        n = 0;
    }
    if (n > kMaxInventory) {
        n = kMaxInventory;
    }
    while (del_item(3)) {
    }
    for (int i = 0; i < n; ++i) {
        add_item(3);
    }
    gems_ = n;
}

// 1FAE:2E61: transformation tokens.  4-7 become frog/bird/spider/fish; token
// 0 ("FOOF!") reverts to normal Jill.  The object stays in slot 0.
void Engine::morph_player(int item) {
    if (!has_player_) {
        return;
    }
    int kind = 0;
    switch (item) {
        case 4: kind = 57; break;  // JILLFROG
        case 5: kind = 56; break;  // JILLBIRD
        case 6: kind = 55; break;  // JILLSPIDER
        case 7: kind = 54; break;  // JILLFISH
        default: kind = 0; break;  // FOOF! / anything else
    }
    BoardObject& p = objects_[0];
    if (p.kind == kind) {
        // 1FAE:005E: already in the requested form -> return without touching
        // the player.  Needed because transformation tokens stay on the board,
        // so a standing touch keeps calling this every frame.
        return;
    }
    const int old_h = p.h;
    const int old_w = p.w;
    const uint16_t old_kind = p.kind;
    p.kind = static_cast<uint16_t>(kind);
    if (kind == 0) {
        p.w = 0x10;
        p.h = 0x20;
    } else {
        set_obj_size(0);
    }
    // 1FAE:2E61 probes the new body before moving the origin: first at the
    // feet-planted y (old_bottom - new_h), then at the unchanged y.  A morph
    // into a tight spot (e.g. the frog beside the 2.dem return token) is
    // skipped and retried on a later touch.  Both probes use x &= ~7.
    const int nx = p.x & ~7;
    int ny = p.y + old_h - p.h;
    if (cando(0, nx, ny, 1) != 1) {
        ny = p.y;
        if (cando(0, nx, ny, 1) != 1) {
            p.kind = old_kind;
            p.w = old_w;
            p.h = old_h;
            return;
        }
    }
    p.x = nx;
    p.y = ny;
    p.state = 0;
    p.dx = 0;
    p.dy = 0;
    p.p0f = 0;
    p.p11 = 0;
    p.p13 = 0;
    p.p1b = 0;
    p.ttl = 0;
    p.raise = 0;
    p.prev_x = p.x;
    p.prev_y = p.y;
}

void Engine::player_kill(int amount, int dir) {
    if (!has_player_) {
        return;
    }
    if (invincible_) {  // debug: ignore all damage sources
        return;
    }
    BoardObject& p = objects_[0];
    if (p.kind == 0x17) {
        return;
    }
    // state_flags = {1,0,1,0,2,2}; bit 1 = invulnerable.
    static const uint16_t kStateFlags[6] = {1, 0, 1, 0, 2, 2};
    if (p.kind == 0 && p.state >= 0 && p.state < 6 &&
        (kStateFlags[p.state] & 2)) {
        return;
    }
    int damage = amount - inv_count(10);
    if (damage <= 0) {
        return;
    }
    int hp = health() - damage;
    if (hud_damage_flash_) {
        hud_flash_ticks_ = 2;
    }
    if (jill_damage_flash_) {
        jill_flash_ticks_ = 2;
    }
    header_[2] = static_cast<uint8_t>(hp < 0 ? 0 : (hp & 0xFF));
    header_[3] = 0;
    // 26F4:05E7 raises the HUD damage flash (DGROUP:0x83D0, header+0x2A) and
    // the draw pass clears it.  It must NOT touch the player object's flags:
    // 0x4000/0x8000 mark an object as off-screen/blocked, and the update pass
    // then stamps its cells into the tile map as walls.  Marking the player
    // blocked froze Jill in place and made every adjacent enemy look
    // "blocked" too (jn2dem2: the demon then spammed fireballs into her).
    // The flash itself is not rendered yet, so the flag is not raised here.
    if (hp >= 1) {
        sound(4, 0x13);
        return;
    }

    header_[2] = 0;
    p.kind = 0;
    p.w = 0x10;
    p.h = 0x20;
    p.state = 5;
    p.p11 = 0;
    p.p0f = dir;
    if (dir == 1) {
        p.y = (p.y - 1) & ~0x0F;
    }
    p.dy = -0x0C;
    sound(4, dir + 0x27);
    explode1(p.x, p.y, 10);
}

// Headless testing aid (--start): teleport the player and move the respawn
// point with it so death tests can be repeated.
void Engine::warp_player(int x, int y) {
    if (!has_player_) {
        return;
    }
    objects_[0].x = x;
    objects_[0].y = y;
    spawn_x_ = x;
    spawn_y_ = y;
    cam_x_ = std::max(0, std::min(x + 8 - sim_center_x(),
                                  Board::kCols * 16 - sim_view_w()));
    cam_y_ = std::max(0, std::min(y + 16 - sim_center_y(),
                                  Board::kRows * 16 - sim_view_h()));
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    objects_[0].prev_x = x;
    objects_[0].prev_y = y;
}

void Engine::move_debug_fly() {
    // Slow = one 8 px step every 4 ticks; fast = one per tick.  Snap to the
    // 8 px grid on every move so the hero stays aligned to tile halves.
    if (++debug_fly_tick_ < (debug_fly_ == 1 ? 4 : 1)) {
        return;
    }
    debug_fly_tick_ = 0;
    if (objects_.empty()) {
        return;
    }
    BoardObject& p = objects_[0];
    const int max_x = (Board::kCols * 16 - p.w) & ~7;
    const int max_y = (Board::kRows * 16 - p.h) & ~7;
    p.x = static_cast<int16_t>(std::max(0, std::min(max_x, (p.x & ~7) + in_.h * 8)));
    p.y = static_cast<int16_t>(std::max(0, std::min(max_y, (p.y & ~7) + in_.v * 8)));
    p.prev_x = p.x;
    p.prev_y = p.y;
    p.flags |= 0xC000;
}

void Engine::debug_spawn_blade() {
    if (!has_player_) {
        return;
    }
    BoardObject& p = objects_[0];
    const int facing = p.p1b ? p.p1b : 1;
    int n = add_obj(0x32, p.x + facing * 0x0C + 4, p.y + 2);
    if (n >= 0) {
        objects_[static_cast<size_t>(n)].dx = facing * 6;
    }
}

void Engine::capture_level_snapshot() {
    level_snapshot_.map = map_;
    level_snapshot_.header = header_;
    level_snapshot_.objects = objects_;
    level_snapshot_.extra.clear();
    level_snapshot_valid_ = true;
    level_spawn_x_ = spawn_x_;
    level_spawn_y_ = spawn_y_;
    checkpoint_snapshot_valid_ = false;
    pending_respawn_reset_ = false;
    pending_snapshot_kind_ = 0;
    pending_keep_score_ = true;
}

void Engine::capture_checkpoint_snapshot() {
    checkpoint_snapshot_.map = map_;
    checkpoint_snapshot_.header = header_;
    checkpoint_snapshot_.objects = objects_;
    checkpoint_snapshot_.extra.clear();
    checkpoint_snapshot_valid_ = true;
    checkpoint_spawn_x_ = spawn_x_;
    checkpoint_spawn_y_ = spawn_y_;
}

void Engine::place_player_after_respawn() {
    if (objects_.empty()) {
        return;
    }
    BoardObject& p = objects_[0];
    p.kind = 0;
    p.x = spawn_x_;
    p.y = spawn_y_;
    p.dx = 0;
    p.dy = 0;
    p.w = 0x10;
    p.h = 0x20;
    p.state = 4;  // recover state; state 4 ticks down p11 and returns control
    p.p0f = 0;
    p.p11 = 0;
    p.p13 = 0;
    p.p1b = 0;
    p.raise = 0;
    p.flags = 0;
    p.prev_x = p.x;
    p.prev_y = p.y;
    cam_x_ = std::max(0, std::min(p.x + 8 - sim_center_x(),
                                  Board::kCols * 16 - sim_view_w()));
    cam_y_ = std::max(0, std::min(p.y + 16 - sim_center_y(),
                                  Board::kRows * 16 - sim_view_h()));
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    header_[2] = 6;
    header_[3] = 0;
    // Clear the temporary collision bits the death frame left on the map.
    for (uint16_t& cell : map_) {
        cell &= 0x3FFF;
    }
}

// Restore the registered level status after a death.  This runs at the start
// of the next update pass: respawn() is called from inside the object loop, so
// replacing `objects_` there would invalidate the caller's reference.
void Engine::apply_pending_respawn_reset() {
    if (!pending_respawn_reset_) {
        return;
    }
    pending_respawn_reset_ = false;
    const Board* snap = nullptr;
    if (pending_snapshot_kind_ == 1 && checkpoint_snapshot_valid_) {
        snap = &checkpoint_snapshot_;
    } else if (level_snapshot_valid_) {
        snap = &level_snapshot_;
    }
    if (!snap || snap->objects.empty()) {
        return;
    }
    // A full level reset restores the score copy taken at level entry, so
    // points earned inside the level are lost (original 26F4:04c7).  A soft
    // respawn never enters this function, so its live score is kept.
    const std::array<uint8_t, 4> score = {
        header_[0x26], header_[0x27], header_[0x28], header_[0x29]};
    map_ = snap->map;
    for (uint16_t& cell : map_) {
        cell &= 0x3FFF;
    }
    objects_ = snap->objects;
    header_ = snap->header;
    if (pending_keep_score_) {
        header_[0x26] = score[0];
        header_[0x27] = score[1];
        header_[0x28] = score[2];
        header_[0x29] = score[3];
    }
    sync_gems_from_header();
    for (BoardObject& o : objects_) {
        o.flags &= ~0xC000;
        o.prev_x = o.x;
        o.prev_y = o.y;
    }
    active_.clear();
    order_.clear();
    board_.map = map_;
    board_.header = header_;
    board_.objects = objects_;
    place_player_after_respawn();
}

// 26F4:037d: first CHECKPT (kind 12) whose p13 equals the live level id.
int Engine::entrance_checkpoint_state() const {
    const int level = level_id();
    for (size_t i = 1; i < objects_.size(); ++i) {
        const BoardObject& o = objects_[static_cast<size_t>(i)];
        if (o.kind == 12 && o.p13 == level) {
            return o.state;
        }
    }
    return -1;
}

void Engine::respawn() {
    // The original death handler calls 26F4:04c7, which reloads the stashed
    // board only when the entrance CHECKPT's state byte is 1 (Jill 1 levels 8
    // and 10); state 0 (level 9, "The Phoenix Maze") keeps the live board, so
    // dead enemies and collected items stay that way.  The board reset itself
    // is deferred to the next update pass (apply_pending_respawn_reset).
    const int cp_state = entrance_checkpoint_state();
    if (respawn_mode_ == 2) {
        // Explicit "no reset": keep the live board.
    } else if (respawn_mode_ == 1 || cp_state == 1) {
        // Forced level reset, or the default CHECKPT state-1 reset.
        if (level_snapshot_valid_) {
            spawn_x_ = level_spawn_x_;
            spawn_y_ = level_spawn_y_;
            pending_snapshot_kind_ = 0;
            pending_keep_score_ = false;
            pending_respawn_reset_ = true;
        }
    } else if (cp_state < 0 && checkpoint_snapshot_valid_) {
        // No entrance CHECKPT (modded board): keep the old fallback reset.
        spawn_x_ = checkpoint_spawn_x_;
        spawn_y_ = checkpoint_spawn_y_;
        pending_snapshot_kind_ = 1;
        pending_keep_score_ = true;
        pending_respawn_reset_ = true;
    }
    // cp_state 0 (or any other non-1 state): soft respawn at the existing
    // spawn point with no pending reset, so the live world is untouched.
    jill_paths::trace("respawn: mode=%d cp_state=%d reset=%d", respawn_mode_,
                      cp_state, pending_respawn_reset_ ? 1 : 0);
    place_player_after_respawn();
}

namespace {

// Measured rand() consumption between the original's boot and each demo script
// (see start_macro).  Scripts not listed start from the freshly seeded state.
int demo_rng_pre_draw(const std::string& macro) {
    // Compare the file name only: the game passes `jn2dem2.mac`, the demo
    // studio passes its resolved path.
    std::string name = macro;
    while (!name.empty() && name.front() == '&') {
        name.erase(name.begin());
    }
    const size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) {
        name = name.substr(slash + 1);
    }
    static const struct {
        const char* macro;
        int draws;
    } kPreDraw[] = {
        // The original demo inherits the boot/title RNG stream.  12 draws
        // reproduces the recording under the 232x160 macro sim view: the
        // first DEMON stays in its lava pit until ~T178, rises to meet
        // Jill's T193 blade throw (kill at T198, score events at T198/262/
        // ~360) and no fireball connects around T196 or T406 (hp=6 there).
        // The earlier 198 was calibrated under the 256x176 sim view; when
        // that view was restored to 232x160 the offset went stale - the
        // first rnd(36)==0 landed on the demon's 9th active tick, sending
        // it out of the pit at ~T135 and the blade missed.
        {"jn2dem2.mac", 12},
    };
    for (const auto& p : kPreDraw) {
        if (name == p.macro) {
            return p.draws;
        }
    }
    return 0;
}

}  // namespace

// 1415:05FD / 0415:0A8B: replay a recorded input macro.  The file has no
// header; each record is an optional base-128 absolute tick, a mask, then one
// signed byte per set mask bit (jill1-engine.md 13.1).
bool Engine::start_macro(const std::string& name) {
    macro_.clear();
    macro_pos_ = 0;
    macro_tick_ = 0;
    macro_last_ = 0;
    macro_playing_ = false;
    macro_held1_ = false;
    macro_held2_ = false;
    macro_key_ = 0;
    // Do not let menu/pause inputs bleed into the first macro records.
    in_ = InputState{};
    latch1_ = false;
    latch2_ = false;
    if (name.empty()) {
        return false;
    }
    std::string clean = name;
    while (!clean.empty() && clean.front() == '&') {
        clean.erase(clean.begin());
    }
    std::vector<MacroRecord> records;
    std::string diag;
    if (!macro_load(join(data_dir_, clean), records, diag)) {
        std::fprintf(stderr, "macro %s: %s\n", clean.c_str(), diag.c_str());
        return false;
    }
    if (!diag.empty()) {
        std::fprintf(stderr, "macro %s: %s\n", clean.c_str(), diag.c_str());
    }
    std::fprintf(stderr, "macro %s: %u records, %d ticks\n", clean.c_str(),
                 static_cast<unsigned>(records.size()),
                 macro_last_tick(records));
    // 1415:05B2 reseeds rand() to 12345, but 1415:093B only calls it on the
    // *stop* path (when the player interrupts a demo), so a demo started by the
    // attract mode inherits whatever state the boot / title screens left.  The
    // port has no boot sequence to inherit from, so set_macro_records() applies
    // the measured per-script stream offset after the reseed.
    return set_macro_records(std::move(records), clean);
}

bool Engine::set_macro_records(std::vector<MacroRecord> records,
                               const std::string& name) {
    macro_.clear();
    macro_pos_ = 0;
    macro_tick_ = 0;
    macro_last_ = 0;
    macro_playing_ = false;
    macro_held1_ = false;
    macro_held2_ = false;
    macro_key_ = 0;
    // 1415:05B2 reseeds the C rand() LCG when a recorded macro starts
    // (seed 12345 = 0x3039).  Attract demos do not take that path in the
    // original, so a per-script pre-draw restores the inherited stream.
    rng_ = 0x3039;
    const int pre_draw = demo_rng_pre_draw(name);
    for (int i = 0; i < pre_draw; ++i) {
        rng_ = rng_ * 0x015A4E35u + 1u;
    }
    // Do not let menu/pause inputs bleed into the first macro records.
    in_ = InputState{};
    latch1_ = false;
    latch2_ = false;
    if (records.empty()) {
        return false;
    }
    std::stable_sort(records.begin(), records.end(),
                     [](const MacroRecord& a, const MacroRecord& b) {
                         return a.time < b.time;
                     });
    macro_last_ = macro_last_tick(records);
    macro_ = std::move(records);
    macro_playing_ = true;
    return true;
}

void Engine::stop_macro() {
    macro_playing_ = false;
    macro_.clear();
    macro_pos_ = 0;
    macro_tick_ = 0;
    macro_last_ = 0;
    macro_held1_ = false;
    macro_held2_ = false;
    macro_key_ = 0;
    rng_ = 0x3039;  // 1415:05B2 also reseeds to 12345 on stop
    in_ = InputState{};
}

void Engine::apply_macro_input() {
    // 1415:093B: 3C72 is set to be3a at the first read and the loop increments
    // be3a before calling the reader, so a record's elapsed time since the
    // first frame is exactly be3a-3c72.  A record at time T is therefore due on
    // the update whose counter already equals T; the port's macro_tick_ is that
    // counter (0 on the first update), so compare directly.
    if (macro_pos_ < macro_.size() &&
        macro_[macro_pos_].time <= macro_tick_) {
        const MacroRecord& r = macro_[macro_pos_++];
        // A record only updates the fields named by its mask; the original
        // leaves the rest of the input state alone between records.
        if (r.mask & 0x01) {
            in_.h = r.h;
        }
        if (r.mask & 0x02) {
            in_.v = r.v;
        }
        if (r.mask & 0x04) {
            macro_held1_ = r.btn1;
        }
        if (r.mask & 0x08) {
            macro_held2_ = r.btn2;
        }
        if (r.mask & 0x10) {
            macro_key_ = r.key;
        }
    }
    // The macro player (1415:093B) feeds 3C7A/3C7E directly and never runs the
    // normal input poll, so the 3D9E/3DA0 edge latches do not gate recorded
    // buttons: a hold in the file stays held (the frog's long leaps depend on
    // this).  The latches are still tracked for the normal poller once the
    // macro ends.
    in_.btn1 = macro_held1_;
    in_.btn2 = macro_held2_;
    ++macro_tick_;
    if (macro_pos_ >= macro_.size() && macro_tick_ > macro_last_) {
        macro_playing_ = false;
        macro_key_ = 0;
        in_ = InputState{};
    }
}

// 22AB:1531 pending-string handler.  A CHECKPT copies its string into the
// pending buffer; the main loop consumes it at the top of the next iteration.
//   '*' music / '#' conditional load / '&' macro  -> audio/macro, not ported
//   '!'                                            -> end of level, back to the hub
//   bare filename                                  -> load that board
// The original restores the score (and level id) after the load; the port
// keeps the whole live header, which also preserves health.  Keys/weapons are
// dropped on exit unless the "retain items" enhancement is enabled.
void Engine::process_pending_warp() {
    if (pending_warp_.empty()) {
        return;
    }
    std::string cmd;
    cmd.swap(pending_warp_);
    const char c = cmd[0];
    if (c == '*' || c == '#' || c == '&') {
        if (c == '&') {
            // Ending / demo input script: play it back instead of changing
            // boards.  The ending boards use `&end1.mac` / `&end2.mac`.
            start_macro(cmd.substr(1));
        } else if (c == '*') {
            // Level / hub music: the app resolves the name against the data
            // directory and starts the CMF track.
            std::string name = cmd.substr(1);
            while (!name.empty() &&
                   (name.back() == ' ' || name.back() == '\r')) {
                name.pop_back();
            }
            // The hub's music checkpoint can be touched every tick (the
            // player is placed on it), so only report a change of track.
            if (!name.empty() && name != last_music_) {
                music_request_ = name;
                last_music_ = name;
            }
        }
        return;  // music / conditional / macro commands: no board change
    }

    const std::array<uint8_t, Board::kHeaderSize> saved = header_;
    const int level = level_id();
    const int exit_board_level = board_level_;
    std::string err;
    int loaded_level = 0;
    bool restored_hub = false;
    if (c == '!') {
        // FUN_22ab_1531 restores the board stashed in `temp` when a level is
        // entered.  Any board can be the stash, not just the hub map: Jill 1's
        // attract demo enters 0.dem/1.dem/2.dem from intro.jn1 and must come
        // back to the intro screen each time.  Keeping the board in memory
        // also preserves consumed entrances and other map changes.
        if (hub_valid_) {
            board_ = hub_backup_;
            map_ = hub_backup_.map;
            for (uint16_t& cell : map_) {
                cell &= 0x3FFF;
            }
            objects_ = hub_backup_.objects;
            has_player_ = !objects_.empty() &&
                          (objects_[0].kind == 0 || objects_[0].kind == 23);
            for (BoardObject& o : objects_) {
                o.prev_x = o.x;
                o.prev_y = o.y;
            }
            active_.clear();
            order_.clear();
            board_name_ = hub_name_;
            map_mode_ = hub_map_mode_;
            // The original keeps the level id that was active when the level
            // ended.  On the map that is the map's own id; on the demo's intro
            // board it stays the finished level's id (101/102/103), which is
            // what stops the entrance Jill is standing on from firing again.
            loaded_level = map_mode_ ? hub_level_ : level;
            restored_hub = true;
        } else if (!load_board(game_.map_board, err)) {
            std::fprintf(stderr, "warp %s: %s\n", game_.map_board.c_str(),
                         err.c_str());
            return;
        } else {
            loaded_level = level_id();
        }
    } else {
        // Leaving a board: stash it exactly as the original writes the current
        // board to its `temp` save before loading the destination.
        hub_backup_.map = map_;
        hub_backup_.header = header_;
        hub_backup_.objects = objects_;
        hub_map_mode_ = map_mode_;
        hub_name_ = board_name_;
        hub_valid_ = true;
        if (!load_board(cmd, err)) {
            std::fprintf(stderr, "warp %s: %s\n", cmd.c_str(), err.c_str());
            return;
        }
        // The destination's own level id comes from the CHECKPT that fired,
        // not from its file name: demo boards are named 0.dem/1.dem/2.dem but
        // run as levels 101/102/103 (and board 3's level-5 exit must still
        // report board level 3 on return).
        board_level_ = level;
        loaded_level = level_id();
    }
    // FUN_22AB_1531 saves only the score around the board change: health and
    // keys/weapons come from the incoming board's header, or from the `temp`
    // copy when `!` restores a board.  Gems are the exception: unspent gems
    // belong to Jill across levels.  Without `retain_items_`, every other
    // carried item is dropped when a level is left.
    std::array<uint8_t, 4> saved_score = {saved[0x26], saved[0x27],
                                          saved[0x28], saved[0x29]};
    if (retain_items_) {
        // Enhancement: keep the live inventory/health across the change.
        header_ = saved;
        if (!macro_playing_) {
            sync_gems_from_header();
        }
    } else if (macro_playing_) {
        // Recorded macros keep the shipped per-board inventory so playback
        // stays identical; load_board already synced `gems_` from the header.
        // A `!` return is the exception even during playback: intro.jn1's
        // gathered jump power-ups (item 9) must come back with the intro
        // board, otherwise the demo returns with the finished .DEM board's
        // items and the recorded jump arcs fall short.  Only feathers are
        // merged (the larger of the stashed and live counts); health, keys
        // and every other field keep the existing playback behaviour.
        if (c == '!' && restored_hub) {
            const auto count_item =
                [](const std::array<uint8_t, Board::kHeaderSize>& h, int id) {
                    const int n = h[4] | (h[5] << 8);
                    int count = 0;
                    for (int i = 0; i < n && i < 16; ++i) {
                        if ((h[6 + i * 2] | (h[7 + i * 2] << 8)) == id) {
                            ++count;
                        }
                    }
                    return count;
                };
            const int carried_feathers =
                std::max(count_item(hub_backup_.header, 9),
                         count_item(header_, 9));
            while (del_item(9)) {
            }
            for (int i = 0; i < carried_feathers; ++i) {
                add_item(9);
            }
        }
    } else if (c == '!') {
        // Leaving a level: the original restores the stashed `temp` board.
        // Health and keys come from that copy.  Items picked up inside the
        // finished level do not survive (only its gems do), but the items
        // the stashed board itself held - the level-3 entry key and the
        // feather power-up picked up on the world map - must come back
        // with it, or entering another level first would lose them.
        const int carried_gems = gems_;
        if (restored_hub) {
            header_ = hub_backup_.header;
            apply_gem_count(carried_gems);
            hub_backup_.header = header_;
        } else {
            header_[4] = 0;
            header_[5] = 0;
            for (int i = 0; i < kMaxInventory * 2; ++i) {
                header_[6 + i] = 0;
            }
            apply_gem_count(carried_gems);
        }
    }
    header_[0x26] = saved_score[0];
    header_[0x27] = saved_score[1];
    header_[0x28] = saved_score[2];
    header_[0x29] = saved_score[3];
    // Original FUN_22ab_1531: gems banked on the world map are NOT available
    // inside a level.  Entering one starts with an empty gem inventory, so the
    // level's own gem doors must be opened with gems found in that level.
    // Gems carried OUT of a finished level are applied above by the '!' path.
    // Recorded macros keep their shipped per-board inventory for determinism.
    if (c != '!' && !map_mode_ && !macro_playing_) {
        jill_paths::trace("warp: level entry clears %d map gems", gems_);
        apply_gem_count(0);
    }
    int active_level = level;
    int caption_level = active_level;
    if (c == '!') {
        active_level = loaded_level;
        // A level exit shows the world-map caption while the stashed board is
        // restored.  That is level 0 for the shipped maps; the attract demo's
        // intro board shows "JILL ENTERS / THE / JUNGLE MAP." the same way.
        caption_level = (restored_hub && !map_mode_) ? 0 : active_level;
    }
    header_[0] = static_cast<uint8_t>(active_level & 0xFF);
    header_[1] = static_cast<uint8_t>((active_level >> 8) & 0xFF);
    update_caption_for_level(caption_level);
    if (!map_mode_) {
        place_at_checkpoint(active_level);
        // Recorded demos leave a level through the original's blocking
        // "JILL ENTERS ..." card, which the port free-runs (the macro keeps
        // ticking under it).  A floating return checkpoint therefore leaves
        // the recorded walk short of the next entrance.  Drop the player onto
        // the floor below the checkpoint during playback so the recorded walk
        // starts from the ground, as the original does once the card clears.
        if (macro_playing_ && restored_hub && has_player_) {
            BoardObject& p = objects_[0];
            const int col0 = std::max(0, p.x >> 4);
            const int col1 = std::min(Board::kCols - 1, (p.x + p.w - 1) >> 4);
            int floor_row = Board::kRows;
            for (int row = (p.y + p.h) >> 4; row < Board::kRows; ++row) {
                bool solid = true;
                for (int c = col0; c <= col1 && solid; ++c) {
                    const uint16_t id =
                        static_cast<uint16_t>(map_[c * Board::kRows + row] & 0x3FFF);
                    solid = id < TileDefs::kCount &&
                            (tiles_.at(id).flags & 0x0007) == 0x0006;
                }
                if (solid) {
                    floor_row = row;
                    break;
                }
            }
            if (floor_row < Board::kRows) {
                const int ny = floor_row * 16 - p.h;
                if (ny > p.y) {
                    p.y = ny;
                    p.prev_y = ny;
                    spawn_y_ = ny;
                    cam_y_ = std::max(0, std::min(ny + 16 - sim_center_y(),
                                                  Board::kRows * 16 - sim_view_h()));
                    prev_cam_y_ = cam_y_;
                }
            }
        }
    } else if (has_player_) {
        // Returning to the hub normally restores the stashed board with Jill
        // standing at the entrance she used.  If there is no stashed hub
        // (started from a save/level select/demo), place her on the map
        // CHECKPT for the board she just left, not at the map's first object.
        bool placed = false;
        if (!restored_hub && exit_board_level != 0) {
            placed = place_at_checkpoint(exit_board_level);
        }
        if (!placed) {
            const BoardObject& p = objects_[0];
            spawn_x_ = p.x;
            spawn_y_ = p.y;
            cam_x_ = std::max(0, std::min(p.x + 8 - sim_center_x(),
                                         Board::kCols * 16 - sim_view_w()));
            cam_y_ = std::max(0, std::min(p.y + 16 - sim_center_y(),
                                         Board::kRows * 16 - sim_view_h()));
            prev_cam_x_ = cam_x_;
            prev_cam_y_ = cam_y_;
        }
    }

    if (c == '!') {
        // The entrance that led into the finished level is consumed, which is
        // also how the original marks it as completed on the hub board.
        for (int i = 1; i < static_cast<int>(objects_.size()); ++i) {
            const BoardObject& o = objects_[static_cast<size_t>(i)];
            if (o.kind == 12 && o.p13 == exit_board_level) {
                kill_obj(i);
                break;
            }
        }
        // Restoring the stashed hub bypasses load_board(), so the level track
        // would keep playing on the map.  Always re-request the hub track:
        // last_music_ can already name it (a demo save, a previous return)
        // while the audio device is still on the level's song.
        const std::string hub_music = first_board_music(objects_);
        jill_paths::trace("warp !: board=%s hub track=%s", board_name_.c_str(),
                          hub_music.c_str());
        if (!hub_music.empty()) {
            music_request_ = hub_music;
            last_music_ = hub_music;
        }
    }
    // Everything above (restored hub, consumed entrance, placed player) is the
    // status this board starts with.  Re-capture it for the respawn setting and
    // discard any checkpoint snapshot from the previous board.
    capture_level_snapshot();
}

// 26F4:04C7: after a board load, stand the player on the CHECKPT whose p13
// matches the active level id.  Normal Jill is placed 16 px above the flag and
// snapped to an 8-px column; TINY ignores the -16 adjustment.
bool Engine::place_at_checkpoint(int level) {
    if (!has_player_) {
        return false;
    }
    int idx = -1;
    for (int i = 1; i < static_cast<int>(objects_.size()); ++i) {
        const BoardObject& o = objects_[static_cast<size_t>(i)];
        if (o.kind == 12 && o.p13 == level) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        return false;
    }
    const BoardObject& cp = objects_[static_cast<size_t>(idx)];
    BoardObject& p = objects_[0];
    // Ending / demo boards (50.jn1, 20.jn2) put the macro trigger next to the
    // board's own start position.  The recording begins when Jill first
    // overlaps the trigger, so start her just left of it instead of snapping
    // to the flag and starting the script one tile late.
    const bool entrance_macro = !cp.text.empty() && cp.text[0] == '&';
    int x = p.x;
    int y = p.y;
    if (entrance_macro) {
        // Stand on the flag itself.  26F4:04C7 snaps every CHECKPT spawn to
        // `x &= ~7` and (for normal Jill) `y -= 0x10`, including the ending
        // macro entrances; the macro starts from there via pending_warp_.
        x = cp.x & ~7;
        y = cp.y - 16;
        p.x = x;
        p.y = y;
        p.dx = 0;
        p.dy = 0;
        p.prev_x = x;
        p.prev_y = y;
    } else {
        x = cp.x & ~7;
        y = cp.y;
        if (p.kind == 0x17) {
            // TINY is moved with moveobj() to the checkpoint's cached player
            // position in msg_checkpt() msg_touch (JOBJ.C:535-538), not to the
            // flag's own x/y.  Fall back to the flag only if never populated.
            if (cp.dx != 0 || cp.dy != 0) {
                x = cp.dx;
                y = cp.dy;
            }
        } else {
            y -= 0x10;
        }
        p.x = x;
        p.y = y;
        p.dx = 0;
        p.dy = 0;
        if (p.kind != 0x17) {
            p.state = 4;
            p.p11 = 0;
        }
        p.raise = 0;
        p.flags = 0;
        p.prev_x = p.x;
        p.prev_y = p.y;
    }
    spawn_x_ = x;
    spawn_y_ = y;
    // The entrance is the level's start position: keep it for "reset to level
    // start" even after a later CHECKPT moves the respawn point.
    level_spawn_x_ = x;
    level_spawn_y_ = y;
    cam_x_ = std::max(0, std::min(x + 8 - sim_center_x(),
                                  Board::kCols * 16 - sim_view_w()));
    cam_y_ = std::max(0, std::min(y + 16 - sim_center_y(),
                                  Board::kRows * 16 - sim_view_h()));
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    // A level can start on its macro checkpoint (50.jn1 / 20.jn2).  The
    // per-tick CHECKPT handler skips text when p13 == the active level, so
    // queue the entrance macro here instead; the next tick starts playback.
    if (!cp.text.empty() && cp.text[0] == '&') {
        pending_warp_ = cp.text;
    }
    return true;
}

std::string Engine::save_path(int slot) const {
    // A mod can override the profile's save stem so its slots do not collide
    // with the base game's (JillE uses `jillesave` instead of `jn1save`).
    const std::string prefix =
        !game_.save_prefix.empty()
            ? game_.save_prefix
            : (profile_ && profile_->save_prefix ? profile_->save_prefix : "");
    if (prefix.empty()) {
        return std::string();
    }
    return jill_paths::resolve(prefix + "." + std::to_string(slot));
}

void Engine::refresh_save_labels() {
    for (int i = 0; i < 6; ++i) {
        save_labels_[static_cast<size_t>(i)].clear();
        if (i >= save_slots()) {
            continue;
        }
        const std::string path = save_path(i);
        if (path.empty()) {
            continue;
        }
        Board b;
        std::string err;
        if (!b.load(path, err)) {
            continue;
        }
        const uint32_t score = static_cast<uint32_t>(b.header[0x26]) |
                               (static_cast<uint32_t>(b.header[0x27]) << 8) |
                               (static_cast<uint32_t>(b.header[0x28]) << 16) |
                               (static_cast<uint32_t>(b.header[0x29]) << 24);
        char buf[48];
        std::snprintf(buf, sizeof(buf), "LV %d  %lu", b.level_id(),
                      static_cast<unsigned long>(score));
        save_labels_[static_cast<size_t>(i)] = buf;
    }
}

const std::string& Engine::save_label(int slot) const {
    static const std::string empty;
    if (slot < 0 || slot >= 6) {
        return empty;
    }
    return save_labels_[static_cast<size_t>(slot)];
}

bool Engine::save_game(int slot, std::string& err) {
    const std::string path = save_path(slot);
    if (path.empty()) {
        err = "this game profile has no save prefix";
        return false;
    }
    if (slot < 0 || slot >= save_slots()) {
        err = "save slot out of range";
        return false;
    }
    Board b;
    b.map = map_;
    b.header = header_;
    b.objects = objects_;
    // A save made inside a level must also carry the hub board that was
    // stashed when the level was entered, or loading it and walking out of the
    // level reloads the hub from disk and every finished entrance reopens.
    // The block is version 2: flags, hub level/name, this board's name (a save
    // has no name field of its own) and the encoded hub board.
    {
        std::vector<uint8_t> payload;
        const bool have_hub = hub_valid_ && !map_mode_;
        payload.push_back(2);  // version
        payload.push_back(static_cast<uint8_t>((have_hub ? 1 : 0) |
                                               (hub_map_mode_ ? 2 : 0)));
        payload.push_back(static_cast<uint8_t>(hub_level_ & 0xFF));
        payload.push_back(static_cast<uint8_t>((hub_level_ >> 8) & 0xFF));
        auto push_name = [&payload](const std::string& s) {
            const size_t n = s.size() > 0xFFFF ? 0xFFFF : s.size();
            payload.push_back(static_cast<uint8_t>(n & 0xFF));
            payload.push_back(static_cast<uint8_t>((n >> 8) & 0xFF));
            payload.insert(payload.end(), s.begin(),
                           s.begin() + static_cast<long>(n));
        };
        push_name(have_hub ? hub_name_ : std::string());
        push_name(board_name_);
        std::vector<uint8_t> board_bytes;
        if (have_hub) {
            hub_backup_.encode(board_bytes);
        }
        const uint32_t bsz = static_cast<uint32_t>(board_bytes.size());
        payload.push_back(static_cast<uint8_t>(bsz & 0xFF));
        payload.push_back(static_cast<uint8_t>((bsz >> 8) & 0xFF));
        payload.push_back(static_cast<uint8_t>((bsz >> 16) & 0xFF));
        payload.push_back(static_cast<uint8_t>((bsz >> 24) & 0xFF));
        payload.insert(payload.end(), board_bytes.begin(), board_bytes.end());
        b.extra = std::move(payload);
    }
    if (!b.save(path, err)) {
        return false;
    }
    refresh_save_labels();
    put_bottom_msg("GAME SAVED");
    return true;
}

bool Engine::load_game(int slot, std::string& err) {
    const std::string path = save_path(slot);
    if (path.empty()) {
        err = "this game profile has no save prefix";
        return false;
    }
    Board b;
    if (!b.load(path, err)) {
        return false;
    }
    if (b.objects.empty()) {
        err = path + ": save has no objects";
        return false;
    }
    board_ = b;
    map_ = b.map;
    for (uint16_t& cell : map_) {
        cell &= 0x3FFF;
    }
    header_ = b.header;
    objects_ = b.objects;
    sync_gems_from_header();
    // A save does not record the board name; the hub is the only board whose
    // level id is 0 in the episodes with an overworld.  A maker overworld is
    // recognised by its TINY player object (a standard board record), so
    // saved custom maps keep their map behaviour too.
    map_mode_ = b.world_map() || (header_[0] | (header_[1] << 8)) == 0;
    hub_valid_ = false;
    hub_level_ = map_mode_ ? 0 : level_id();
    std::string save_board_name;
    if (!b.extra.empty()) {
        // Restore the hub board stashed when the level was entered, so the
        // world map keeps its finished entrances after a save/load, and pick up
        // the board name the save was made on.
        const uint8_t* p = b.extra.data();
        const size_t n = b.extra.size();
        size_t at = 0;
        auto take_u16 = [&](size_t& o) -> size_t {
            if (o + 2 > n) {
                return 0;
            }
            const size_t v = static_cast<size_t>(p[o] | (p[o + 1] << 8));
            o += 2;
            return v;
        };
        if (n >= 6 && p[0] == 2) {
            const bool have_hub = (p[1] & 1) != 0;
            const bool hmap = (p[1] & 2) != 0;
            const int hlevel = p[2] | (p[3] << 8);
            at = 4;
            const size_t hub_len = take_u16(at);
            if (hub_len <= 512 && at + hub_len <= n) {
                std::string hname(reinterpret_cast<const char*>(p + at),
                                  hub_len);
                at += hub_len;
                const size_t cur_len = take_u16(at);
                if (cur_len <= 512 && at + cur_len <= n) {
                    save_board_name.assign(
                        reinterpret_cast<const char*>(p + at), cur_len);
                    at += cur_len;
                    const uint32_t bsz =
                        at + 4 <= n ? (static_cast<uint32_t>(p[at]) |
                                       (static_cast<uint32_t>(p[at + 1]) << 8) |
                                       (static_cast<uint32_t>(p[at + 2]) << 16) |
                                       (static_cast<uint32_t>(p[at + 3]) << 24))
                                    : 0;
                    at += 4;
                    if (have_hub && bsz > 0 && at + bsz == n) {
                        Board hub;
                        std::string herr;
                        if (hub.decode(p + at, bsz, "save hub", herr)) {
                            hub_backup_ = std::move(hub);
                            hub_valid_ = true;
                            hub_map_mode_ = hmap;
                            hub_level_ = hlevel;
                            hub_name_ = hname;
                            if (hub_name_.empty() && hub_map_mode_) {
                                hub_name_ = game_.map_board;
                            }
                        } else {
                            jill_paths::trace("save hub: %s", herr.c_str());
                        }
                    }
                }
            }
        }
    }
    if (map_mode_) {
        hub_name_ = game_.map_board;
    }
    // A save stores the board contents and level id but not the board file
    // name.  Recover the name so Ctrl+R reloads the right board and the status
    // line reports it.
    if (map_mode_) {
        board_name_ = game_.map_board;
    } else {
        const int saved_level = header_[0] | (header_[1] << 8);
        for (const std::string& b : game_.boards) {
            int v = 0;
            if (numeric_stem(b, v) && v == saved_level) {
                board_name_ = b;
                break;
            }
        }
        // The numeric look-up misses demo boards and level overrides; the save
        // block records the name it was made on.
        if (!save_board_name.empty()) {
            board_name_ = save_board_name;
        }
    }
    if (!board_name_.empty() && !has_extension(board_name_)) {
        board_name_ += game_.board_ext;
    }
    // Restart the level's start track.  A save can be made anywhere on the
    // board, so waiting for the player to touch the `*track.ddt` checkpoint
    // would leave the previous (menu/level) track playing.  Select by level id
    // so a multi-level board (6.jn1, 1.jn1) starts the right song.
    music_request_ = board_music(objects_, level_id());
    last_music_ = music_request_;
    jill_paths::trace("save load: board=%s track=%s hub=%d", board_name_.c_str(),
                      music_request_.c_str(), hub_valid_ ? 1 : 0);
    has_player_ = objects_[0].kind == 0 || objects_[0].kind == 23;
    for (BoardObject& o : objects_) {
        o.prev_x = o.x;
        o.prev_y = o.y;
    }
    objects_.reserve(std::max<size_t>(
        static_cast<size_t>(kObjectLimit), objects_.size()));
    active_.clear();
    order_.clear();
    frame_ = 0;
    pending_warp_.clear();
    caption_.clear();
    caption_ttl_ = 0;
    caption_hold_ = 0;
    caption_shown_ = 0;
    msg_text_.clear();
    msg_ttl_ = 0;
    page_open_ = false;
    spawn_x_ = has_player_ ? objects_[0].x : 0;
    spawn_y_ = has_player_ ? objects_[0].y : 0;
    cam_x_ = std::max(0, std::min(spawn_x_ + 8 - sim_center_x(),
                                  Board::kCols * 16 - sim_view_w()));
    cam_y_ = std::max(0, std::min(spawn_y_ + 16 - sim_center_y(),
                                  Board::kRows * 16 - sim_view_h()));
    if (!has_player_) {
        cam_x_ = 0;
        cam_y_ = 0;
    }
    prev_cam_x_ = cam_x_;
    prev_cam_y_ = cam_y_;
    capture_level_snapshot();
    put_bottom_msg("GAME RESTORED");
    return true;
}

uint32_t Engine::score() const {
    return static_cast<uint32_t>(header_[0x26]) |
           (static_cast<uint32_t>(header_[0x27]) << 8) |
           (static_cast<uint32_t>(header_[0x28]) << 16) |
           (static_cast<uint32_t>(header_[0x29]) << 24);
}

std::string Engine::status() const {
    char buf[200];
    std::snprintf(buf, sizeof(buf),
                  "%s %s  lvl=%d  hp=%d  inv=%d  objs=%d  score=%u  cam=%d,%d%s",
                  game_.id.empty() ? profile_->id : game_.id.c_str(),
                  board_name_.c_str(), level_id(), health(),
                  header_[4] | (header_[5] << 8),
                  static_cast<int>(objects_.size()),
                  static_cast<unsigned>(score()), cam_x_, cam_y_,
                  invincible_ ? "  INV" : "");
    return buf;
}

void Engine::sound(int priority, int id) {
    // Bounded: a busy collision tick must not grow the queue without limit.
    if (sound_queue_.size() >= 64) {
        return;
    }
    sound_queue_.push_back(static_cast<uint16_t>(
        ((priority & 0xFF) << 8) | (id & 0xFF)));
}

std::vector<uint16_t> Engine::take_sound_requests() {
    std::vector<uint16_t> out;
    out.swap(sound_queue_);
    return out;
}
