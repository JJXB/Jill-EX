#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "board.h"

// Asset import/export operations shared by the Jill Studio GUI.  These are a
// C++ port of the file-format logic in jill_extractor.py / jill_import.py /
// jill_editor.py; the on-disk formats are unchanged, so files remain usable by
// the original tools and the DOS games.
namespace jill_assets {

struct Result {
    bool ok = false;
    std::string text;
};

inline Result success(const std::string& text) { return {true, text}; }
inline Result failure(const std::string& text) { return {false, text}; }

// 768-byte VGA DAC palette: built-in ramp, optionally overridden by the
// episode's .pal file.
void default_palette(uint8_t out[768]);
bool load_palette_file(const std::string& path, uint8_t out[768]);

// Convert palette indices to RGBA and back (nearest colour in the DAC).
void indexed_to_rgba(const uint8_t* idx, uint8_t* rgba, int count,
                     const uint8_t pal[768]);
uint8_t nearest_palette_index(uint8_t r, uint8_t g, uint8_t b,
                              const uint8_t pal[768]);

// Timestamped .bak next to an existing file, like jill_editor.backup_targets.
bool backup_file(const std::string& path, std::string& err);

// --- board render ---------------------------------------------------------
Result export_board_render(const Board& board, const std::string& sha_path,
                           const std::string& dma_path, const uint8_t pal[768],
                           const std::string& path);
Result import_board_render(Board& board, const std::string& sha_path,
                           const std::string& dma_path, const uint8_t pal[768],
                           const std::string& png);

// --- tiles and sprites ----------------------------------------------------
Result export_tile(int tile_id, const std::string& sha_path,
                   const std::string& dma_path, const uint8_t pal[768],
                   const std::string& path);
Result import_tile(int tile_id, const std::string& sha_path,
                   const std::string& dma_path, const uint8_t pal[768],
                   const std::string& png, const std::string& out_sha,
                   const std::string& out_dma);

Result export_sprite_frame(const std::string& sha_path, int entry, int frame,
                           const uint8_t pal[768], const std::string& path);
Result import_sprite_frame(const std::string& sha_path, int entry, int frame,
                           const uint8_t pal[768], const std::string& png,
                           const std::string& out_sha);

Result export_sprite_entry(const std::string& sha_path, int entry,
                           const uint8_t pal[768], const std::string& dir);

// --- palettes -------------------------------------------------------------
Result export_palette(const std::string& sha_path, int entry,
                      const uint8_t pal[768], const std::string& path);
Result import_palette(const std::string& sha_path, int entry,
                      const uint8_t pal[768], const std::string& in_path,
                      const std::string& out_sha);

// --- VCL sampled sound / text pages --------------------------------------
Result export_sfx_wav(const std::string& vcl_path, int slot,
                      const std::string& path);
Result import_sfx_wav(const std::string& vcl_path, int slot,
                      const std::string& wav, const std::string& out_vcl);
Result export_all_sfx(const std::string& vcl_path, const std::string& dir);
Result export_text_page(const std::string& vcl_path, int page,
                        const std::string& path);
Result import_text_page(const std::string& vcl_path, int page,
                        const std::string& txt, const std::string& out_vcl);
Result export_text_pages(const std::string& vcl_path, const std::string& dir);

// --- portrait and font ----------------------------------------------------
Result export_portrait(const std::string& sha_path, const uint8_t pal[768],
                       const std::string& path);
Result import_portrait(const std::string& sha_path, const uint8_t pal[768],
                       const std::string& png, const std::string& out_sha);
Result export_font(const std::string& sha_path, const uint8_t pal[768],
                   const std::string& dir);
Result import_font(const std::string& sha_path, const uint8_t pal[768],
                   const std::string& sheet, const std::string& out_sha);

// --- music (renders through the built port, as jill_extractor does) -------
Result export_music_wav(const std::string& jill_exe, const std::string& game_id,
                        const std::string& data_dir, const std::string& track,
                        const std::string& path, double seconds);
Result export_music_all(const std::string& jill_exe, const std::string& game_id,
                        const std::string& data_dir, const std::string& dir,
                        double seconds);

// One-click reference pack (the external/<id> tree) with selectable sections.
struct PackOptions {
    bool tiles = true;
    bool palettes = true;
    bool text_pages = true;
    bool sfx = true;
    bool fonts = true;
    bool portrait = true;
    bool music = true;
    bool board_previews = true;
    double music_seconds = 60.0;
};
Result export_pack(const std::string& game_id, const std::string& data_dir,
                   const std::string& sha_path, const std::string& dma_path,
                   const std::string& vcl_path, const std::string& jill_exe,
                   const std::vector<std::string>& boards,
                   const uint8_t pal[768], const std::string& out_dir,
                   const PackOptions& opt);

// --- resource browser support ---------------------------------------------
struct ResourceItem {
    std::string label;
    std::string detail;
    int index = 0;
};

// Raw data needed by the Resource Manager's previews.  Indexes are palette
// indices (0 is the transparent key); PCM is unsigned 8-bit mono.
struct ShapePreview {
    std::vector<uint8_t> px;
    int w = 0;
    int h = 0;
    int frames = 0;
};

std::vector<ResourceItem> list_tiles(const std::string& dma_path);
std::vector<ResourceItem> list_shapes(const std::string& sha_path);
std::vector<ResourceItem> list_sfx(const std::string& vcl_path);
std::vector<ResourceItem> list_pages(const std::string& vcl_path);
std::vector<ResourceItem> list_music(const std::string& data_dir);
std::vector<ResourceItem> list_config(const std::string& data_dir);

bool shape_preview(const std::string& sha_path, int entry, int frame,
                   ShapePreview& out, std::string& err);
bool sfx_preview(const std::string& vcl_path, int slot,
                 std::vector<uint8_t>& pcm, int& rate, std::string& err);
std::string page_preview(const std::string& vcl_path, int page);
bool wav_load(const std::string& path, std::vector<uint8_t>& pcm, int& rate,
              std::string& err);

}  // namespace jill_assets
