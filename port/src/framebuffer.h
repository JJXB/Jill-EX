#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

// The original renders into a 320x200 8-bit page (mode 13h).  The port keeps
// that exact framebuffer and only converts at present time, so all coordinates
// and shape blits match the DOS version.
struct Framebuffer {
    // 320 is the original mode-13h width.  Widescreen widens the game view
    // (more tiles visible) while keeping DOS's non-square pixels.  All drawing
    // code reads the runtime W, so set_width() must be called before a
    // framebuffer is constructed (existing ones can use resize()).
    static int W;
    // The game always uses the original 200-line page.  The studio maker makes
    // this runtime-adjustable so its board view can fill a resized window with
    // more tile rows; nothing in the game calls set_height()/set_size().
    static int H;
    static void set_width(int v) { W = (v >= 320 && v <= 640) ? v : 320; }
    static void set_height(int v) { H = (v >= 200 && v <= 1200) ? v : 200; }
    // Free-form sizing for the standalone studio editor: no mode-13h or
    // widescreen-multiple limits.  The game never calls this.
    static void set_size(int w, int h) {
        W = w > 0 ? w : 320;
        H = h > 0 ? h : 200;
    }

    std::vector<uint8_t> px;
    // Normally W x H.  The zoomed-world pass uses a larger offscreen buffer;
    // the helpers below honour the instance size so all shape blits land in it.
    int w = W;
    int h = H;

    Framebuffer() : px(static_cast<size_t>(W) * H, 0) {}

    void resize() {
        w = W;
        h = H;
        px.assign(static_cast<size_t>(W) * H, 0);
    }

    void resize(int nw, int nh) {
        w = std::max(1, nw);
        h = std::max(1, nh);
        px.assign(static_cast<size_t>(w) * h, 0);
    }

    void clear(uint8_t c = 0) { std::memset(px.data(), c, px.size()); }

    void put(int x, int y, uint8_t c) {
        if (static_cast<unsigned>(x) < static_cast<unsigned>(w) &&
            static_cast<unsigned>(y) < static_cast<unsigned>(h)) {
            px[static_cast<size_t>(y) * w + x] = c;
        }
    }

    uint8_t get(int x, int y) const {
        if (static_cast<unsigned>(x) < static_cast<unsigned>(w) &&
            static_cast<unsigned>(y) < static_cast<unsigned>(h)) {
            return px[static_cast<size_t>(y) * w + x];
        }
        return 0;
    }

    void fill_rect(int x, int y, int rw, int rh, uint8_t c) {
        for (int yy = y; yy < y + rh; ++yy) {
            for (int xx = x; xx < x + rw; ++xx) {
                put(xx, yy, c);
            }
        }
    }
};

// The shipped games use the standard VGA default palette (index -> 6-bit RGB
// ramp).  A 768-byte .pal override can replace it at run time; the real
// palette load path is not documented yet [open].
void vga_default_palette(uint8_t rgb[768]);
