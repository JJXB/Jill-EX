#pragma once
#include <SDL.h>

#include <string>
#include <vector>

#include "assets.h"
#include "canvas.h"
#include "engine.h"
#include "shapes.h"

// Everything the Resource Manager needs from the studio's current session.
struct ResourceContext {
    std::string game_id;
    std::string data_dir;
    std::string sha_path;
    std::string dma_path;
    std::string vcl_path;
    std::string out_dir;
    std::string jill_exe;
    double music_seconds = 60.0;
    uint8_t palette[768] = {};
};

// A self-contained screen (not an overlay on the maker): browses the episode's
// resources, previews images/sound/animation, tags items and runs the same
// import/export operations as the old action menu.
class ResourceScreen {
public:
    ~ResourceScreen();

    void set_context(const ResourceContext& ctx);
    void select_category(int index, Engine& engine);
    int item_count() const { return static_cast<int>(items_.size()); }
    void rebuild(Engine& engine);
    void render(StudioCanvas& fb, Engine& engine);
    // Returns true when the key/text was consumed by this screen.
    bool handle_key(Uint32 scancode, bool repeat, Engine& engine);
    bool handle_text(const char* text);
    bool handle_click(int fx, int fy, bool right, Engine& engine);
    int frame_index() const { return frame_; }

    bool wants_main_menu() const { return want_main_; }
    void clear_main_menu() { want_main_ = false; }
    const std::string& status() const { return status_; }

private:
    enum class Category {
        Tiles,
        Shapes,
        Sfx,
        Music,
        Kinds,
        Objects,
        Dma,
        Config,
        Pages,
        Count
    };

    static const char* category_name(Category c);
    static const char* category_short(Category c);

    void rebuild_current(Engine& engine);
    void say(const std::string& text, bool error = false);
    void toggle_selected();
    void select_all();
    void clear_selected();
    void play_or_advance(Engine& engine);
    void toggle_grid();
    void run_export(Engine& engine);
    void run_import(Engine& engine);
    void export_item(Engine& engine, int index, const std::string& dir);
    void import_item(Engine& engine, int index, const std::string& path);
    bool grid_mode() const {
        return category_ == Category::Shapes && grid_ && grid_shown_ > 0;
    }
    bool shape_frame_preview(int entry, int frame,
                             jill_assets::ShapePreview& out);
    void draw_preview(StudioCanvas& fb, Engine& engine);
    void draw_pixels(StudioCanvas& fb, const std::vector<uint8_t>& px,
                     int w, int h, int ox, int oy, int scale,
                     bool transparent);
    void render_audio(Uint8* stream, int len);
    void stop_audio();

    ResourceContext ctx_;
    ShapeBank shapes_;
    std::string shapes_path_;
    Category category_ = Category::Tiles;
    std::vector<jill_assets::ResourceItem> items_;
    std::vector<bool> selected_;
    int cursor_ = 0;
    int ts_ = 1;
    int rows_ = 12;
    int list_x_ = 2;
    int list_y_ = 24;
    int list_w_ = 150;
    int row_h_ = 12;
    int bottom_y_ = 180;
    int grid_cols_ = 8;
    int grid_cw_ = 0;
    int grid_ch_ = 0;
    int grid_x_ = 0;
    int grid_y_ = 0;
    int grid_shown_ = 0;
    int frame_ = 0;
    bool grid_ = false;
    bool prompt_ = false;
    bool pending_export_ = true;  // true for F2 export, false for F3 import
    std::string prompt_text_;
    std::string status_;
    bool want_main_ = false;

    // Unsigned 8-bit mono SDL playback for the SFX and rendered music previews.
    SDL_AudioDeviceID audio_ = 0;
    std::vector<uint8_t> audio_pcm_;
    size_t audio_pos_ = 0;
};
