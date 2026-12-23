#pragma once
#include <SDL.h>

#include <memory>
#include <string>
#include <vector>

#include "assets.h"
#include "canvas.h"
#include "editor.h"
#include "engine.h"
#include "framebuffer.h"
#include "game.h"
#include "resources.h"
#include "shapes.h"

struct StudioOptions {
    std::string game;                 // --game ID
    std::string games_dir = "games";
    std::string profiles_dir = "profiles";
    std::string board;                // --board NAME (file in the game data dir)
    std::string data_dir;             // --data DIR override
    std::string out_dir = "tools/jill_studio/out";
    std::string jill_exe;             // --jill-exe (music renderer)
    int window_scale = 3;
    bool widescreen = false;  // --widescreen / [video] widescreen
    double music_seconds = 60.0;
    bool selftest = false;  // --selftest: no window, exercise the asset I/O
};

// Standalone asset studio: hosts the real in-engine JILL MAKER board editor and
// adds the import/export operations from jill_extractor.py / jill_editor.py.
class Studio {
public:
    ~Studio();
    bool init(const StudioOptions& opt, std::string& err);
    int run();
    int run_selftest();

private:
    enum class Action {
        ExportBoardPng,
        ImportBoardPng,
        ExportTile,
        ImportTile,
        ExportSpriteFrame,
        ImportSpriteFrame,
        ExportPalette,
        ImportPalette,
        ExportSfx,
        ImportSfx,
        ExportPages,
        ImportPage,
        ExportPortrait,
        ImportPortrait,
        ExportFont,
        ImportFont,
        ExportMusic,
        ExportPack,
        SaveBoard,
        Help,
    };

    struct Command {
        Action action;
        const char* label;
        bool needs_index;
        bool needs_path;
        const char* index_value;
        const char* path_value;
    };

    struct Prompt {
        bool open = false;
        Action action = Action::Help;
        int field = 0;  // 0 = index, 1 = path
        std::string index;
        std::string path;
        std::string title;
    };

    // Menu hierarchy: F1 opens Main; Resource Manager holds the import/export
    // actions; Episode/Board selects a game and board at run time.
    enum class Menu { None, Main, Options, Episode, Board };
    enum class Screen { Menu, Maker, Resource };

    static const std::vector<Command>& commands();
    static const Command* find_command(Action a);

    // --- setup ---
    bool load_games(std::string& err);
    bool select_game(const std::string& id, std::string& err);
    bool open_board(const std::string& name, std::string& err);
    bool new_board(bool world_map, std::string& err);
    void find_asset_paths();
    std::string find_jill_exe() const;
    std::vector<std::string> board_files_for(const GameDef& g) const;
    std::vector<std::string> board_files() const;

    // --- commands ---
    void perform(Action action, int index, const std::string& path);
    void open_prompt(Action action);
    void say(const std::string& text, uint8_t colour = 15);

    // --- rendering / input ---
    void layout(int& ui_scale, int& maker_scale, int& off_x, int& off_y) const;
    void build_menu_rows();
    void activate_menu(int index);
    ResourceContext resource_context() const;
    void open_resource_manager();
    void draw_main_menu(StudioCanvas& canvas);
    void draw_menu(StudioCanvas& canvas);
    void draw_overlay();
    void build_argb();
    void upload(SDL_Texture* tex, const Framebuffer& fb) const;
    void present();
    void handle_event(const SDL_Event& ev);
    void handle_editor_key(const SDL_Event& ev);
    void handle_prompt_key(const SDL_Event& ev);
    void handle_menu_click(int mx, int my, int scale, int menu_h);
    void handle_overlay_click(int fx, int fy);
    void convert_frame_coords(int x, int y, int& fx, int& fy,
                              bool& inside) const;
    void ensure_window_fits();
    // Grow the maker's framebuffer with the window so a larger window shows
    // more tiles, not just a bigger picture of the same 320-px board slice.
    void sync_maker_viewport();

    StudioOptions opt_;
    Screen screen_ = Screen::Menu;
    StudioCanvas canvas_;
    ShapeBank font_;
    int ui_scale_ = 1;
    int maker_scale_ = 1;
    int maker_x_ = 0;
    int maker_y_ = 0;
    ResourceScreen resources_;
    std::vector<GameDef> games_;
    int game_index_ = 0;
    std::unique_ptr<Engine> engine_;
    LevelEditor editor_;
    uint8_t palette_[768] = {};
    uint32_t argb_[256] = {};

    std::string sha_path_;
    std::string dma_path_;
    std::string vcl_path_;
    std::string board_path_;
    std::string status_;

    Menu menu_ = Menu::None;
    int menu_sel_ = 0;
    SDL_Rect overlay_rect_ = {0, 0, 0, 0};
    std::vector<std::string> menu_rows_;
    int pending_episode_ = 0;
    Prompt prompt_;
    bool text_input_ = false;

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* game_tex_ = nullptr;
    SDL_Texture* menu_tex_ = nullptr;
    SDL_Texture* overlay_tex_ = nullptr;
    int tex_w_ = 0;
    int tex_h_ = 0;
    Framebuffer fb_;
    Framebuffer menu_fb_;
    Framebuffer overlay_fb_;
    bool running_ = true;
};

namespace jill_studio {
// Locate jill.ini beside the cwd or executable, like the demo studio.
std::string config_directory(const char* argv0);
void usage();
}  // namespace jill_studio
