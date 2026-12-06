// Native PSP presentation.
//
// The 320x200 indexed frame is scaled straight into a cached RGB565 staging
// buffer through a 256-entry palette LUT, then copied once to a double-buffered
// sceDisplay framebuffer.  SDL is used for events, controller and audio only.

#include "screen.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include <pspdisplay.h>
#include <pspkernel.h>
#include <vram.h>

#include "platform_paths.h"
#include "scaler.h"

namespace {

constexpr int kScreenW = 480;
constexpr int kScreenH = 272;
constexpr int kPitch = 512;  // PSP framebuffer rows are 512 pixels wide
constexpr size_t kFrameBytes =
    static_cast<size_t>(kPitch) * kScreenH * sizeof(uint16_t);

// PSP colour words are ABGR (GU_RGBA(r,g,b,a) == (a<<24)|(b<<16)|(g<<8)|r),
// so 5650 is BGR565: blue in the high five bits, red in the low five.
inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((static_cast<uint32_t>(b) >> 3) << 11) |
                                 ((static_cast<uint32_t>(g) >> 2) << 5) |
                                 (static_cast<uint32_t>(r) >> 3));
}

class ScreenPsp final : public Screen {
public:
    ~ScreenPsp() override { shutdown(); }

    bool init(int pixel_w, int pixel_h, int mode, std::string& err) override {
        (void)pixel_w;
        (void)pixel_h;
        (void)mode;
        front_ = static_cast<uint16_t*>(vramalloc(kFrameBytes));
        back_ = static_cast<uint16_t*>(vramalloc(kFrameBytes));
        if (!front_ || !back_) {
            err = "vramalloc failed for the PSP framebuffers";
            shutdown();
            return false;
        }
        // Per-pixel 16-bit stores into VRAM are far too slow; build the frame
        // in cached RAM and copy it to VRAM with one wide block transfer.
        ram_ = new uint16_t[kFrameBytes / sizeof(uint16_t)];
        last_px_.resize(320u * 200u);
        std::memset(front_, 0, kFrameBytes);
        std::memset(back_, 0, kFrameBytes);
        std::memset(ram_, 0, kFrameBytes);
        sceDisplaySetFrameBuf(front_, kPitch, PSP_DISPLAY_PIXEL_FORMAT_565,
                              PSP_DISPLAY_SETBUF_NEXTFRAME);
        inited_ = true;
        jill_paths::trace("psp screen: ready %dx%d 16bpp", kScreenW, kScreenH);
        return true;
    }

    void apply(int pixel_w, int pixel_h, int mode, int display_w,
                int display_h) override {
        (void)pixel_w;
        (void)pixel_h;
        (void)mode;
        (void)display_w;
        (void)display_h;
    }

    void present(const uint32_t* argb, int w, int h) override {
        if (!inited_ || !argb || w <= 0 || h <= 0) {
            return;
        }
        const jill_scale::Fit fit =
            jill_scale::compute_fit(w, h, kScreenW, kScreenH, scale_mode_);
        if (fit.w <= 0 || fit.h <= 0) {
            return;
        }
        const uint64_t t0 = sceKernelGetSystemTimeWide();
        ensure_tables(w, fit.w);
        std::memset(ram_, 0, kFrameBytes);
        const uint64_t t1 = sceKernelGetSystemTimeWide();
        for (int y = 0; y < fit.h; ++y) {
            const int sy = std::min(h - 1, (y * h) / fit.h);
            const uint32_t* src = argb + static_cast<size_t>(sy) * w;
            uint16_t* dst =
                ram_ + static_cast<size_t>(fit.y + y) * kPitch + fit.x;
            for (int x = 0; x < fit.w; ++x) {
                const uint32_t c = src[src_x_[static_cast<size_t>(x)]];
                *dst++ = rgb565(static_cast<uint8_t>(c >> 16),
                                static_cast<uint8_t>(c >> 8),
                                static_cast<uint8_t>(c));
            }
        }
        const uint64_t t2 = sceKernelGetSystemTimeWide();
        std::memcpy(back_, ram_, kFrameBytes);
        const uint64_t t3 = sceKernelGetSystemTimeWide();
        sceDisplaySetFrameBuf(back_, kPitch, PSP_DISPLAY_PIXEL_FORMAT_565,
                              PSP_DISPLAY_SETBUF_NEXTFRAME);
        std::swap(front_, back_);
        const uint64_t t4 = sceKernelGetSystemTimeWide();
        log_timings(t1 - t0, t2 - t1, t3 - t2, t4 - t3);
    }

    // Fast path: no 32-bit ARGB expansion, no filter pass, and no flip at all
    // when the indexed frame and palette are unchanged (common at high_fps).
    void present_indexed(const uint8_t* px, int w, int h,
                         const uint8_t* palette) override {
        if (!inited_ || !px || !palette || w <= 0 || h <= 0) {
            return;
        }
        const size_t pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
        if (have_last_ && last_w_ == w && last_h_ == h &&
            std::memcmp(px, last_px_.data(), pixels) == 0 &&
            std::memcmp(palette, last_pal_, sizeof(last_pal_)) == 0) {
            return;
        }
        const jill_scale::Fit fit =
            jill_scale::compute_fit(w, h, kScreenW, kScreenH, scale_mode_);
        if (fit.w <= 0 || fit.h <= 0) {
            return;
        }
        const uint64_t t0 = sceKernelGetSystemTimeWide();
        ensure_lut(palette);
        ensure_tables(w, fit.w);
        std::memset(ram_, 0, kFrameBytes);
        const uint64_t t1 = sceKernelGetSystemTimeWide();
        for (int y = 0; y < fit.h; ++y) {
            const int sy = std::min(h - 1, (y * h) / fit.h);
            const uint8_t* src = px + static_cast<size_t>(sy) * w;
            uint16_t* dst =
                ram_ + static_cast<size_t>(fit.y + y) * kPitch + fit.x;
            for (int x = 0; x < fit.w; ++x) {
                *dst++ = lut_[src[src_x_[static_cast<size_t>(x)]]];
            }
        }
        const uint64_t t2 = sceKernelGetSystemTimeWide();

        std::memcpy(back_, ram_, kFrameBytes);
        const uint64_t t3 = sceKernelGetSystemTimeWide();
        sceDisplaySetFrameBuf(back_, kPitch, PSP_DISPLAY_PIXEL_FORMAT_565,
                              PSP_DISPLAY_SETBUF_NEXTFRAME);
        std::swap(front_, back_);
        const uint64_t t4 = sceKernelGetSystemTimeWide();

        if (pixels <= last_px_.size()) {
            std::memcpy(last_px_.data(), px, pixels);
        } else {
            last_px_.assign(px, px + pixels);
        }
        std::memcpy(last_pal_, palette, sizeof(last_pal_));
        last_w_ = w;
        last_h_ = h;
        have_last_ = true;
        log_timings(t1 - t0, t2 - t1, t3 - t2, t4 - t3);
    }

    // No vblank wait: the main loop's high_fps timer paces presentation.
    bool presents_synced() const override { return false; }

    void set_scale_mode(int mode) override {
        if (mode < jill_scale::kInteger || mode > jill_scale::kFill) {
            mode = jill_scale::kInteger;
        }
        scale_mode_ = mode;
    }

    void set_title(const char* title) override { (void)title; }

    void shutdown() override {
        delete[] ram_;
        ram_ = nullptr;
        if (front_) {
            vfree(front_);
            front_ = nullptr;
        }
        if (back_) {
            vfree(back_);
            back_ = nullptr;
        }
        inited_ = false;
    }

private:
    void ensure_lut(const uint8_t* pal) {
        if (lut_valid_ &&
            std::memcmp(lut_pal_, pal, sizeof(lut_pal_)) == 0) {
            return;
        }
        for (int i = 0; i < 256; ++i) {
            lut_[static_cast<size_t>(i)] =
                rgb565(pal[i * 3 + 0], pal[i * 3 + 1], pal[i * 3 + 2]);
        }
        std::memcpy(lut_pal_, pal, sizeof(lut_pal_));
        lut_valid_ = true;
    }

    void ensure_tables(int w, int fit_w) {
        if (cache_w_ == w && cache_fit_w_ == fit_w) {
            return;
        }
        src_x_.resize(static_cast<size_t>(fit_w));
        for (int x = 0; x < fit_w; ++x) {
            src_x_[static_cast<size_t>(x)] = std::min(w - 1, (x * w) / fit_w);
        }
        cache_w_ = w;
        cache_fit_w_ = fit_w;
    }

    void log_timings(uint64_t clear, uint64_t scale, uint64_t copy,
                     uint64_t flip) {
        clear_us_ += clear;
        scale_us_ += scale;
        copy_us_ += copy;
        flip_us_ += flip;
        if (++timed_ >= 30) {
            jill_paths::trace(
                "psp present: clear=%u scale=%u copy=%u flip=%u us (avg)",
                static_cast<unsigned>(clear_us_ / timed_),
                static_cast<unsigned>(scale_us_ / timed_),
                static_cast<unsigned>(copy_us_ / timed_),
                static_cast<unsigned>(flip_us_ / timed_));
            clear_us_ = scale_us_ = copy_us_ = flip_us_ = 0;
            timed_ = 0;
        }
    }

    uint16_t* front_ = nullptr;
    uint16_t* back_ = nullptr;
    uint16_t* ram_ = nullptr;  // cached staging buffer
    bool inited_ = false;
    int scale_mode_ = jill_scale::kFractional;
    std::vector<int> src_x_;
    int cache_w_ = 0;
    int cache_fit_w_ = 0;
    std::vector<uint8_t> last_px_;
    uint8_t last_pal_[768] = {};
    int last_w_ = 0;
    int last_h_ = 0;
    bool have_last_ = false;
    uint16_t lut_[256] = {};
    uint8_t lut_pal_[768] = {};
    bool lut_valid_ = false;
    uint64_t clear_us_ = 0;
    uint64_t scale_us_ = 0;
    uint64_t copy_us_ = 0;
    uint64_t flip_us_ = 0;
    unsigned timed_ = 0;
};

}  // namespace

std::unique_ptr<Screen> create_screen_psp() {
    return std::unique_ptr<Screen>(new ScreenPsp());
}
