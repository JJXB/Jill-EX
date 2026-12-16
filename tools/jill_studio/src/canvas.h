#pragma once
#include <cstdint>
#include <string>
#include <vector>

class ShapeBank;

// Studio-owned RGBA canvas.  Unlike the engine's fixed 320x200 Framebuffer,
// this can grow with the window, so the studio can show more list rows and a
// larger preview on a big screen.  The game itself keeps using Framebuffer.
class StudioCanvas {
public:
    bool resize(int w, int h);
    int width() const { return w_; }
    int height() const { return h_; }
    int text_scale() const { return text_scale_; }
    void set_text_scale(int scale) { text_scale_ = scale < 1 ? 1 : scale; }
    void set_palette(const uint8_t rgb[768]);
    void set_font(ShapeBank& bank);
    const std::vector<uint32_t>& pixels() const { return px_; }

    void clear(uint32_t argb = 0xFF000000u);
    // All colour arguments are VGA palette indices; set_palette maps them.
    void put(int x, int y, uint8_t index);
    void fill_rect(int x, int y, int w, int h, uint8_t index);
    // Text and shapes come from the episode's .sha font/shape bank.
    void draw_text(int x, int y, uint8_t colour, const char* s);
    void draw_shape(const std::vector<uint8_t>& glyph, int gw, int gh,
                    int x, int y, uint8_t colour, bool transparent);

    // Scale-blit an engine framebuffer (used for the embedded maker view).
    void blit_indexed(const uint8_t* fb, int fb_w, int fb_h,
                      int x, int y, int scale);
    void blit_indexed_rect(const uint8_t* fb, int fb_w,
                           int sx, int sy, int sw, int sh,
                           int x, int y, int scale);

private:
    int w_ = 320;
    int h_ = 200;
    int text_scale_ = 1;
    uint8_t palette_[768] = {};
    uint32_t argb_[256] = {};
    std::vector<std::vector<uint8_t>> glyphs_;  // .sha entry 2, chars 0..127
    int glyph_w_ = 6;
    int glyph_h_ = 8;
    std::vector<uint32_t> px_;
};
