#include "resources.h"

#include "png.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "board.h"
#include "profile.h"
#include "tiles.h"

namespace fs = std::filesystem;
namespace ja = jill_assets;

namespace {

constexpr int kListX = 2;
constexpr int kListY = 24;
constexpr int kListW = 150;
constexpr int kListRows = 12;
constexpr int kRowH = 12;
constexpr int kPrevX = 156;
constexpr int kPrevY = 24;
constexpr int kPrevW = 162;
constexpr int kPrevH = 146;
constexpr int kCategoryCount = 9;  // ResourceScreen::Category::Count

}  // namespace

ResourceScreen::~ResourceScreen() { stop_audio(); }

void ResourceScreen::stop_audio() {
    if (audio_) {
        SDL_PauseAudioDevice(audio_, 1);
        SDL_CloseAudioDevice(audio_);
        audio_ = 0;
    }
    audio_pcm_.clear();
    audio_pos_ = 0;
}

void ResourceScreen::set_context(const ResourceContext& ctx) {
    ctx_ = ctx;
    if (shapes_path_ != ctx_.sha_path) {
        std::string err;
        if (!shapes_.load(ctx_.sha_path, err)) {
            std::fprintf(stderr, "resource shapes: %s\n", err.c_str());
        }
        shapes_path_ = ctx_.sha_path;
    }
}

// ShapeBank::frame() applies each entry's colour-translation table, matching
// what the game renders.  The raw SHA parser in assets.cpp does not, so previews
// must go through the bank's decoded frames instead.
bool ResourceScreen::shape_frame_preview(int entry, int frame,
                                         ja::ShapePreview& out) {
    const ShapeFrame* f = shapes_.frame(entry, frame);
    if (!f || f->w <= 0 || f->h <= 0) {
        return false;
    }
    out.px = f->px;
    out.w = f->w;
    out.h = f->h;
    const ShapeEntry* entry_data = shapes_.entry(entry);
    out.frames = entry_data ? static_cast<int>(entry_data->frames.size()) : 0;
    return true;
}

const char* ResourceScreen::category_name(Category c) {
    switch (c) {
        case Category::Tiles: return "TILES";
        case Category::Shapes: return "SHAPES";
        case Category::Sfx: return "SFX";
        case Category::Music: return "MUSIC";
        case Category::Kinds: return "OBJECT KINDS";
        case Category::Objects: return "BOARD OBJECTS";
        case Category::Dma: return "DMA ENTRIES";
        case Category::Config: return "CONFIG";
        case Category::Pages: return "TEXT PAGES";
        default: return "";
    }
}

const char* ResourceScreen::category_short(Category c) {
    switch (c) {
        case Category::Tiles: return "TILE";
        case Category::Shapes: return "SHAPE";
        case Category::Sfx: return "SFX";
        case Category::Music: return "MUSIC";
        case Category::Kinds: return "KIND";
        case Category::Objects: return "OBJ";
        case Category::Dma: return "DMA";
        case Category::Config: return "CFG";
        case Category::Pages: return "PAGE";
        default: return "";
    }
}

void ResourceScreen::say(const std::string& text, bool error) {
    status_ = text;
    if (status_.size() > 53) {
        status_ = status_.substr(0, 53);
    }
    (void)error;
}

void ResourceScreen::select_category(int index, Engine& engine) {
    if (index < 0 || index >= kCategoryCount) {
        return;
    }
    category_ = static_cast<Category>(index);
    rebuild_current(engine);
}

void ResourceScreen::rebuild(Engine& engine) {
    rebuild_current(engine);
}

void ResourceScreen::rebuild_current(Engine& engine) {
    stop_audio();
    frame_ = 0;
    grid_ = false;
    cursor_ = 0;
    switch (category_) {
        case Category::Tiles:
            items_ = ja::list_tiles(ctx_.dma_path);
            break;
        case Category::Shapes:
            items_ = ja::list_shapes(ctx_.sha_path);
            break;
        case Category::Sfx:
            items_ = ja::list_sfx(ctx_.vcl_path);
            break;
        case Category::Music:
            items_ = ja::list_music(ctx_.data_dir);
            break;
        case Category::Pages:
            items_ = ja::list_pages(ctx_.vcl_path);
            break;
        case Category::Config:
            items_ = ja::list_config(ctx_.data_dir);
            break;
        case Category::Dma:
            items_ = ja::list_tiles(ctx_.dma_path);
            for (ja::ResourceItem& item : items_) {
                item.label = "DMA " + item.label;
            }
            break;
        case Category::Kinds: {
            const int count = engine.profile().kind_count;
            for (int i = 0; i < count; ++i) {
                const KindInfo& k = engine.profile().kind(i);
                ja::ResourceItem item;
                item.index = i;
                item.label = std::to_string(i) + "  " + k.name;
                char detail[64];
                std::snprintf(detail, sizeof(detail), "%dx%d  icon %02X",
                              k.width, k.height, k.tileset);
                item.detail = detail;
                items_.push_back(item);
            }
            break;
        }
        case Category::Objects: {
            const Board& board = engine.board();
            for (size_t i = 0; i < board.objects.size(); ++i) {
                const BoardObject& o = board.objects[i];
                ja::ResourceItem item;
                item.index = static_cast<int>(i);
                char label[96];
                std::snprintf(label, sizeof(label), "%3zu kind %2d  %4d,%4d",
                              i, o.kind, o.x, o.y);
                item.label = label;
                item.detail = engine.profile().kind(o.kind).name;
                items_.push_back(item);
            }
            break;
        }
        default:
            items_.clear();
            break;
    }
    selected_.assign(items_.size(), false);
    cursor_ = std::min(cursor_, static_cast<int>(items_.size()) - 1);
    if (cursor_ < 0) {
        cursor_ = 0;
    }
    say(std::to_string(items_.size()) + " " + category_name(category_) +
        " resources");
}

void ResourceScreen::toggle_selected() {
    if (cursor_ >= 0 && cursor_ < static_cast<int>(selected_.size())) {
        selected_[static_cast<size_t>(cursor_)] =
            !selected_[static_cast<size_t>(cursor_)];
    }
}

void ResourceScreen::select_all() {
    std::fill(selected_.begin(), selected_.end(), true);
    say("SELECTED ALL " + std::to_string(items_.size()));
}

void ResourceScreen::clear_selected() {
    std::fill(selected_.begin(), selected_.end(), false);
    say("SELECTION CLEARED");
}

void ResourceScreen::toggle_grid() {
    if (category_ != Category::Shapes) {
        say("GRID VIEW IS FOR SHAPES");
        return;
    }
    grid_ = !grid_;
    say(grid_ ? "SHAPE GRID VIEW" : "SINGLE FRAME VIEW");
}

// The SDL callback feeds the buffer through this member so no private state is
// exposed to the audio thread beyond the screen object itself.
void ResourceScreen::render_audio(Uint8* stream, int len) {
    std::memset(stream, 128, static_cast<size_t>(len));
    if (audio_pos_ >= audio_pcm_.size()) {
        return;
    }
    const size_t n = std::min<size_t>(
        static_cast<size_t>(len), audio_pcm_.size() - audio_pos_);
    std::memcpy(stream, audio_pcm_.data() + audio_pos_, n);
    audio_pos_ += n;
}

void ResourceScreen::play_or_advance(Engine& engine) {
    (void)engine;
    if (items_.empty()) {
        return;
    }
    const int index = items_[static_cast<size_t>(cursor_)].index;
    switch (category_) {
        case Category::Shapes: {
            ja::ShapePreview p;
            std::string err;
            if (shape_frame_preview(index, 0, p) &&
                p.frames > 0) {
                frame_ = (frame_ + 1) % p.frames;
            }
            break;
        }
        case Category::Sfx: {
            std::vector<uint8_t> pcm;
            int rate = 6000;
            std::string err;
            if (!ja::sfx_preview(ctx_.vcl_path, index, pcm, rate, err)) {
                say(err, true);
                return;
            }
            stop_audio();
            audio_pcm_ = std::move(pcm);
            audio_pos_ = 0;
            SDL_AudioSpec spec{};
            spec.freq = rate;
            spec.format = AUDIO_U8;
            spec.channels = 1;
            spec.samples = 512;
            spec.callback = [](void* user, Uint8* stream, int len) {
                static_cast<ResourceScreen*>(user)->render_audio(stream, len);
            };
            spec.userdata = this;
            audio_ = SDL_OpenAudioDevice(nullptr, 0, &spec, nullptr, 0);
            if (audio_) {
                SDL_PauseAudioDevice(audio_, 0);
                say("PLAYING SFX " + std::to_string(index));
            } else {
                say(std::string("audio: ") + SDL_GetError(), true);
            }
            break;
        }
        case Category::Music: {
            const std::string name = items_[static_cast<size_t>(cursor_)].label;
            const size_t dot = name.find_last_of('.');
            const std::string stem = dot == std::string::npos
                                         ? name
                                         : name.substr(0, dot);
            const std::string wav = ctx_.out_dir + "/music/" + stem +
                                    "_preview.wav";
            const ja::Result r = ja::export_music_wav(
                ctx_.jill_exe, ctx_.game_id, ctx_.data_dir, name, wav, 3.0);
            if (!r.ok) {
                say(r.text, true);
                return;
            }
            std::vector<uint8_t> pcm;
            int rate = 6000;
            std::string err;
            if (ja::wav_load(wav, pcm, rate, err)) {
                stop_audio();
                audio_pcm_ = std::move(pcm);
                audio_pos_ = 0;
                SDL_AudioSpec spec{};
                spec.freq = rate;
                spec.format = AUDIO_U8;
                spec.channels = 1;
                spec.samples = 512;
                spec.callback = [](void* user, Uint8* stream, int len) {
                    static_cast<ResourceScreen*>(user)->render_audio(stream,
                                                                     len);
                };
                spec.userdata = this;
                audio_ = SDL_OpenAudioDevice(nullptr, 0, &spec, nullptr, 0);
                if (audio_) {
                    SDL_PauseAudioDevice(audio_, 0);
                    say("PLAYING " + name);
                }
            }
            break;
        }
        default:
            say("NO PREVIEW PLAYBACK FOR " +
                std::string(category_name(category_)));
            break;
    }
}

void ResourceScreen::draw_pixels(StudioCanvas& fb,
                                  const std::vector<uint8_t>& px, int w, int h,
                                  int ox, int oy, int scale, bool transparent) {
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t p = px[static_cast<size_t>(y) * w + x];
            if (transparent && p == 0) {
                continue;
            }
            for (int sy = 0; sy < scale; ++sy) {
                for (int sx = 0; sx < scale; ++sx) {
                    fb.put(ox + x * scale + sx, oy + y * scale + sy, p);
                }
            }
        }
    }
}

void ResourceScreen::draw_preview(StudioCanvas& fb, Engine& engine) {
    const int ts = fb.text_scale();
    const int px0 = list_w_ + 6 * ts;
    const int py0 = list_y_;
    const int pw = fb.width() - px0 - 4 * ts;
    const int ph = bottom_y_ - py0 - 4 * ts;
    if (pw < 8 || ph < 8) {
        return;
    }
    fb.fill_rect(px0, py0, pw, ph, 0);
    fb.fill_rect(px0, py0, pw, 1, 8);
    fb.fill_rect(px0, py0 + ph - 1, pw, 1, 8);
    if (items_.empty()) {
        fb.draw_text(px0 + 6 * ts, py0 + 20 * ts, 8, "NO RESOURCES");
        return;
    }
    const int index = items_[static_cast<size_t>(cursor_)].index;
    switch (category_) {
        case Category::Tiles: {
            std::vector<uint8_t> px;
            int w = 0;
            int h = 0;
            if (!engine.tile_pixels(index, px, w, h)) {
                fb.draw_text(px0 + 6 * ts, py0 + 20 * ts, 8, "NO ART");
                break;
            }
            const int scale = std::max(1, std::min(
                std::min(pw / std::max(1, w), ph / std::max(1, h)), 16));
            draw_pixels(fb, px, w, h,
                        px0 + (pw - w * scale) / 2,
                        py0 + (ph - h * scale) / 2,
                        scale, true);
            std::string line = "TILE " + std::to_string(index) + "  " +
                               engine.tile(index).name;
            fb.draw_text(px0 + 4 * ts, py0 + ph - 12 * ts, 7, line.c_str());
            break;
        }
        case Category::Shapes: {
            ja::ShapePreview p;
            if (!shape_frame_preview(index, 0, p)) {
                fb.draw_text(px0 + 6 * ts, py0 + 20 * ts, 8,
                             "NO FRAMES IN ENTRY");
                break;
            }
            if (grid_) {
                const int cols = std::max(4, pw / (28 * ts));
                const int cw = pw / cols;
                const int ch = 22 * ts;
                const int shown = std::min(p.frames, cols * (ph / ch));
                grid_cols_ = cols;
                grid_cw_ = cw;
                grid_ch_ = ch;
                grid_x_ = px0;
                grid_y_ = py0 + 12 * ts;
                grid_shown_ = shown;
                if (frame_ >= shown) {
                    frame_ = std::max(0, shown - 1);
                }
                for (int f = 0; f < shown; ++f) {
                    ja::ShapePreview fp;
                    if (!shape_frame_preview(index, f, fp)) {
                        continue;
                    }
                    const int ox = px0 + (f % cols) * cw;
                    const int oy = py0 + 12 * ts + (f / cols) * ch;
                    if (f == frame_) {
                        fb.fill_rect(ox, oy, cw - 1, ch - 1, 4);
                    }
                    const int sc = std::max(1, std::min(
                        std::min((cw - 2) / std::max(1, fp.w),
                                 (ch - 2) / std::max(1, fp.h)), 8));
                    draw_pixels(fb, fp.px, fp.w, fp.h, ox + 1, oy + 1, sc, true);
                }
                char grid_line[96];
                std::snprintf(grid_line, sizeof(grid_line),
                              "GRID %d FRAMES  SELECT %d  ENTER EXPORT",
                              p.frames, frame_);
                fb.draw_text(px0 + 4 * ts, py0 + ph - 12 * ts, 7, grid_line);
            } else {
                ja::ShapePreview fp;
                if (!shape_frame_preview(index, frame_, fp)) {
                    frame_ = 0;
                    shape_frame_preview(index, 0, fp);
                }
                const int sc = std::max(1, std::min(
                    std::min((pw - 8) / std::max(1, fp.w),
                             (ph - 24 * ts) / std::max(1, fp.h)), 16));
                draw_pixels(fb, fp.px, fp.w, fp.h,
                            px0 + (pw - fp.w * sc) / 2,
                            py0 + 8 * ts + (ph - 24 * ts - fp.h * sc) / 2,
                            sc, true);
                char line[64];
                std::snprintf(line, sizeof(line), "ENTRY %02X  FRAME %d/%d",
                              index, frame_, p.frames);
                fb.draw_text(px0 + 4 * ts, py0 + ph - 12 * ts, 7, line);
            }
            break;
        }
        case Category::Sfx: {
            std::vector<uint8_t> pcm;
            int rate = 6000;
            std::string err;
            if (ja::sfx_preview(ctx_.vcl_path, index, pcm, rate, err)) {
                const int bars = std::max(8, std::min(pw - 8 * ts, 160));
                const size_t step = std::max<size_t>(1, pcm.size() / bars);
                const int mid = py0 + ph / 2;
                for (int i = 0; i < bars; ++i) {
                    const uint8_t v = pcm[static_cast<size_t>(i) * step];
                    const int h = std::abs(static_cast<int>(v) - 128) *
                                  (ph / 3) / 128;
                    fb.fill_rect(px0 + 4 * ts + i * 2, mid - h, ts,
                                 std::max(1, h), 11);
                }
                char line[96];
                std::snprintf(line, sizeof(line),
                              "SFX %d  %d Hz  %zu bytes  SPACE PLAY",
                              index, rate, pcm.size());
                fb.draw_text(px0 + 4 * ts, py0 + ph - 12 * ts, 7, line);
            }
            break;
        }
        case Category::Music: {
            fb.draw_text(px0 + 4 * ts, py0 + 20 * ts, 15,
                         items_[static_cast<size_t>(cursor_)].label.c_str());
            fb.draw_text(px0 + 4 * ts, py0 + 34 * ts, 7,
                         items_[static_cast<size_t>(cursor_)].detail.c_str());
            fb.draw_text(px0 + 4 * ts, py0 + 50 * ts, 10,
                         "SPACE RENDER 3s + PLAY");
            break;
        }
        case Category::Kinds: {
            const int shape = engine.kind_icon_shape(index);
            if (shape >= 0) {
                ja::ShapePreview p;
                if (shape_frame_preview((shape >> 8) & 0x3F, shape & 0xFF,
                                        p)) {
                    const int sc = std::max(1, std::min(
                        std::min(pw / std::max(1, p.w),
                                 ph / std::max(1, p.h)), 12));
                    draw_pixels(fb, p.px, p.w, p.h,
                                px0 + (pw - p.w * sc) / 2,
                                py0 + (ph - p.h * sc) / 2, sc, true);
                }
            }
            const KindInfo& k = engine.profile().kind(index);
            char line[96];
            std::snprintf(line, sizeof(line), "%s  %dx%d", k.name,
                          k.width, k.height);
            fb.draw_text(px0 + 4 * ts, py0 + ph - 12 * ts, 7, line);
            break;
        }
        case Category::Objects:
        case Category::Dma:
        case Category::Config: {
            const ja::ResourceItem& item =
                items_[static_cast<size_t>(cursor_)];
            fb.draw_text(px0 + 4 * ts, py0 + 12 * ts, 14, item.label.c_str());
            fb.draw_text(px0 + 4 * ts, py0 + 26 * ts, 7, item.detail.c_str());
            break;
        }
        case Category::Pages: {
            const std::string text = ja::page_preview(ctx_.vcl_path, index);
            std::istringstream ss(text);
            std::string line;
            int y = py0 + 8 * ts;
            while (std::getline(ss, line) && y < py0 + ph - 14 * ts) {
                fb.draw_text(px0 + 4 * ts, y, 7, line.c_str());
                y += 10 * ts;
            }
            break;
        }
        default:
            break;
    }
}

void ResourceScreen::render(StudioCanvas& fb, Engine& engine) {
    const int ts = fb.text_scale();
    ts_ = ts;
    const int W = fb.width();
    const int H = fb.height();
    fb.clear();
    list_x_ = 2 * ts;
    list_y_ = 24 * ts;
    bottom_y_ = H - 22 * ts;
    row_h_ = 11 * ts;
    list_w_ = std::max(60 * ts, std::min(W / 2, 150 * ts));
    rows_ = std::max(1, (bottom_y_ - list_y_) / row_h_);

    // Top bar
    fb.fill_rect(0, 0, W, 12 * ts, 0);
    fb.fill_rect(0, 12 * ts - 1, W, 1, 8);
    char top[128];
    std::snprintf(top, sizeof(top), "RESOURCE MANAGER  %s  %s",
                  ctx_.game_id.c_str(), category_name(category_));
    fb.draw_text(2 * ts, 2 * ts, 15, top);
    fb.draw_text(W - 2 - 8 * 7 * ts, 2 * ts, 10, "F1 MENU");

    // Category tabs
    const int tab_w = 26 * ts;
    for (int i = 0; i < kCategoryCount; ++i) {
        const Category c = static_cast<Category>(i);
        const int x = 2 * ts + i * tab_w;
        if (x + tab_w > W) {
            break;
        }
        if (c == category_) {
            fb.fill_rect(x, 13 * ts, tab_w - 2 * ts, 9 * ts, 4);
        }
        fb.draw_text(x + ts, 14 * ts, c == category_ ? 15 : 8,
                     category_short(c));
    }
    fb.fill_rect(0, 22 * ts, W, 1, 8);

    // List with checkboxes
    const int start = std::max(0, std::min(
        cursor_ - rows_ + 1,
        static_cast<int>(items_.size()) - rows_));
    for (int i = 0; i < rows_; ++i) {
        const int row = start + i;
        if (row >= static_cast<int>(items_.size())) {
            break;
        }
        const int y = list_y_ + i * row_h_;
        if (row == cursor_) {
            fb.fill_rect(list_x_, y, list_w_, row_h_ - 1, 2);
        }
        const bool on = selected_[static_cast<size_t>(row)];
        std::string line = std::string("[") + (on ? 'X' : ' ') + "] " +
                           items_[static_cast<size_t>(row)].label;
        fb.draw_text(list_x_ + 2 * ts, y + ts,
                     row == cursor_ ? 15 : on ? 11 : 7, line.c_str());
    }
    fb.fill_rect(list_x_ + list_w_, list_y_, 1, rows_ * row_h_, 8);

    draw_preview(fb, engine);

    // Bottom status/action bar
    fb.fill_rect(0, bottom_y_, W, H - bottom_y_, 0);
    fb.fill_rect(0, bottom_y_, W, 1, 8);
    if (prompt_) {
        fb.draw_text(2 * ts, bottom_y_ + 3 * ts, 15,
                     ("> " + prompt_text_).c_str());
        fb.draw_text(2 * ts, bottom_y_ + 12 * ts, 7, "ENTER RUN  ESC CANCEL");
    } else {
        int tagged = 0;
        for (bool b : selected_) {
            if (b) {
                ++tagged;
            }
        }
        char line[128];
        std::snprintf(line, sizeof(line), "TAGGED %d   %s", tagged,
                      status_.c_str());
        fb.draw_text(2 * ts, bottom_y_ + 3 * ts, 14, line);
        fb.draw_text(2 * ts, bottom_y_ + 11 * ts, 7,
                     "UP/DN LIST  L/R CAT  S TAG  A ALL  D CLEAR");
        fb.draw_text(2 * ts, bottom_y_ + 17 * ts, 7,
                     "F2 EXPORT  F3 IMPORT  SPACE PLAY  G GRID  F1 MENU");
    }
}

void ResourceScreen::export_item(Engine& engine, int index,
                                 const std::string& dir) {
    (void)engine;
    ja::Result r;
    std::error_code ec;
    switch (category_) {
        case Category::Tiles:
            r = ja::export_tile(index, ctx_.sha_path, ctx_.dma_path,
                                ctx_.palette, dir + "/tiles/" +
                                std::to_string(index) + ".png");
            break;
        case Category::Shapes:
            r = ja::export_sprite_frame(ctx_.sha_path, index, frame_,
                                        ctx_.palette,
                                        dir + "/shapes/" +
                                            std::to_string(index) + "_" +
                                            std::to_string(frame_) + ".png");
            break;
        case Category::Sfx: {
            char name[64];
            std::snprintf(name, sizeof(name), "/sfx/sfx_%02d.wav", index);
            r = ja::export_sfx_wav(ctx_.vcl_path, index, dir + name);
            break;
        }
        case Category::Music: {
            const std::string label =
                items_[static_cast<size_t>(index)].label;
            const size_t dot = label.find_last_of('.');
            const std::string stem =
                dot == std::string::npos ? label : label.substr(0, dot);
            r = ja::export_music_wav(ctx_.jill_exe, ctx_.game_id,
                                     ctx_.data_dir, label,
                                     dir + "/music/" + stem + ".wav",
                                     ctx_.music_seconds);
            break;
        }
        case Category::Pages: {
            char name[64];
            std::snprintf(name, sizeof(name), "/pages/page_%02d.txt", index);
            r = ja::export_text_page(ctx_.vcl_path, index, dir + name);
            break;
        }
        case Category::Kinds:
        case Category::Objects:
        case Category::Dma:
        case Category::Config: {
            fs::create_directories(dir, ec);
            const std::string path = dir + "/" +
                                     std::string(category_short(category_)) +
                                     "_" + std::to_string(index) + ".txt";
            std::ofstream f(path);
            const ja::ResourceItem& item =
                items_[static_cast<size_t>(index)];
            f << item.label << "\n" << item.detail << "\n";
            r = ja::success("info -> " + path);
            break;
        }
        default:
            r = ja::failure("nothing to export");
            break;
    }
    say(r.text, !r.ok);
}

void ResourceScreen::run_export(Engine& engine) {
    if (items_.empty()) {
        say("NOTHING TO EXPORT", true);
        return;
    }
    const std::string dir = prompt_text_.empty() ? ctx_.out_dir
                                                 : prompt_text_;
    int count = 0;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (selected_[i]) {
            export_item(engine, items_[i].index, dir);
            ++count;
        }
    }
    if (!count) {
        export_item(engine, items_[static_cast<size_t>(cursor_)].index, dir);
        count = 1;
    }
    say(std::to_string(count) + " item(s) exported -> " + dir);
}

void ResourceScreen::import_item(Engine& engine, int index,
                                 const std::string& path) {
    (void)engine;
    ja::Result r;
    switch (category_) {
        case Category::Tiles: {
            const std::string new_sha = ctx_.sha_path + ".new";
            const std::string new_dma = ctx_.dma_path + ".new";
            r = ja::import_tile(index, ctx_.sha_path, ctx_.dma_path,
                                ctx_.palette, path, new_sha, new_dma);
            if (r.ok) {
                ja::backup_file(ctx_.sha_path, r.text);
                ja::backup_file(ctx_.dma_path, r.text);
                std::error_code e1, e2;
                fs::rename(new_sha, ctx_.sha_path, e1);
                fs::rename(new_dma, ctx_.dma_path, e2);
                if (e1 || e2) {
                    r = ja::failure("cannot replace .sha/.dma");
                }
            }
            break;
        }
        case Category::Shapes: {
            const std::string new_sha = ctx_.sha_path + ".new";
            r = ja::import_sprite_frame(ctx_.sha_path, index, frame_,
                                        ctx_.palette, path, new_sha);
            if (r.ok) {
                ja::backup_file(ctx_.sha_path, r.text);
                std::error_code ec;
                fs::rename(new_sha, ctx_.sha_path, ec);
                if (ec) {
                    r = ja::failure("cannot replace .sha");
                }
            }
            break;
        }
        case Category::Sfx: {
            const std::string new_vcl = ctx_.vcl_path + ".new";
            r = ja::import_sfx_wav(ctx_.vcl_path, index, path, new_vcl);
            if (r.ok) {
                ja::backup_file(ctx_.vcl_path, r.text);
                std::error_code ec;
                fs::rename(new_vcl, ctx_.vcl_path, ec);
                if (ec) {
                    r = ja::failure("cannot replace .vcl");
                }
            }
            break;
        }
        case Category::Pages: {
            const std::string new_vcl = ctx_.vcl_path + ".new";
            r = ja::import_text_page(ctx_.vcl_path, index, path, new_vcl);
            if (r.ok) {
                ja::backup_file(ctx_.vcl_path, r.text);
                std::error_code ec;
                fs::rename(new_vcl, ctx_.vcl_path, ec);
                if (ec) {
                    r = ja::failure("cannot replace .vcl");
                }
            }
            break;
        }
        default:
            r = ja::failure("no import for " +
                            std::string(category_name(category_)));
            break;
    }
    say(r.text, !r.ok);
}

void ResourceScreen::run_import(Engine& engine) {
    if (items_.empty()) {
        say("NOTHING TO IMPORT INTO", true);
        return;
    }
    const std::string path = prompt_text_;
    if (path.empty()) {
        say("IMPORT NEEDS A FILE PATH", true);
        return;
    }
    for (size_t i = 0; i < items_.size(); ++i) {
        if (selected_[i]) {
            import_item(engine, items_[i].index, path);
        }
    }
    if (!std::any_of(selected_.begin(), selected_.end(),
                     [](bool b) { return b; })) {
        import_item(engine, items_[static_cast<size_t>(cursor_)].index, path);
    }
}

bool ResourceScreen::handle_text(const char* text) {
    if (!prompt_) {
        return false;
    }
    prompt_text_ += text;
    return true;
}

bool ResourceScreen::handle_key(Uint32 scancode, bool repeat, Engine& engine) {
    const Uint32 repeatable = SDL_SCANCODE_UP | SDL_SCANCODE_DOWN;
    if (repeat && !(scancode & repeatable)) {
        return false;
    }
    if (prompt_) {
        if (scancode == SDL_SCANCODE_ESCAPE) {
            prompt_ = false;
            say("CANCELLED");
        } else if (scancode == SDL_SCANCODE_RETURN ||
                   scancode == SDL_SCANCODE_KP_ENTER) {
            const std::string path = prompt_text_;
            const bool export_mode = pending_export_;
            prompt_ = false;
            prompt_text_.clear();
            if (export_mode) {
                run_export(engine);
            } else {
                // run_import reads prompt_text_, so restore it for the call.
                prompt_text_ = path;
                run_import(engine);
                prompt_text_.clear();
            }
        } else if (scancode == SDL_SCANCODE_BACKSPACE) {
            if (!prompt_text_.empty()) {
                prompt_text_.pop_back();
            }
        }
        return true;
    }
    switch (scancode) {
        case SDL_SCANCODE_F1:
            want_main_ = true;
            return true;
        case SDL_SCANCODE_ESCAPE:
            want_main_ = true;
            return true;
        case SDL_SCANCODE_F2:
            prompt_ = true;
            pending_export_ = true;
            prompt_text_ = ctx_.out_dir;
            return true;
        case SDL_SCANCODE_F3:
            prompt_ = true;
            pending_export_ = false;
            prompt_text_.clear();
            return true;
        case SDL_SCANCODE_UP:
            if (grid_mode()) {
                frame_ = std::max(0, frame_ - grid_cols_);
            } else {
                cursor_ = std::max(0, cursor_ - 1);
            }
            return true;
        case SDL_SCANCODE_DOWN:
            if (grid_mode()) {
                frame_ = std::min(grid_shown_ - 1, frame_ + grid_cols_);
            } else {
                cursor_ = std::min(static_cast<int>(items_.size()) - 1,
                                   cursor_ + 1);
            }
            return true;
        case SDL_SCANCODE_PAGEUP:
            if (!grid_mode()) {
                cursor_ = std::max(0, cursor_ - std::max(1, rows_));
            }
            return true;
        case SDL_SCANCODE_PAGEDOWN:
            if (!grid_mode()) {
                cursor_ = std::min(static_cast<int>(items_.size()) - 1,
                                   cursor_ + std::max(1, rows_));
            }
            return true;
        case SDL_SCANCODE_LEFT:
            if (grid_mode()) {
                frame_ = std::max(0, frame_ - 1);
            } else {
                category_ = static_cast<Category>(
                    (static_cast<int>(category_) - 1 + kCategoryCount) %
                    kCategoryCount);
                rebuild_current(engine);
            }
            return true;
        case SDL_SCANCODE_RIGHT:
            if (grid_mode()) {
                frame_ = std::min(grid_shown_ - 1, frame_ + 1);
            } else {
                category_ = static_cast<Category>(
                    (static_cast<int>(category_) + 1) % kCategoryCount);
                rebuild_current(engine);
            }
            return true;
        case SDL_SCANCODE_X:
        case SDL_SCANCODE_S:  // the on-screen hint says "S TAG"
            if (!items_.empty()) {
                toggle_selected();
                say(std::string(selected_[static_cast<size_t>(cursor_)]
                                    ? "TAGGED "
                                    : "UNTAGGED ") +
                    items_[static_cast<size_t>(cursor_)].label);
            }
            return true;
        case SDL_SCANCODE_SPACE:
            if (!grid_mode()) {
                play_or_advance(engine);
            }
            return true;
        case SDL_SCANCODE_A:
            select_all();
            return true;
        case SDL_SCANCODE_D:
            clear_selected();
            return true;
        case SDL_SCANCODE_G:
            toggle_grid();
            return true;
        case SDL_SCANCODE_F5:
            rebuild_current(engine);
            return true;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
            run_export(engine);
            return true;
        default:
            return false;
    }
}

bool ResourceScreen::handle_click(int fx, int fy, bool right,
                                  Engine& engine) {
    const int ts = ts_;
    // Grid view: each cell is an individual shape frame.  Clicking one selects
    // that frame for export/import instead of just highlighting the entry.
    if (grid_mode() && fx >= grid_x_ && fy >= grid_y_) {
        const int col = (fx - grid_x_) / grid_cw_;
        const int row = (fy - grid_y_) / grid_ch_;
        const int cell = row * grid_cols_ + col;
        if (col >= 0 && col < grid_cols_ && cell >= 0 &&
            cell < grid_shown_) {
            frame_ = cell;
            say("FRAME " + std::to_string(frame_) + " SELECTED");
            return true;
        }
    }
    const int tab_w = 26 * ts;
    if (fy >= 13 * ts && fy < 22 * ts) {
        const int idx = (fx - 2 * ts) / tab_w;
        if (idx >= 0 && idx < kCategoryCount) {
            category_ = static_cast<Category>(idx);
            rebuild_current(engine);
            return true;
        }
    }
    if (fx >= list_x_ && fx < list_x_ + list_w_ && fy >= list_y_ &&
        fy < list_y_ + rows_ * row_h_) {
        const int start = std::max(0, std::min(
            cursor_ - rows_ + 1,
            static_cast<int>(items_.size()) - rows_));
        const int row = start + (fy - list_y_) / row_h_;
        if (row >= 0 && row < static_cast<int>(items_.size())) {
            cursor_ = row;
            // Left click on the checkbox, or a right click anywhere on the
            // row, marks/unmarks it.  A plain left click only moves the cursor.
            const bool on_checkbox = fx < list_x_ + 24 * ts;
            if (right || on_checkbox) {
                toggle_selected();
                say(std::string(selected_[static_cast<size_t>(row)]
                                    ? "TAGGED "
                                    : "UNTAGGED ") +
                    items_[static_cast<size_t>(row)].label);
            }
            return true;
        }
    }
    if (fy >= bottom_y_) {
        // Bottom action strip, laid out in the same scaled units as the labels.
        if (fx >= 150 * ts && fx < 240 * ts) {
            prompt_ = true;
            pending_export_ = true;
            prompt_text_ = ctx_.out_dir;
        } else if (fx >= 240 * ts && fx < 330 * ts) {
            prompt_ = true;
            pending_export_ = false;
            prompt_text_.clear();
        } else if (fx >= 330 * ts && fx < 420 * ts) {
            play_or_advance(engine);
        }
        return true;
    }
    return true;
}
