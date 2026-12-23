#include "studio.h"

#include <SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#endif

#include "config.h"
#include "platform_paths.h"
#include "profile.h"

namespace fs = std::filesystem;
namespace ja = jill_assets;

namespace jill_studio {

std::string config_directory(const char* argv0) {
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    if (!ec && fs::exists(cwd / "jill.ini", ec)) {
        return cwd.string();
    }
    fs::path exe_dir;
#ifdef _WIN32
    char buf[MAX_PATH];
    const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        exe_dir = fs::path(std::string(buf, n)).parent_path();
    }
#endif
    if (exe_dir.empty() && argv0 && *argv0) {
        exe_dir = fs::absolute(argv0, ec).parent_path();
    }
    if (!exe_dir.empty()) {
        fs::path p = exe_dir;
        for (int i = 0; i < 5; ++i) {
            if (fs::exists(p / "jill.ini", ec)) {
                return p.string();
            }
            if (!p.has_parent_path()) {
                break;
            }
            const fs::path parent = p.parent_path();
            if (parent == p) {
                break;
            }
            p = parent;
        }
    }
    return {};
}

void usage() {
    std::printf(
        "jill_studio - combined Jill asset import/export tool with JILL MAKER\n"
        "\n"
        "  --game ID        episode manifest id (jill1, jill2, jill3, onesimus)\n"
        "  --board NAME     board to open (default: the episode's first board)\n"
        "  --data DIR       override the episode's asset directory\n"
        "  --games DIR      *.game manifests (default: games)\n"
        "  --profiles DIR   *.profile engine data (default: profiles)\n"
        "  --out DIR        default import/export folder\n"
        "  --jill-exe FILE  built port jill.exe used to render CMF music\n"
        "  --scale N        integer window scale (default 3)\n"
        "  --widescreen     wider board view (432 px; from jill.ini [video])\n"
        "  --music-seconds N  length of exported music WAVs (default 60)\n"
        "  --selftest       no window: exercise the asset import/export I/O\n"
        "  --help\n");
}

}  // namespace jill_studio

namespace {

std::string join_path(const std::string& dir, const std::string& name) {
    if (name.empty()) {
        return dir;
    }
    if (name.find(':') != std::string::npos || name[0] == '/' ||
        name[0] == '\\') {
        return name;
    }
    return dir + "/" + name;
}

std::string find_file_case(const std::string& dir, const std::string& name) {
    const std::string exact = join_path(dir, name);
    std::error_code ec;
    if (fs::exists(exact, ec)) {
        return exact;
    }
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->path().filename().string() == name) {
            return it->path().string();
        }
    }
    return exact;
}

}  // namespace

Studio::~Studio() {
    if (overlay_tex_) {
        SDL_DestroyTexture(overlay_tex_);
    }
    if (menu_tex_) {
        SDL_DestroyTexture(menu_tex_);
    }
    if (game_tex_) {
        SDL_DestroyTexture(game_tex_);
    }
    if (renderer_) {
        SDL_DestroyRenderer(renderer_);
    }
    if (window_) {
        SDL_DestroyWindow(window_);
    }
}

const std::vector<Studio::Command>& Studio::commands() {
    static const std::vector<Command> list = {
        {Action::ExportBoardPng, "Export board render PNG", false, true,
         "", "board.png"},
        {Action::ImportBoardPng, "Import board render PNG", false, true,
         "", "board.png"},
        {Action::ExportTile, "Export one tile PNG", true, true, "0",
         "tile.png"},
        {Action::ImportTile, "Import one tile PNG", true, true, "0",
         "tile.png"},
        {Action::ExportSpriteFrame, "Export sprite frame PNG", true, true,
         "24", "sprite.png"},
        {Action::ImportSpriteFrame, "Import sprite frame PNG", true, true,
         "24", "sprite.png"},
        {Action::ExportPalette, "Export entry palette (.pal/.gpl/.act)", true,
         true, "24", "palette.pal"},
        {Action::ImportPalette, "Import entry palette", true, true, "24",
         "palette.pal"},
        {Action::ExportSfx, "Export SFX slot to WAV", true, true, "0",
         "sfx.wav"},
        {Action::ImportSfx, "Import WAV into SFX slot", true, true, "0",
         "sfx.wav"},
        {Action::ExportPages, "Export all text pages", false, true, "",
         "text_pages"},
        {Action::ImportPage, "Import text page from .txt", true, true, "0",
         "page.txt"},
        {Action::ExportPortrait, "Export portrait PNG", false, true, "",
         "portrait.png"},
        {Action::ImportPortrait, "Import portrait PNG", false, true, "",
         "portrait.png"},
        {Action::ExportFont, "Export font sheet + glyphs", false, true, "",
         "fonts"},
        {Action::ImportFont, "Import font sheet", false, true, "",
         "fonts/main.png"},
        {Action::ExportMusic, "Export all music to WAV", false, true, "",
         "music"},
        {Action::ExportPack, "Export full reference pack", false, true, "",
         "pack"},
        {Action::SaveBoard, "Save board (F2)", false, false, "", ""},
        {Action::Help, "Help / controls", false, false, "", ""},
    };
    return list;
}

const Studio::Command* Studio::find_command(Action a) {
    for (const Command& c : commands()) {
        if (c.action == a) {
            return &c;
        }
    }
    return nullptr;
}

bool Studio::init(const StudioOptions& opt, std::string& err) {
    opt_ = opt;
    // jill.ini supplies the same asset paths as the game.
    IniFile ini;
    std::string ini_err;
    if (ini.load(jill_paths::resolve("jill.ini"), ini_err)) {
        opt_.games_dir = ini.get("paths", "games", opt_.games_dir);
        opt_.profiles_dir = ini.get("paths", "profiles", opt_.profiles_dir);
        opt_.out_dir = ini.get("paths", "studio_out", opt_.out_dir);
        opt_.widescreen = ini.get_bool("video", "widescreen", opt_.widescreen);
    }
    // The studio shares the engine's runtime framebuffer width.  Do this
    // before opening a board so every framebuffer uses the same geometry.
    Framebuffer::set_width(opt_.widescreen ? 432 : 320);
    fb_.resize();
    menu_fb_.resize();
    overlay_fb_.resize();
    if (!load_games(err)) {
        return false;
    }
    if (!select_game(opt_.game, err)) {
        return false;
    }
    find_asset_paths();
    {
        std::string font_err;
        if (!font_.load(sha_path_, font_err)) {
            std::fprintf(stderr, "studio font: %s\n", font_err.c_str());
        }
    }
    if (!open_board(opt_.board.empty() ? games_[game_index_].first_board
                                       : opt_.board,
                    err)) {
        return false;
    }
    if (opt_.jill_exe.empty()) {
        opt_.jill_exe = find_jill_exe();
    }
    if (opt_.selftest) {
        return true;  // no window: run() will exercise the asset I/O
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_AUDIO) != 0) {
        err = std::string("SDL_Init: ") + SDL_GetError();
        return false;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    const int scale = std::max(1, opt_.window_scale);
    const int w = Framebuffer::W * scale;
    const int h = (12 + Framebuffer::H) * scale;
    window_ = SDL_CreateWindow("Jill-EX Asset Studio", SDL_WINDOWPOS_CENTERED,
                               SDL_WINDOWPOS_CENTERED, w, h,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!window_) {
        err = std::string("SDL_CreateWindow: ") + SDL_GetError();
        return false;
    }
    SDL_SetWindowMinimumSize(window_, Framebuffer::W, 12 + Framebuffer::H);
    sync_maker_viewport();  // window is up: expand the maker tile view to fit
    renderer_ = SDL_CreateRenderer(
        window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer_) {
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED);
    }
    if (!renderer_) {
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer_) {
        err = std::string("SDL_CreateRenderer: ") + SDL_GetError();
        return false;
    }
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);
    auto make_tex = [&](const char* what) -> SDL_Texture* {
        SDL_Texture* t = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888,
                                          SDL_TEXTUREACCESS_STREAMING,
                                          Framebuffer::W, Framebuffer::H);
        if (!t) {
            err = std::string("SDL_CreateTexture(") + what + "): " +
                  SDL_GetError();
        } else {
            SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
        }
        return t;
    };
    game_tex_ = make_tex("game");
    menu_tex_ = make_tex("menu");
    overlay_tex_ = make_tex("overlay");
    if (!game_tex_ || !menu_tex_ || !overlay_tex_) {
        return false;
    }
    screen_ = Screen::Menu;
    menu_ = Menu::Main;
    menu_sel_ = 0;
    build_menu_rows();
    say("JILL MAKER  /  RESOURCE MANAGER  /  EXIT");
    return true;
}

bool Studio::load_games(std::string& err) {
    std::string profile_err;
    load_profile_dir(jill_paths::resolve(opt_.profiles_dir), profile_err);
    if (!profile_err.empty()) {
        std::fprintf(stderr, "profiles: %s\n", profile_err.c_str());
    }
    std::string game_err;
    games_ = load_game_list(jill_paths::resolve(opt_.games_dir), game_err);
    if (games_.empty()) {
        err = game_err.empty() ? "no game manifests found" : game_err;
        return false;
    }
    IniFile ini;
    std::string ini_err;
    const bool have_ini = ini.load(jill_paths::resolve("jill.ini"), ini_err);
    for (GameDef& g : games_) {
        g.data_dir = jill_paths::resolve(g.data_dir);
        g.palette = jill_paths::resolve(g.palette);
        // The manifests carry a placeholder relative data dir; jill.ini
        // [paths] is what points at the installed game, exactly as in the
        // game and the demo studio.
        if (have_ini) {
            const std::string data = ini.get("paths", g.id);
            if (!data.empty()) {
                g.data_dir = jill_paths::resolve(data);
            }
        }
        if (!opt_.data_dir.empty()) {
            g.data_dir = jill_paths::resolve(opt_.data_dir);
        }
    }
    return true;
}

bool Studio::select_game(const std::string& id, std::string& err) {
    game_index_ = 0;
    if (!id.empty()) {
        for (size_t i = 0; i < games_.size(); ++i) {
            if (games_[i].id == id) {
                game_index_ = static_cast<int>(i);
                break;
            }
        }
    }
    const GameDef& g = games_[static_cast<size_t>(game_index_)];
    std::unique_ptr<Engine> fresh(new Engine());
    if (!fresh->init(g, err)) {
        err = g.id + ": " + err;
        return false;
    }
    engine_ = std::move(fresh);
    ja::load_palette_file(g.palette, palette_);
    build_argb();
    return true;
}

void Studio::build_argb() {
    for (int i = 0; i < 256; ++i) {
        argb_[i] = 0xFF000000u |
                   (static_cast<uint32_t>(palette_[i * 3 + 0]) << 16) |
                   (static_cast<uint32_t>(palette_[i * 3 + 1]) << 8) |
                   static_cast<uint32_t>(palette_[i * 3 + 2]);
    }
}

void Studio::find_asset_paths() {
    const GameDef& g = games_[static_cast<size_t>(game_index_)];
    sha_path_ = find_file_case(g.data_dir, g.shape_file);
    dma_path_ = find_file_case(g.data_dir, g.tile_defs);
    std::string vcl = g.pages_file;
    if (vcl.empty()) {
        std::error_code ec;
        for (fs::directory_iterator it(g.data_dir, ec), end; !ec && it != end;
             it.increment(ec)) {
            const std::string name = it->path().filename().string();
            std::string low = name;
            std::transform(low.begin(), low.end(), low.begin(),
                           [](unsigned char c) { return std::tolower(c); });
            if (low.size() > 4 && low.substr(low.size() - 4) == ".vcl") {
                vcl = name;
                break;
            }
        }
    }
    vcl_path_ = find_file_case(g.data_dir, vcl);
}

std::string Studio::find_jill_exe() const {
    const char* candidates[] = {
        "port/build/Release/jill.exe",
        "port/build/Debug/jill.exe",
        "port/build/jill.exe",
        "jill.exe",
    };
    for (const char* c : candidates) {
        const std::string p = jill_paths::resolve(c);
        std::error_code ec;
        if (fs::exists(p, ec)) {
            return fs::absolute(p, ec).string();
        }
    }
    return {};
}

bool Studio::open_board(const std::string& name, std::string& err) {
    const GameDef& g = games_[static_cast<size_t>(game_index_)];
    std::string file = name;
    if (fs::path(file).extension().empty()) {
        file += g.board_ext;
    }
    board_path_ = find_file_case(g.data_dir, file);
    if (!engine_->load_board_file(board_path_, err, -1)) {
        return false;
    }
    if (!editor_.open(*engine_, fs::path(file).stem().string(), err)) {
        return false;
    }
    return true;
}

bool Studio::new_board(bool world_map, std::string& err) {
    editor_.close();
    if (!select_game(games_[static_cast<size_t>(pending_episode_)].id, err)) {
        return false;
    }
    find_asset_paths();
    if (!editor_.open(*engine_, "", err)) {
        return false;
    }
    if (!editor_.new_level(*engine_, err,
                           world_map ? LevelEditor::MapStyle::Overworld
                                     : LevelEditor::MapStyle::None)) {
        return false;
    }
    board_path_ = editor_.current_save_path();
    return true;
}

void Studio::say(const std::string& text, uint8_t colour) {
    status_ = text;
    if (text.size() > 66) {
        status_ = text.substr(0, 66);
    }
    (void)colour;
}

void Studio::layout(int& ui_scale, int& maker_scale, int& off_x,
                    int& off_y) const {
    int ww = 0;
    int wh = 0;
    if (window_) {
        SDL_GetWindowSize(window_, &ww, &wh);
    }
    if (ww < 1) {
        ww = 320 * opt_.window_scale;
    }
    if (wh < 1) {
        wh = 212 * opt_.window_scale;
    }
    // Allow the logical canvas (and therefore the maker view) to grow with a
    // maximised window.  The old cap of 4 pinned large windows to a 320-wide
    // maker at 1x; 2 keeps text legible while doubling the view on 1080p.
    ui_scale = 2;
    const int cw = std::max(320, ww / ui_scale);
    const int ch = std::max(200, wh / ui_scale);
    maker_scale = std::max(1, std::min(cw / Framebuffer::W,
                                       ch / Framebuffer::H));
    off_x = (cw - Framebuffer::W * maker_scale) / 2;
    off_y = (ch - Framebuffer::H * maker_scale) / 2;
}

void Studio::ensure_window_fits() {
    // Nothing to resize on init: the window is created at the exact size.
}

void Studio::sync_maker_viewport() {
    int ww = 0;
    int wh = 0;
    if (window_) {
        SDL_GetWindowSize(window_, &ww, &wh);
    }
    if (ww < 1) {
        ww = 320 * opt_.window_scale;
    }
    if (wh < 1) {
        wh = (12 + 200) * opt_.window_scale;
    }
    // The maker is drawn onto the logical canvas (ww/2 x wh/2 at ui_scale 2).
    // A standalone editor has no mode-13h width or widescreen-multiple limit:
    // use the full canvas with no upper cap, so any window size reveals the
    // matching number of tile columns and rows.  The game never calls
    // set_size(), so its 320x200 page and HUD are untouched.
    const int target_w = std::max(320, ww / 2);
    const int target_h = std::max(200, wh / 2);
    if (Framebuffer::W == target_w && Framebuffer::H == target_h) {
        return;
    }
    Framebuffer::set_size(target_w, target_h);
    fb_.resize();
    overlay_fb_.resize();
    editor_.clamp_to_viewport();
    char buf[96];
    std::snprintf(buf, sizeof(buf), "MAKER VIEW %dx%d px (%dx%d tiles)",
                  target_w, target_h, target_w / 16, target_h / 16);
    say(buf);
}

void Studio::upload(SDL_Texture* tex, const Framebuffer& fb) const {
    if (!tex) {
        return;
    }
    void* pixels = nullptr;
    int pitch = 0;
    if (SDL_LockTexture(tex, nullptr, &pixels, &pitch) != 0) {
        return;
    }
    uint8_t* dst = static_cast<uint8_t*>(pixels);
    for (int y = 0; y < Framebuffer::H; ++y) {
        uint32_t* row = reinterpret_cast<uint32_t*>(dst + y * pitch);
        for (int x = 0; x < Framebuffer::W; ++x) {
            const uint8_t i = fb.px[static_cast<size_t>(y) * Framebuffer::W + x];
            row[x] = argb_[i];
        }
    }
    SDL_UnlockTexture(tex);
}

void Studio::draw_menu(StudioCanvas& canvas) {
    const int ts = canvas.text_scale();
    canvas.fill_rect(0, 0, canvas.width(), 12 * ts, 0);
    canvas.fill_rect(0, 12 * ts - 1, canvas.width(), 1, 8);
    const GameDef& g = games_[static_cast<size_t>(game_index_)];
    char left[160];
    std::snprintf(left, sizeof(left), "JILL STUDIO  %s  %s", g.id.c_str(),
                  board_path_.empty()
                      ? ""
                      : fs::path(board_path_).stem().string().c_str());
    const std::string line = status_.empty() ? std::string(left) : status_;
    canvas.draw_text(2 * ts, 2 * ts, 15, line.c_str());
    const char* hint = "F1 MENU";
    canvas.draw_text(canvas.width() - 2 - 8 * 7 * ts, 2 * ts, 10, hint);
}

ResourceContext Studio::resource_context() const {
    ResourceContext ctx;
    ctx.game_id = games_[static_cast<size_t>(game_index_)].id;
    ctx.data_dir = games_[static_cast<size_t>(game_index_)].data_dir;
    ctx.sha_path = sha_path_;
    ctx.dma_path = dma_path_;
    ctx.vcl_path = vcl_path_;
    ctx.out_dir = opt_.out_dir;
    ctx.jill_exe = opt_.jill_exe;
    ctx.music_seconds = opt_.music_seconds;
    std::memcpy(ctx.palette, palette_, sizeof(ctx.palette));
    return ctx;
}

void Studio::open_resource_manager() {
    resources_.set_context(resource_context());
    resources_.rebuild(*engine_);
    menu_ = Menu::None;
    screen_ = Screen::Resource;
    say("RESOURCE MANAGER");
}

namespace {
int clamp_menu_index(int v, int count);
}  // namespace

void Studio::draw_main_menu(StudioCanvas& canvas) {
    const int ts = canvas.text_scale();
    canvas.clear();
    const char* heading = menu_ == Menu::Episode   ? "SELECT EPISODE"
                          : menu_ == Menu::Board  ? "SELECT BOARD"
                          : menu_ == Menu::Options ? "OPTIONS - WINDOW SIZE"
                                                   : "MAIN MENU";
    canvas.draw_text(4 * ts, 4 * ts, 15, "JILL STUDIO");
    canvas.draw_text(4 * ts, 16 * ts, 10, heading);
    if (menu_rows_.empty()) {
        build_menu_rows();
    }
    // Scroll the list so the selected row stays visible when there are more
    // entries than fit above the bottom hint.
    const int count = static_cast<int>(menu_rows_.size());
    const int first_y = 36 * ts;
    const int avail = canvas.height() - 20 * ts;
    const int shown = std::min(10, std::max(1, (avail - first_y) / (14 * ts)));
    const int start = clamp_menu_index(menu_sel_ - shown + 1,
                                       std::max(0, count - shown));
    for (int i = start; i < count && i < start + shown; ++i) {
        char line[128];
        std::snprintf(line, sizeof(line), "%c %s",
                      i == menu_sel_ ? '>' : ' ',
                      menu_rows_[static_cast<size_t>(i)].c_str());
        canvas.draw_text(12 * ts, (36 + (i - start) * 14) * ts,
                         i == menu_sel_ ? 15 : 7, line);
    }
    canvas.draw_text(4 * ts, canvas.height() - 14 * ts, 7,
                     "UP/DOWN SELECT  ENTER CHOOSE  ESC BACK");
}

namespace {

int clamp_menu_index(int v, int count) {
    if (count <= 0) {
        return 0;
    }
    return v < 0 ? 0 : (v >= count ? count - 1 : v);
}

}  // namespace

void Studio::build_menu_rows() {
    menu_rows_.clear();
    switch (menu_) {
        case Menu::Main:
            menu_rows_ = {"JILL MAKER", "RESOURCE MANAGER", "OPTIONS", "EXIT"};
            break;
        case Menu::Options:
            menu_rows_ = {"SMALL  640x424", "MEDIUM 960x636",
                          "LARGE  1280x848", "FILL DISPLAY", "BACK"};
            break;
        case Menu::Episode:
            for (const GameDef& g : games_) {
                menu_rows_.push_back(g.id + "  " + g.title);
            }
            break;
        case Menu::Board: {
            menu_rows_.push_back("NEW LEVEL");
            menu_rows_.push_back("NEW MAP");
            const GameDef& g = games_[static_cast<size_t>(
                clamp_menu_index(pending_episode_,
                                 static_cast<int>(games_.size())))];
            for (const std::string& path : board_files_for(g)) {
                menu_rows_.push_back(fs::path(path).stem().string());
            }
            break;
        }
        case Menu::None:
            break;
    }
    menu_sel_ = clamp_menu_index(menu_sel_, static_cast<int>(menu_rows_.size()));
}

void Studio::activate_menu(int index) {
    if (index < 0 || index >= static_cast<int>(menu_rows_.size())) {
        return;
    }
    switch (menu_) {
        case Menu::Main:
            if (index == 0) {
                // The maker starts through the same episode/board flow as the
                // game's front end.
                menu_ = Menu::Episode;
                pending_episode_ = game_index_;
                menu_sel_ = game_index_;
                build_menu_rows();
            } else if (index == 1) {
                open_resource_manager();
            } else if (index == 2) {
                menu_ = Menu::Options;
                menu_sel_ = 0;
                build_menu_rows();
            } else {
                running_ = false;
                menu_ = Menu::None;
            }
            break;
        case Menu::Options: {
            auto apply_size = [&](int w, int h) {
                if (window_) {
                    SDL_SetWindowSize(window_, w, h);
                    SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED,
                                          SDL_WINDOWPOS_CENTERED);
                }
                sync_maker_viewport();
                char buf[64];
                std::snprintf(buf, sizeof(buf), "WINDOW %dx%d", w, h);
                say(buf);
            };
            if (index == 0) {
                apply_size(640, 424);
            } else if (index == 1) {
                apply_size(960, 636);
            } else if (index == 2) {
                apply_size(1280, 848);
            } else if (index == 3) {
                SDL_DisplayMode dm;
                if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.w > 0 &&
                    dm.h > 0) {
                    apply_size(dm.w - 40, dm.h - 80);
                }
            } else {
                menu_ = Menu::Main;
                menu_sel_ = 2;
                build_menu_rows();
            }
            break;
        }
        case Menu::Episode:
            pending_episode_ = index;
            menu_ = Menu::Board;
            menu_sel_ = 0;
            build_menu_rows();
            break;
        case Menu::Board: {
            std::string err;
            if (index == 0 || index == 1) {
                const bool world_map = index == 1;
                if (!new_board(world_map, err)) {
                    say(err, 12);
                    break;
                }
                menu_ = Menu::None;
                screen_ = Screen::Maker;
                say(std::string("NEW ") + (world_map ? "MAP" : "LEVEL") +
                        "  " + fs::path(board_path_).stem().string(),
                    15);
                break;
            }
            const std::string name = menu_rows_[static_cast<size_t>(index)];
            editor_.close();
            if (!select_game(games_[static_cast<size_t>(pending_episode_)].id,
                             err)) {
                say(err, 12);
                break;
            }
            find_asset_paths();
            if (!open_board(name, err)) {
                say(err, 12);
                break;
            }
            menu_ = Menu::None;
            screen_ = Screen::Maker;
            say("EPISODE " + games_[static_cast<size_t>(game_index_)].id +
                    "  BOARD " + name,
                15);
            break;
        }
        case Menu::None:
            break;
    }
}

void Studio::draw_overlay() {
    overlay_fb_.clear(0);
    if (!engine_) {
        return;
    }
    if (prompt_.open) {
        overlay_rect_ = {20, 40, 280, 80};
        overlay_fb_.fill_rect(20, 40, 280, 80, 0);
        overlay_fb_.fill_rect(20, 40, 280, 1, 8);
        overlay_fb_.fill_rect(20, 119, 280, 1, 8);
        engine_->draw_text(overlay_fb_, 26, 46, 15, prompt_.title.c_str());
        char a[96];
        std::snprintf(a, sizeof(a), "INDEX (Tab): %s", prompt_.index.c_str());
        char b[96];
        std::snprintf(b, sizeof(b), "PATH  (Tab): %s", prompt_.path.c_str());
        engine_->draw_text(overlay_fb_, 26, 62,
                           prompt_.field == 0 ? 15 : 8, a);
        engine_->draw_text(overlay_fb_, 26, 80,
                           prompt_.field == 1 ? 15 : 8, b);
        engine_->draw_text(overlay_fb_, 26, 100, 7,
                           "ENTER RUN   ESC CANCEL");
        return;
    }
    if (menu_ == Menu::None) {
        return;
    }
    if (menu_rows_.empty()) {
        build_menu_rows();
    }
    constexpr int kRows = 10;
    constexpr int kW = 220;
    const int shown = std::min(static_cast<int>(menu_rows_.size()), kRows);
    overlay_rect_ = {4, 4, kW, shown * 9 + 20};
    overlay_fb_.fill_rect(4, 4, kW, overlay_rect_.h, 0);
    overlay_fb_.fill_rect(4, 4, kW, 1, 8);
    overlay_fb_.fill_rect(4, 4 + overlay_rect_.h - 1, kW, 1, 8);
    const char* title = menu_ == Menu::Episode ? "SELECT EPISODE"
                        : menu_ == Menu::Options ? "OPTIONS - WINDOW SIZE"
                                                 : "SELECT BOARD";
    engine_->draw_text(overlay_fb_, 8, 6, 15, title);
    const int first =
        clamp_menu_index(menu_sel_ - 6,
                         std::max(0, static_cast<int>(menu_rows_.size()) -
                                         shown));
    for (int i = 0; i < shown; ++i) {
        const int row = first + i;
        char line[64];
        std::snprintf(line, sizeof(line), "%c %s",
                      row == menu_sel_ ? '>' : ' ',
                      menu_rows_[static_cast<size_t>(row)].c_str());
        engine_->draw_text(overlay_fb_, 8, 17 + i * 9,
                           row == menu_sel_ ? 15 : 7, line);
    }
}

void Studio::present() {
    // Keep the maker framebuffer in step with the window every frame.  Relying
    // only on SDL resize events left the board at the original 200 lines after
    // some resizes, with the rest of the window black.
    if (window_) {
        sync_maker_viewport();
    }
    int ui = 1;
    int maker = 1;
    int ox = 0;
    int oy = 0;
    layout(ui, maker, ox, oy);
    ui_scale_ = ui;
    maker_scale_ = maker;
    maker_x_ = ox;
    maker_y_ = oy;

    int ww = 0;
    int wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    const int cw = std::max(320, ww / ui);
    const int ch = std::max(200, wh / ui);
    if (canvas_.width() != cw || canvas_.height() != ch) {
        canvas_.resize(cw, ch);
        canvas_.set_palette(palette_);
        canvas_.set_text_scale(1);  // texture scaling provides the ui_scale zoom
        canvas_.set_font(font_);
    }

    if (screen_ == Screen::Resource) {
        resources_.render(canvas_, *engine_);
    } else if (screen_ == Screen::Maker) {
        canvas_.clear();
        canvas_.blit_indexed(fb_.px.data(), Framebuffer::W, Framebuffer::H,
                             ox, oy, maker);
        if (menu_ != Menu::None || prompt_.open) {
            draw_overlay();
            const SDL_Rect p = overlay_rect_;
            canvas_.blit_indexed_rect(
                overlay_fb_.px.data(), Framebuffer::W,
                p.x, p.y, p.w, p.h,
                ox + p.x * maker, oy + p.y * maker, maker);
        }
    } else {
        draw_main_menu(canvas_);
    }

    if (!game_tex_ || tex_w_ != cw || tex_h_ != ch) {
        if (game_tex_) {
            SDL_DestroyTexture(game_tex_);
        }
        game_tex_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_STREAMING, cw, ch);
        if (!game_tex_) {
            return;
        }
        SDL_SetTextureScaleMode(game_tex_, SDL_ScaleModeNearest);
        tex_w_ = cw;
        tex_h_ = ch;
    }
    void* pixels = nullptr;
    int pitch = 0;
    if (SDL_LockTexture(game_tex_, nullptr, &pixels, &pitch) == 0) {
        const auto& src = canvas_.pixels();
        for (int y = 0; y < ch; ++y) {
            std::memcpy(static_cast<uint8_t*>(pixels) + y * pitch,
                        src.data() + static_cast<size_t>(y) * cw,
                        static_cast<size_t>(cw) * sizeof(uint32_t));
        }
        SDL_UnlockTexture(game_tex_);
    }
    const SDL_Rect whole = {0, 0, ww, wh};
    SDL_RenderCopy(renderer_, game_tex_, nullptr, &whole);
    SDL_RenderPresent(renderer_);
}

void Studio::convert_frame_coords(int x, int y, int& fx, int& fy,
                                  bool& inside) const {
    int ui = 1;
    int maker = 1;
    int ox = 0;
    int oy = 0;
    layout(ui, maker, ox, oy);
    int ww = 0;
    int wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    inside = x >= 0 && y >= 0 && x < ww && y < wh;
    if (screen_ == Screen::Maker) {
        const int cx = x / ui;
        const int cy = y / ui;
        fx = (cx - ox) / maker;
        fy = (cy - oy) / maker;
        inside = inside && cx >= ox && cy >= oy &&
                 cx < ox + Framebuffer::W * maker &&
                 cy < oy + Framebuffer::H * maker;
    } else {
        fx = x / ui;
        fy = y / ui;
    }
}

void Studio::handle_editor_key(const SDL_Event& ev) {
    if (ev.type != SDL_KEYDOWN) {
        return;
    }
    const SDL_Scancode sc = ev.key.keysym.scancode;
    const bool arrow = sc == SDL_SCANCODE_UP || sc == SDL_SCANCODE_DOWN ||
                       sc == SDL_SCANCODE_LEFT || sc == SDL_SCANCODE_RIGHT;
    if (ev.key.repeat && !arrow) {
        return;
    }
    LevelEditor::Key key = LevelEditor::Key::None;
    switch (sc) {
        case SDL_SCANCODE_ESCAPE: key = LevelEditor::Key::Escape; break;
        case SDL_SCANCODE_UP: key = LevelEditor::Key::Up; break;
        case SDL_SCANCODE_DOWN: key = LevelEditor::Key::Down; break;
        case SDL_SCANCODE_LEFT: key = LevelEditor::Key::Left; break;
        case SDL_SCANCODE_RIGHT: key = LevelEditor::Key::Right; break;
        case SDL_SCANCODE_1: key = LevelEditor::Key::ModeTile; break;
        case SDL_SCANCODE_2: key = LevelEditor::Key::ModeObject; break;
        case SDL_SCANCODE_3: key = LevelEditor::Key::ModeSelect; break;
        case SDL_SCANCODE_4: key = LevelEditor::Key::ModeRegion; break;
        case SDL_SCANCODE_T: key = LevelEditor::Key::TilePalette; break;
        case SDL_SCANCODE_E:
        case SDL_SCANCODE_TAB: key = LevelEditor::Key::ObjectPalette; break;
        case SDL_SCANCODE_H:
        case SDL_SCANCODE_F1: key = LevelEditor::Key::Help; break;
        case SDL_SCANCODE_G:
            key = (ev.key.keysym.mod & KMOD_SHIFT) != 0
                      ? LevelEditor::Key::Grid
                      : LevelEditor::Key::GridSize;
            break;
        case SDL_SCANCODE_B: key = LevelEditor::Key::GridSize; break;
        case SDL_SCANCODE_F7: key = LevelEditor::Key::ResizeMode; break;
        case SDL_SCANCODE_N: key = LevelEditor::Key::Minimap; break;
        case SDL_SCANCODE_M:
        case SDL_SCANCODE_F6: key = LevelEditor::Key::PaintMode; break;
        case SDL_SCANCODE_Z: key = LevelEditor::Key::Undo; break;
        case SDL_SCANCODE_Y: key = LevelEditor::Key::Redo; break;
        case SDL_SCANCODE_C: key = LevelEditor::Key::Copy; break;
        case SDL_SCANCODE_V: key = LevelEditor::Key::Paste; break;
        case SDL_SCANCODE_O: key = LevelEditor::Key::ObjectProps; break;
        case SDL_SCANCODE_R: key = LevelEditor::Key::Presets; break;
        case SDL_SCANCODE_F2: key = LevelEditor::Key::Save; break;
        case SDL_SCANCODE_F3: key = LevelEditor::Key::SaveAs; break;
        case SDL_SCANCODE_F4: key = LevelEditor::Key::LoadPick; break;
        case SDL_SCANCODE_F5: key = LevelEditor::Key::Playtest; break;
        case SDL_SCANCODE_F9: key = LevelEditor::Key::LoadSaved; break;
        case SDL_SCANCODE_F10: key = LevelEditor::Key::ExportRegion; break;
        case SDL_SCANCODE_F11: key = LevelEditor::Key::ImportRegion; break;
        case SDL_SCANCODE_I: key = LevelEditor::Key::Info; break;
        case SDL_SCANCODE_PAGEUP:
        case SDL_SCANCODE_LEFTBRACKET: key = LevelEditor::Key::PageUp; break;
        case SDL_SCANCODE_PAGEDOWN:
        case SDL_SCANCODE_RIGHTBRACKET: key = LevelEditor::Key::PageDown; break;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_SPACE: key = LevelEditor::Key::Confirm; break;
        case SDL_SCANCODE_BACKSPACE:
        case SDL_SCANCODE_DELETE: key = LevelEditor::Key::Erase; break;
        case SDL_SCANCODE_P: key = LevelEditor::Key::Pick; break;
        default: break;
    }
    if (key != LevelEditor::Key::None) {
        editor_.handle_key(key, *engine_);
        say("Editor: " + std::to_string(static_cast<int>(key)));
    }
}

void Studio::handle_prompt_key(const SDL_Event& ev) {
    if (ev.type == SDL_TEXTINPUT) {
        (prompt_.field == 0 ? prompt_.index : prompt_.path) += ev.text.text;
    } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
        const SDL_Scancode sc = ev.key.keysym.scancode;
        std::string& field = prompt_.field == 0 ? prompt_.index : prompt_.path;
        if (sc == SDL_SCANCODE_ESCAPE) {
            prompt_.open = false;
            SDL_StopTextInput();
        } else if (sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER) {
            const Action a = prompt_.action;
            const int idx = std::atoi(prompt_.index.c_str());
            const std::string path = prompt_.path;
            prompt_.open = false;
            SDL_StopTextInput();
            perform(a, idx, path);
        } else if (sc == SDL_SCANCODE_TAB) {
            prompt_.field = 1 - prompt_.field;
        } else if (sc == SDL_SCANCODE_BACKSPACE) {
            if (!field.empty()) {
                field.pop_back();
            }
        }
    }
}

void Studio::handle_menu_click(int mx, int my, int scale, int menu_h) {
    (void)mx;
    (void)my;
    (void)scale;
    (void)menu_h;
    // Clicking the maker's top bar returns to the studio main menu.
    screen_ = Screen::Menu;
    menu_ = Menu::Main;
    menu_sel_ = 0;
    build_menu_rows();
}

void Studio::handle_overlay_click(int fx, int fy) {
    if (prompt_.open) {
        if (fy >= 62 && fy < 71) {
            prompt_.field = 0;
        } else if (fy >= 80 && fy < 89) {
            prompt_.field = 1;
        }
        return;
    }
    if (menu_ == Menu::None || menu_rows_.empty()) {
        return;
    }
    constexpr int kRows = 14;
    const int count = static_cast<int>(menu_rows_.size());
    const int shown = std::min(count, kRows);
    const int first =
        clamp_menu_index(menu_sel_ - 6, std::max(0, count - shown));
    if (fx < 4 || fx >= 4 + overlay_rect_.w || fy < 17 ||
        fy >= 17 + shown * 9) {
        return;
    }
    const int row = first + (fy - 17) / 9;
    if (row >= 0 && row < count) {
        menu_sel_ = row;
        activate_menu(row);
    }
}

void Studio::handle_event(const SDL_Event& ev) {
    if (screen_ == Screen::Resource) {
        if (ev.type == SDL_TEXTINPUT) {
            resources_.handle_text(ev.text.text);
        } else if (ev.type == SDL_KEYDOWN) {
            resources_.handle_key(ev.key.keysym.scancode,
                                  ev.key.repeat != 0, *engine_);
        } else if (ev.type == SDL_MOUSEBUTTONDOWN) {
            int fx = 0;
            int fy = 0;
            bool inside = false;
            convert_frame_coords(ev.button.x, ev.button.y, fx, fy, inside);
            if (inside) {
                resources_.handle_click(
                    fx, fy, ev.button.button == SDL_BUTTON_RIGHT, *engine_);
            }
        }
        return;
    }
    if (screen_ == Screen::Menu) {
        if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
            const SDL_Scancode sc = ev.key.keysym.scancode;
            const int count = static_cast<int>(menu_rows_.size());
            if (sc == SDL_SCANCODE_UP) {
                menu_sel_ = clamp_menu_index(menu_sel_ - 1, count);
            } else if (sc == SDL_SCANCODE_DOWN) {
                menu_sel_ = clamp_menu_index(menu_sel_ + 1, count);
            } else if (sc == SDL_SCANCODE_ESCAPE) {
                if (menu_ != Menu::Main) {
                    menu_ = Menu::Main;
                    menu_sel_ = 0;
                    build_menu_rows();
                }
            } else if (sc == SDL_SCANCODE_RETURN ||
                       sc == SDL_SCANCODE_KP_ENTER) {
                activate_menu(menu_sel_);
            }
        } else if (ev.type == SDL_MOUSEBUTTONDOWN) {
            int fx = 0;
            int fy = 0;
            bool inside = false;
            convert_frame_coords(ev.button.x, ev.button.y, fx, fy, inside);
            if (inside) {
                const int row = (fy - 36) / 14;
                if (row >= 0 && row < static_cast<int>(menu_rows_.size())) {
                    menu_sel_ = row;
                    activate_menu(row);
                }
            }
        }
        return;
    }

    // --- maker screen ------------------------------------------------------
    if (prompt_.open) {
        handle_prompt_key(ev);
        return;
    }
    if (editor_.active() && !editor_.playtest() &&
        editor_.text_input_active()) {
        if (ev.type == SDL_TEXTINPUT) {
            editor_.text_input_text(ev.text.text);
        } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
            const SDL_Scancode sc = ev.key.keysym.scancode;
            if (sc == SDL_SCANCODE_ESCAPE) {
                editor_.text_input_cancel();
            } else if (sc == SDL_SCANCODE_RETURN ||
                       sc == SDL_SCANCODE_KP_ENTER) {
                editor_.text_input_commit(*engine_);
            } else if (sc == SDL_SCANCODE_BACKSPACE ||
                       sc == SDL_SCANCODE_DELETE) {
                editor_.text_input_backspace();
            }
        }
        return;
    }
    if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
        const SDL_Scancode sc = ev.key.keysym.scancode;
        if (sc == SDL_SCANCODE_F1) {
            screen_ = Screen::Menu;
            menu_ = Menu::Main;
            menu_sel_ = 0;
            build_menu_rows();
            return;
        }
        if (menu_ != Menu::None) {
            const int count = static_cast<int>(menu_rows_.size());
            if (sc == SDL_SCANCODE_ESCAPE) {
                menu_ = Menu::None;
            } else if (sc == SDL_SCANCODE_UP) {
                menu_sel_ = clamp_menu_index(menu_sel_ - 1, count);
            } else if (sc == SDL_SCANCODE_DOWN) {
                menu_sel_ = clamp_menu_index(menu_sel_ + 1, count);
            } else if (sc == SDL_SCANCODE_PAGEUP) {
                menu_sel_ = clamp_menu_index(menu_sel_ - 5, count);
            } else if (sc == SDL_SCANCODE_PAGEDOWN) {
                menu_sel_ = clamp_menu_index(menu_sel_ + 5, count);
            } else if (sc == SDL_SCANCODE_RETURN ||
                       sc == SDL_SCANCODE_KP_ENTER) {
                activate_menu(menu_sel_);
            }
            return;
        }
    }
    if (ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN ||
        ev.type == SDL_MOUSEBUTTONUP) {
        int x = 0;
        int y = 0;
        if (ev.type == SDL_MOUSEMOTION) {
            x = ev.motion.x;
            y = ev.motion.y;
        } else {
            x = ev.button.x;
            y = ev.button.y;
        }
        int fx = 0;
        int fy = 0;
        bool inside = false;
        convert_frame_coords(x, y, fx, fy, inside);
        if (!inside) {
            return;
        }
        if (ev.type == SDL_MOUSEBUTTONDOWN &&
            (menu_ != Menu::None || prompt_.open)) {
            handle_overlay_click(fx, fy);
            return;
        }
        if (menu_ != Menu::None || prompt_.open) {
            return;
        }
        if (ev.type == SDL_MOUSEMOTION) {
            editor_.set_mouse(fx, fy, *engine_);
        } else {
            const bool down = ev.type == SDL_MOUSEBUTTONDOWN;
            if (down) {
                SDL_CaptureMouse(SDL_TRUE);
            } else {
                SDL_CaptureMouse(SDL_FALSE);
            }
            const Uint16 mod = SDL_GetModState();
            editor_.mouse_button(ev.button.button, down, fx, fy,
                                 (mod & KMOD_SHIFT) != 0,
                                 (mod & KMOD_CTRL) != 0,
                                 (mod & (KMOD_ALT | KMOD_GUI)) != 0, *engine_);
        }
        return;
    }
    if (ev.type == SDL_TEXTINPUT) {
        return;
    }
    if (menu_ == Menu::None) {
        handle_editor_key(ev);
    }
}

void Studio::open_prompt(Action action) {
    const Command* c = find_command(action);
    prompt_.open = true;
    prompt_.action = action;
    prompt_.field = (c && c->needs_index) ? 0 : 1;
    prompt_.index = c ? c->index_value : "";
    prompt_.path = c ? c->path_value : "";
    prompt_.title = c ? c->label : "Action";
    SDL_StartTextInput();
}

void Studio::perform(Action action, int index, const std::string& path) {
    if (!engine_) {
        return;
    }
    const GameDef& g = games_[static_cast<size_t>(game_index_)];
    char full[512];
    const std::string target =
        path.empty() || path.find(':') != std::string::npos ||
                path[0] == '/' || path[0] == '\\'
            ? path
            : join_path(opt_.out_dir, path);
    ja::Result r;
    switch (action) {
        case Action::ExportBoardPng:
            r = ja::export_board_render(engine_->board(), sha_path_, dma_path_,
                                        palette_, target);
            break;
        case Action::ImportBoardPng: {
            Board board = engine_->board();
            r = ja::import_board_render(board, sha_path_, dma_path_, palette_,
                                        target);
            if (r.ok) {
                std::error_code ec;
                fs::create_directories(jill_paths::resolve("editor/" + g.id), ec);
                const std::string temp = jill_paths::resolve(
                    "editor/" + g.id + "/import_render" + g.board_ext);
                std::string save_err;
                if (!board.save(temp, save_err)) {
                    r = ja::failure(save_err);
                } else if (!editor_.open_path(*engine_, temp, "import_render",
                                              save_err)) {
                    r = ja::failure(save_err);
                } else {
                    board_path_ = temp;
                }
            }
            break;
        }
        case Action::ExportTile:
            r = ja::export_tile(index, sha_path_, dma_path_, palette_, target);
            break;
        case Action::ImportTile: {
            std::string new_sha = sha_path_ + ".new";
            std::string new_dma = dma_path_ + ".new";
            r = ja::import_tile(index, sha_path_, dma_path_, palette_, target,
                                new_sha, new_dma);
            if (r.ok) {
                ja::backup_file(sha_path_, r.text);
                ja::backup_file(dma_path_, r.text);
                std::error_code ec1, ec2;
                fs::rename(new_sha, sha_path_, ec1);
                fs::rename(new_dma, dma_path_, ec2);
                if (ec1 || ec2) {
                    r = ja::failure("cannot replace .sha/.dma files");
                } else if (!engine_->init(g, r.text)) {
                    r = ja::failure("could not reload the episode");
                } else {
                    find_asset_paths();
                    open_board(fs::path(board_path_).stem().string(), r.text);
                }
            }
            break;
        }
        case Action::ExportSpriteFrame:
            r = ja::export_sprite_frame(sha_path_, index, 0, palette_, target);
            break;
        case Action::ImportSpriteFrame: {
            const std::string new_sha = sha_path_ + ".new";
            r = ja::import_sprite_frame(sha_path_, index, 0, palette_, target,
                                        new_sha);
            if (r.ok) {
                ja::backup_file(sha_path_, r.text);
                std::error_code ec;
                fs::rename(new_sha, sha_path_, ec);
                if (ec) {
                    r = ja::failure("cannot replace .sha file");
                }
            }
            break;
        }
        case Action::ExportPalette:
            r = ja::export_palette(sha_path_, index, palette_, target);
            break;
        case Action::ImportPalette: {
            const std::string new_sha = sha_path_ + ".new";
            r = ja::import_palette(sha_path_, index, palette_, target, new_sha);
            if (r.ok) {
                ja::backup_file(sha_path_, r.text);
                std::error_code ec;
                fs::rename(new_sha, sha_path_, ec);
                if (ec) {
                    r = ja::failure("cannot replace .sha file");
                }
            }
            break;
        }
        case Action::ExportSfx:
            r = ja::export_sfx_wav(vcl_path_, index, target);
            break;
        case Action::ImportSfx: {
            const std::string new_vcl = vcl_path_ + ".new";
            r = ja::import_sfx_wav(vcl_path_, index, target, new_vcl);
            if (r.ok) {
                ja::backup_file(vcl_path_, r.text);
                std::error_code ec;
                fs::rename(new_vcl, vcl_path_, ec);
                if (ec) {
                    r = ja::failure("cannot replace .vcl file");
                }
            }
            break;
        }
        case Action::ExportPages:
            r = ja::export_text_pages(vcl_path_, target);
            break;
        case Action::ImportPage: {
            const std::string new_vcl = vcl_path_ + ".new";
            r = ja::import_text_page(vcl_path_, index, target, new_vcl);
            if (r.ok) {
                ja::backup_file(vcl_path_, r.text);
                std::error_code ec;
                fs::rename(new_vcl, vcl_path_, ec);
                if (ec) {
                    r = ja::failure("cannot replace .vcl file");
                }
            }
            break;
        }
        case Action::ExportPortrait:
            r = ja::export_portrait(sha_path_, palette_, target);
            break;
        case Action::ImportPortrait: {
            const std::string new_sha = sha_path_ + ".new";
            r = ja::import_portrait(sha_path_, palette_, target, new_sha);
            if (r.ok) {
                ja::backup_file(sha_path_, r.text);
                std::error_code ec;
                fs::rename(new_sha, sha_path_, ec);
                if (ec) {
                    r = ja::failure("cannot replace .sha file");
                }
            }
            break;
        }
        case Action::ExportFont:
            r = ja::export_font(sha_path_, palette_, target);
            break;
        case Action::ImportFont: {
            const std::string new_sha = sha_path_ + ".new";
            r = ja::import_font(sha_path_, palette_, target, new_sha);
            if (r.ok) {
                ja::backup_file(sha_path_, r.text);
                std::error_code ec;
                fs::rename(new_sha, sha_path_, ec);
                if (ec) {
                    r = ja::failure("cannot replace .sha file");
                }
            }
            break;
        }
        case Action::ExportMusic:
            r = ja::export_music_all(opt_.jill_exe, g.id, g.data_dir, target,
                                     opt_.music_seconds);
            break;
        case Action::ExportPack: {
            ja::PackOptions po;
            r = ja::export_pack(g.id, g.data_dir, sha_path_, dma_path_,
                                vcl_path_, opt_.jill_exe, board_files(),
                                palette_, target, po);
            break;
        }
        case Action::SaveBoard:
            editor_.handle_key(LevelEditor::Key::Save, *engine_);
            r = ja::success("board saved");
            break;
        case Action::Help:
            r = ja::success(
                "F1 actions; 1/2/3/4 modes; T tiles; E objects; "
                "Z/Y undo/redo; F2 save; F5 playtest; hover a cell to name it");
            break;
    }
    std::snprintf(full, sizeof(full), "%s", r.text.c_str());
    say(full, r.ok ? 15 : 12);
}

std::vector<std::string> Studio::board_files() const {
    return board_files_for(games_[static_cast<size_t>(game_index_)]);
}

std::vector<std::string> Studio::board_files_for(const GameDef& g) const {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(g.data_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->path().extension() == g.board_ext) {
            out.push_back(it->path().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

int Studio::run_selftest() {
    const GameDef& g = games_[static_cast<size_t>(game_index_)];
    std::printf("jill_studio selftest\n");
    std::printf("  game:     %s (%s)\n", g.id.c_str(),
                g.data_dir.c_str());
    std::printf("  board:    %s\n", board_path_.c_str());
    std::printf("  sha:      %s\n", sha_path_.c_str());
    std::printf("  dma:      %s\n", dma_path_.c_str());
    std::printf("  vcl:      %s\n", vcl_path_.c_str());
    std::printf("  editor:   %s\n", editor_.active() ? "open" : "CLOSED");
    std::printf("  jill.exe: %s\n", opt_.jill_exe.c_str());

    const std::string dir = jill_paths::resolve(opt_.out_dir + "/selftest");
    std::error_code ec;
    fs::create_directories(dir, ec);
    auto report = [](const char* what, const ja::Result& r) {
        std::printf("  %-22s %s  %s\n", what, r.ok ? "OK  " : "FAIL",
                    r.text.c_str());
        return r.ok ? 0 : 1;
    };
    int failures = 0;
    failures += report("board render PNG",
                       ja::export_board_render(engine_->board(), sha_path_,
                                               dma_path_, palette_,
                                               dir + "/board.png"));
    const std::string board_png = dir + "/board.png";
    {
        Board copy = engine_->board();
        const ja::Result r = ja::import_board_render(
            copy, sha_path_, dma_path_, palette_, board_png);
        failures += report("board render import", r);
        int same = 0;
        for (size_t i = 0; i < copy.map.size(); ++i) {
            if ((copy.map[i] & 0x3FFF) ==
                (engine_->board().map[i] & 0x3FFF)) {
                ++same;
            }
        }
        std::printf("  board round-trip:  %d/%zu cells identical\n", same,
                    copy.map.size());
    }
    failures += report("tile PNG",
                       ja::export_tile(0, sha_path_, dma_path_, palette_,
                                       dir + "/tile.png"));
    failures += report("sprite frame PNG",
                       ja::export_sprite_frame(sha_path_, 24, 0, palette_,
                                               dir + "/sprite.png"));
    failures += report("entry palette .pal",
                       ja::export_palette(sha_path_, 24, palette_,
                                          dir + "/palette.pal"));
    failures += report("text pages",
                       ja::export_text_pages(vcl_path_, dir + "/pages"));
    failures += report("SFX wavs",
                       ja::export_all_sfx(vcl_path_, dir + "/sfx"));
    failures += report("portrait PNG",
                       ja::export_portrait(sha_path_, palette_,
                                           dir + "/portrait.png"));
    failures += report("font sheet",
                       ja::export_font(sha_path_, palette_, dir + "/fonts"));
    {
        const auto tracks = ja::list_music(g.data_dir);
        const std::string wav =
            dir + "/music_preview_test/preview.wav";  // nested: must mkdir
        if (tracks.empty()) {
            std::printf("  music preview:      SKIP (no tracks)\n");
        } else {
            failures += report("music preview",
                               ja::export_music_wav(
                                   opt_.jill_exe, g.id, g.data_dir,
                                   tracks.front().label, wav, 2.0));
        }
    }
    // Menu trees have to build without touching the window.
    for (Menu page : {Menu::Main, Menu::Episode, Menu::Board}) {
        menu_ = page;
        build_menu_rows();
        const char* name = page == Menu::Main    ? "MAIN"
                           : page == Menu::Episode ? "EPISODE"
                                                   : "BOARD";
        std::printf("  menu %-8s %zu rows\n", name, menu_rows_.size());
        if (menu_rows_.empty()) {
            ++failures;
        }
    }
    menu_ = Menu::None;
    {
        resources_.set_context(resource_context());
        static const char* const cats[] = {
            "TILES", "SHAPES", "SFX", "MUSIC", "KINDS",
            "OBJECTS", "DMA", "CONFIG", "PAGES"};
        for (int c = 0; c < 9; ++c) {
            resources_.select_category(c, *engine_);
            StudioCanvas dummy;
            dummy.resize(960, 636);
            dummy.set_palette(palette_);
            dummy.set_font(font_);
            resources_.render(dummy, *engine_);
            std::printf("  resource %-8s %d items\n", cats[c],
                        resources_.item_count());
            if (!resources_.item_count()) {
                ++failures;
            }
        }
    }
    std::printf("selftest: %s (%d failure%s)\n",
                failures ? "FAILED" : "PASSED", failures,
                failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}

int Studio::run() {
    if (opt_.selftest) {
        return run_selftest();
    }
    SDL_StartTextInput();
    while (running_) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                running_ = false;
            } else if (ev.type == SDL_WINDOWEVENT &&
                       (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                        ev.window.event == SDL_WINDOWEVENT_RESIZED)) {
                ensure_window_fits();
                // Grow the maker's tile viewport with the window instead of
                // just scaling the same fixed-size board slice.
                sync_maker_viewport();
            } else {
                handle_event(ev);
            }
        }
        // The maker's EPISODE / BOARD menu row asks the host to show its
        // selector; in the studio that is the same menu F1 opens.
        if (editor_.select_requested()) {
            editor_.clear_select_request();
            editor_.close();
            screen_ = Screen::Menu;
            menu_ = Menu::Episode;
            pending_episode_ = game_index_;
            menu_sel_ = game_index_;
            build_menu_rows();
        }
        if (resources_.wants_main_menu()) {
            resources_.clear_main_menu();
            screen_ = Screen::Menu;
            menu_ = Menu::Main;
            menu_sel_ = 0;
            build_menu_rows();
        }
        if (!editor_.active() && screen_ == Screen::Maker) {
            screen_ = Screen::Menu;
            menu_ = Menu::Main;
            build_menu_rows();
        }
        if (screen_ == Screen::Maker && editor_.active()) {
            // Size the board's framebuffer before it is drawn, so a resized
            // window is filled by this very frame (not one frame of black).
            sync_maker_viewport();
            editor_.render(fb_, *engine_, 1.0f);
        }
        present();
        SDL_Delay(16);
    }
    SDL_StopTextInput();
    return 0;
}
