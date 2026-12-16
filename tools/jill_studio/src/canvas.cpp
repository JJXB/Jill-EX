#include "canvas.h"

#include <algorithm>
#include <cstring>

#include "shapes.h"

bool StudioCanvas::resize(int w, int h) {
    w_ = std::max(1, w);
    h_ = std::max(1, h);
    px_.assign(static_cast<size_t>(w_) * h_, 0xFF000000u);
    return true;
}

void StudioCanvas::set_palette(const uint8_t rgb[768]) {
    std::memcpy(palette_, rgb, sizeof(palette_));
    for (int i = 0; i < 256; ++i) {
        argb_[i] = 0xFF000000u |
                   (static_cast<uint32_t>(palette_[i * 3 + 0]) << 16) |
                   (static_cast<uint32_t>(palette_[i * 3 + 1]) << 8) |
                   static_cast<uint32_t>(palette_[i * 3 + 2]);
    }
}

void StudioCanvas::set_font(ShapeBank& bank) {
    glyphs_.clear();
    glyphs_.resize(128);
    glyph_w_ = 6;
    glyph_h_ = 8;
    for (int c = 0; c < 128; ++c) {
        const ShapeFrame* f = bank.frame(2, c);
        if (!f || f->w <= 0 || f->h <= 0) {
            continue;
        }
        glyph_w_ = std::max(glyph_w_, f->w);
        glyph_h_ = std::max(glyph_h_, f->h);
        glyphs_[static_cast<size_t>(c)] = f->px;
    }
}

void StudioCanvas::clear(uint32_t argb) {
    std::fill(px_.begin(), px_.end(), argb);
}

void StudioCanvas::put(int x, int y, uint8_t index) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) {
        return;
    }
    px_[static_cast<size_t>(y) * w_ + x] = argb_[index & 0xFF];
}

void StudioCanvas::fill_rect(int x, int y, int w, int h, uint8_t index) {
    const uint32_t colour = argb_[index & 0xFF];
    for (int yy = std::max(0, y); yy < std::min(h_, y + h); ++yy) {
        const size_t base = static_cast<size_t>(yy) * w_;
        for (int xx = std::max(0, x); xx < std::min(w_, x + w); ++xx) {
            px_[base + xx] = colour;
        }
    }
}

void StudioCanvas::draw_shape(const std::vector<uint8_t>& glyph, int gw,
                              int gh, int x, int y, uint8_t colour,
                              bool transparent) {
    const uint32_t c = argb_[colour & 0xFF];
    const int scale = text_scale_;
    for (int sy = 0; sy < gh; ++sy) {
        for (int sx = 0; sx < gw; ++sx) {
            const size_t at = static_cast<size_t>(sy) * gw + sx;
            if (at >= glyph.size()) {
                continue;
            }
            const uint8_t p = glyph[at];
            if (transparent && (p == 0 || p == 3)) {
                continue;
            }
            for (int dy = 0; dy < scale; ++dy) {
                for (int dx = 0; dx < scale; ++dx) {
                    const int px = x + sx * scale + dx;
                    const int py = y + sy * scale + dy;
                    if (px >= 0 && py >= 0 && px < w_ && py < h_) {
                        px_[static_cast<size_t>(py) * w_ + px] = c;
                    }
                }
            }
        }
    }
}

void StudioCanvas::draw_text(int x, int y, uint8_t colour, const char* s) {
    if (!s) {
        return;
    }
    const int advance = (glyph_w_ + 1) * text_scale_;
    int cx = x;
    for (int i = 0; s[i]; ++i) {
        const unsigned char ch = static_cast<unsigned char>(s[i]) & 0x7F;
        if (ch < glyphs_.size()) {
            draw_shape(glyphs_[ch], glyph_w_, glyph_h_, cx, y, colour, true);
        }
        cx += advance;
    }
}

void StudioCanvas::blit_indexed_rect(const uint8_t* fb, int fb_w,
                                     int sx, int sy, int sw, int sh,
                                     int x, int y, int scale) {
    for (int fy = 0; fy < sh; ++fy) {
        for (int fx = 0; fx < sw; ++fx) {
            const uint8_t index =
                fb[static_cast<size_t>(sy + fy) * fb_w + (sx + fx)];
            const uint32_t c = argb_[index & 0xFF];
            for (int dy = 0; dy < scale; ++dy) {
                const int py = y + fy * scale + dy;
                if (py < 0 || py >= h_) {
                    continue;
                }
                const size_t row = static_cast<size_t>(py) * w_;
                for (int dx = 0; dx < scale; ++dx) {
                    const int px = x + fx * scale + dx;
                    if (px >= 0 && px < w_) {
                        px_[row + px] = c;
                    }
                }
            }
        }
    }
}

void StudioCanvas::blit_indexed(const uint8_t* fb, int fb_w, int fb_h,
                                int x, int y, int scale) {
    for (int fy = 0; fy < fb_h; ++fy) {
        for (int fx = 0; fx < fb_w; ++fx) {
            const uint8_t index =
                fb[static_cast<size_t>(fy) * fb_w + fx];
            const uint32_t c = argb_[index & 0xFF];
            for (int dy = 0; dy < scale; ++dy) {
                const int py = y + fy * scale + dy;
                if (py < 0 || py >= h_) {
                    continue;
                }
                const size_t row = static_cast<size_t>(py) * w_;
                for (int dx = 0; dx < scale; ++dx) {
                    const int px = x + fx * scale + dx;
                    if (px >= 0 && px < w_) {
                        px_[row + px] = c;
                    }
                }
            }
        }
    }
}
