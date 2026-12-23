#include "app.h"

#include "config.h"

#include <algorithm>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "audio.h"
#include "editor.h"
#include "engine.h"
#include "extaudio.h"
#include "external.h"
#include "framebuffer.h"
#include "game.h"
#include "platform_except.h"
#include "platform_fs.h"
#include "platform_paths.h"
#include "profile.h"
#include "screen.h"
#include "textkey.h"
#include "timing.h"

#ifdef JILL_XBOX
#include <hal/video.h>
#endif

#ifdef JILL_HAVE_SDL
#include <SDL.h>
#endif

#ifdef JILL_PS4
#include "../ps4/ps4_pad.h"

#include <unistd.h>
#endif

#ifdef JILL_PSP
#include <pspkernel.h>

#include "../psp/psp_pad.h"
#endif

#ifdef JILL_VITA
#include "../vita/vita_ime.h"
#endif

#ifdef JILL_ANDROID
#include "touch.h"
#endif

namespace {

// Stereo output is currently disabled entirely.  The rendering code is kept
// for a future revisit, but no menu/CLI/config path can turn it on.
constexpr bool kStereoEnabled = false;

// Android on-screen controls can be switched off for handhelds with physical
// buttons.  Set from Options at run_sdl() startup so menu labels can read it.
bool g_touch_enabled = true;

std::string upper_ascii(const char* s);
std::string player_look_name(const std::vector<GameDef>& games, int look);
std::string player_suit_name(int suit);
void apply_player_look(Engine& engine, const std::vector<GameDef>& games,
                       int look, int suit);

// Merge two full-resolution eye views into the 320x200 presentation buffer.
// Mode 1 = row-interlaced (even = left, odd = right); mode 2 = half-width
// side-by-side (left in the first 160 columns, right in the last 160).
void compose_stereo(Framebuffer& out, const Framebuffer& left,
                    const Framebuffer& right, int mode) {
    if (mode == 1) {
        for (int y = 0; y < Framebuffer::H; ++y) {
            const Framebuffer& src = (y & 1) ? right : left;
            std::memcpy(out.px.data() + static_cast<size_t>(y) * Framebuffer::W,
                        src.px.data() + static_cast<size_t>(y) * Framebuffer::W,
                        Framebuffer::W);
        }
    } else if (mode == 2) {
        const int kHalf = Framebuffer::W / 2;
        for (int y = 0; y < Framebuffer::H; ++y) {
            const size_t row = static_cast<size_t>(y) * Framebuffer::W;
            for (int x = 0; x < kHalf; ++x) {
                out.px[row + static_cast<size_t>(x)] =
                    left.px[row + static_cast<size_t>(x * 2)];
                out.px[row + static_cast<size_t>(kHalf + x)] =
                    right.px[row + static_cast<size_t>(x * 2)];
            }
        }
    } else {
        out.px = left.px;
    }
}

// --- performance / debug overlay (available on every build) ----------------
struct PerfStats {
    double fps = 0.0;
    double frame_ms = 0.0;
    double tick_ms = 0.0;
    double draw_ms = 0.0;
    double render_ms = 0.0;   // engine.render() + overlays
    double conv_ms = 0.0;     // palette -> ARGB + filters
    double present_ms = 0.0;
};

double perf_ema(double cur, double v) {
    return cur <= 0.0 ? v : cur * 0.9 + v * 0.1;
}

void draw_debug_overlay(Framebuffer& fb, Engine& engine, const PerfStats& p,
                        float mix_ms, float mix_budget_ms) {
    char l0[48];
    char l1[48];
    char l2[48];
    char l3[48];
    std::snprintf(l0, sizeof(l0), "PERF %5.1fFPS %5.1fMS", p.fps,
                  p.frame_ms);
    std::snprintf(l1, sizeof(l1), "TICK %4.1f DRAW %4.1f MS", p.tick_ms,
                  p.draw_ms);
    std::snprintf(l2, sizeof(l2), "REND %4.1f CONV %4.1f PRES %4.1f",
                  p.render_ms, p.conv_ms, p.present_ms);
    std::snprintf(l3, sizeof(l3), "AUDIO %4.1f/%4.1f MS", mix_ms,
                  mix_budget_ms);
    fb.fill_rect(1, 0, 198, 39, 0);
    engine.draw_text(fb, 3, 2, 15, l0);
    engine.draw_text(fb, 3, 11, 7, l1);
    engine.draw_text(fb, 3, 20, 7, l2);
    engine.draw_text(fb, 3, 29, 7, l3);
}

// Optional frame-rate counter (VIDEO menu).  It sits at the left end of the
// classic title strip (titles are centred, so the space is free) or just under
// the modern top bar; a black shadow keeps it readable over the patterned
// frame.  The value is the measured presentation rate, not the world tick rate.
#ifdef JILL_ANDROID
// Calibration bar for the Android touch layout editor: drawn into the indexed
// frame so the game font can label the DONE/RESET hit boxes touch.cpp reports.
void draw_touch_layout_bar(Framebuffer& fb, Engine& engine) {
    fb.fill_rect(40, 90, 240, 20, 0);
    fb.fill_rect(touch::kEditResetX, touch::kEditResetY, touch::kEditResetW,
                 touch::kEditResetH, 8);
    fb.fill_rect(touch::kEditDoneX, touch::kEditDoneY, touch::kEditDoneW,
                 touch::kEditDoneH, 8);
    engine.draw_text(fb, touch::kEditResetX + 5, touch::kEditResetY + 4, 15,
                     "RESET");
    engine.draw_text(fb, touch::kEditDoneX + 5, touch::kEditDoneY + 4, 15,
                     "DONE");
    engine.draw_text(fb, 98, 96, 15, "DRAG TO MOVE");
}
#endif

// Approximate input-lag diagnostics.  `interp_ms` is how far behind the
// simulated tick the interpolated frame is; `response_ms` is the age of the
// last input event at the moment this frame was drawn.  Neither is a true
// end-to-end measurement (that needs a capture card / photodiode), but it
// shows whether interpolation is adding a noticeable fraction of a tick.
void draw_input_lag_overlay(Framebuffer& fb, Engine& engine, double interp_ms,
                            double response_ms, double tick_ms) {
    char l0[48];
    char l1[48];
    char l2[48];
    std::snprintf(l0, sizeof(l0), "INPUT LAG");
    std::snprintf(l1, sizeof(l1), "INTERP %5.1fMS %4.2fFR",
                  interp_ms, tick_ms > 0.0 ? interp_ms / tick_ms : 0.0);
    std::snprintf(l2, sizeof(l2), "RESPONSE %5.1fMS %4.2fFR",
                  response_ms, tick_ms > 0.0 ? response_ms / tick_ms : 0.0);
    const int w = 150;
    const int x = Framebuffer::W - w - 2;
    fb.fill_rect(x, 1, w, 30, 0);
    engine.draw_text(fb, x + 2, 2, 15, l0);
    engine.draw_text(fb, x + 2, 11, 7, l1);
    engine.draw_text(fb, x + 2, 20, 7, l2);
}

void draw_fps_counter(Framebuffer& fb, Engine& engine, double fps) {
    if (fps < 0.5) {
        return;  // first frame, no interval measured yet
    }
    char text[16];
    std::snprintf(text, sizeof(text), "%d FPS", static_cast<int>(fps + 0.5));
    const int x = engine.hud_classic() ? 10 : 2;
    const int y = engine.hud_classic() ? 3 : 14;
    engine.draw_text(fb, x + 1, y + 1, 0, text);
    engine.draw_text(fb, x, y, 15, text);
}

#ifdef JILL_HAVE_SDL
// The original NOISEMAKER maps this QWERTY scan order to raw sound slots 1..45
// (the string at 2cff:1246 in the Jill executables).
int noisemaker_slot(SDL_Scancode sc) {
    static const SDL_Scancode kKeys[] = {
        SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
        SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8,
        SDL_SCANCODE_9, SDL_SCANCODE_0, SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS,
        SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R,
        SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I,
        SDL_SCANCODE_O, SDL_SCANCODE_P, SDL_SCANCODE_LEFTBRACKET,
        SDL_SCANCODE_RIGHTBRACKET, SDL_SCANCODE_A, SDL_SCANCODE_S,
        SDL_SCANCODE_D, SDL_SCANCODE_F, SDL_SCANCODE_G, SDL_SCANCODE_H,
        SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_SEMICOLON,
        SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_Z, SDL_SCANCODE_X,
        SDL_SCANCODE_C, SDL_SCANCODE_V, SDL_SCANCODE_B, SDL_SCANCODE_N,
        SDL_SCANCODE_M, SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD,
        SDL_SCANCODE_SLASH};
    for (int i = 0; i < static_cast<int>(sizeof(kKeys) / sizeof(kKeys[0]));
         ++i) {
        if (kKeys[i] == sc) {
            return i + 1;
        }
    }
    return 0;
}

// Noisemaker character -> raw sound slot.  The grid order matches the original
// QWERTY page so this is a direct index into the same bank.
int noisemaker_slot_char(char ch) {
    if (ch >= 'a' && ch <= 'z') {
        ch = static_cast<char>(ch - 'a' + 'A');
    }
    static const char kOrder[] =
        "1234567890-=QWERTYUIOP[]ASDFGHJKL;'ZXCVBNM,./";
    for (int i = 0; kOrder[i] != '\0'; ++i) {
        if (kOrder[i] == ch) {
            return i + 1;
        }
    }
    return 0;
}
#endif

bool load_palette(const std::string& path, uint8_t rgb[768]) {
    vga_default_palette(rgb);
    if (path.empty()) {
        return true;
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        std::fprintf(stderr, "cannot open palette %s\n", path.c_str());
        return false;
    }
    size_t got = std::fread(rgb, 1, 768, f);
    std::fclose(f);
    if (got != 768) {
        std::fprintf(stderr, "%s is not a 768-byte palette\n", path.c_str());
        return false;
    }
    return true;
}

// Resolve a music name from a manifest / CHECKPT string.  Absolute paths are
// used as-is; everything else lives in the game's asset directory.
std::string track_path(const GameDef& g, const std::string& name) {
    if (name.size() > 1 &&
        (name[1] == ':' || name[0] == '/' || name[0] == '\\')) {
        return name;
    }
    return jill_paths::resolve_file(g.data_dir + "/" + name);
}

std::shared_ptr<CmfSong> load_track(const GameDef& g, const std::string& name,
                                    std::string& err) {
    auto song = std::make_shared<CmfSong>();
    const std::string path = track_path(g, name);
    jill_paths::trace("music: %s -> %s", name.c_str(), path.c_str());
    if (!cmf_load(path, *song, err)) {
        return nullptr;
    }
    return song;
}

std::string lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

// OPTIONS > MUSIC PLAYER track list: the game's own *.ddt files, sorted by
// file name.  The title track is added when it lives elsewhere (a pack, or an
// SONG*.ARK bank), so it can still be auditioned.
void scan_music_tracks(const GameDef& g, std::vector<std::string>& out) {
    out.clear();
    std::error_code ec;
    const std::string dir = jill_paths::resolve_file(g.data_dir);
    jill_fs::directory_iterator it(jill_fs::path(dir), ec);
    if (!ec) {
        for (const auto& entry : it) {
            std::error_code file_ec;
            if (!entry.is_regular_file(file_ec) || file_ec) {
                continue;
            }
            const std::string name = entry.path().filename().string();
            const std::string low = lower_ascii(name);
            if (low.size() > 4 &&
                low.compare(low.size() - 4, 4, ".ddt") == 0) {
                out.push_back(name);
            }
        }
    }
    std::sort(out.begin(), out.end(),
              [](const std::string& a, const std::string& b) {
                  return lower_ascii(a) < lower_ascii(b);
              });
    if (!g.title_music.empty()) {
        const std::string low = lower_ascii(g.title_music);
        bool found = false;
        for (const std::string& t : out) {
            if (lower_ascii(t) == low) {
                found = true;
                break;
            }
        }
        if (!found) {
            out.insert(out.begin(), g.title_music);
        }
    }
}

// --- display post-process -------------------------------------------------
// These work on the 320x200 ARGB frame just before it is uploaded.  They are
// deliberately cheap: no shader pipeline, so they also work with SDL's
// software renderer.

// `blur` is a percentage (0..100): 0 leaves the image alone, 100 applies the
// full (1,2,1) horizontal and vertical softening.
void filter_smooth(std::vector<uint32_t>& argb, int w, int h, int blur) {
    if (blur <= 0) {
        return;
    }
    static std::vector<uint32_t> tmp;
    static std::vector<uint32_t> soft;
    tmp.resize(argb.size());
    soft.resize(argb.size());
    for (int y = 0; y < h; ++y) {
        const size_t row = static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const uint32_t l = argb[row + (x > 0 ? x - 1 : x)];
            const uint32_t c = argb[row + x];
            const uint32_t r = argb[row + (x + 1 < w ? x + 1 : x)];
            uint32_t out = 0xFF000000u;
            for (int s = 16; s >= 0; s -= 8) {
                out |= (((l >> s) & 0xFF) + 2 * ((c >> s) & 0xFF) +
                        ((r >> s) & 0xFF)) / 4 << s;
            }
            tmp[row + x] = out;
        }
    }
    for (int y = 0; y < h; ++y) {
        const size_t row = static_cast<size_t>(y) * w;
        const size_t up = static_cast<size_t>(y > 0 ? y - 1 : y) * w;
        const size_t dn = static_cast<size_t>(y + 1 < h ? y + 1 : y) * w;
        for (int x = 0; x < w; ++x) {
            uint32_t out = 0xFF000000u;
            for (int s = 16; s >= 0; s -= 8) {
                const uint32_t bv =
                    (((tmp[up + x] >> s) & 0xFF) +
                     2 * ((tmp[row + x] >> s) & 0xFF) +
                     ((tmp[dn + x] >> s) & 0xFF)) / 4;
                out |= bv << s;
            }
            soft[row + x] = out;
        }
    }
    const int keep = 100 - std::min(100, blur);
    for (int y = 0; y < h; ++y) {
        const size_t row = static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const uint32_t o = argb[row + x];
            const uint32_t s = soft[row + x];
            uint32_t out = 0xFF000000u;
            for (int bit = 16; bit >= 0; bit -= 8) {
                out |= ((((o >> bit) & 0xFF) * keep +
                         ((s >> bit) & 0xFF) * (100 - keep)) / 100) << bit;
            }
            argb[row + x] = out;
        }
    }
}

// mode: 2 = classic CRT, 3 = crisp (tight scanlines, little bloom),
// 4 = blurry (wide bloom).  `blur` scales the classic CRT's horizontal bloom.
void filter_crt(std::vector<uint32_t>& argb, int w, int h, int blur,
                int mode) {
    static std::vector<uint32_t> src;
    src = argb;
    // Fixed point (8-bit) throughout: the old float loop cost ~42 ms per frame
    // on Vita's CPU.  All factors are 0..256 and the per-column table is built
    // once per resolution change.
    const int amount = mode == 3 ? 31
                       : mode == 4 ? 218
                                   : std::max(0, std::min(100, blur)) * 256 / 100;
    const int scan_dark = mode == 3 ? 141 : mode == 4 ? 230 : 184;
    const int vignette = mode == 3 ? 31 : mode == 4 ? 72 : 56;
    const int floor_v = mode == 3 ? 200 : mode == 4 ? 148 : 159;
    static std::vector<int> dx2;
    static int cached_w = 0;
    if (w != cached_w) {
        dx2.resize(w);
        const float inv = 4.0f / static_cast<float>(w * w);
        for (int x = 0; x < w; ++x) {
            const float d = static_cast<float>(x - (w - 1) * 0.5f);
            dx2[static_cast<size_t>(x)] =
                static_cast<int>(d * d * inv * 256.0f);
        }
        cached_w = w;
    }
    const float inv_y = 4.0f / static_cast<float>(h * h);
    for (int y = 0; y < h; ++y) {
        const size_t row = static_cast<size_t>(y) * w;
        const int sy = (y & 1) ? scan_dark : 256;
        const float dy = static_cast<float>(y - (h - 1) * 0.5f);
        const int dy2 = static_cast<int>(dy * dy * inv_y * 256.0f);
        for (int x = 0; x < w; ++x) {
            const uint32_t l = src[row + (x > 0 ? x - 1 : x)];
            const uint32_t c = src[row + x];
            const uint32_t r = src[row + (x + 1 < w ? x + 1 : x)];
            int v = 256 - ((vignette * (dx2[static_cast<size_t>(x)] + dy2)) >> 8);
            if (v < floor_v) {
                v = floor_v;
            }
            const int scale = (sy * v) >> 8;
            uint32_t out = 0xFF000000u;
            for (int s = 16; s >= 0; s -= 8) {
                const int centre = static_cast<int>((c >> s) & 0xFF);
                const int sides = static_cast<int>(
                    (((l >> s) & 0xFF) + ((r >> s) & 0xFF)) >> 1);
                const int mixed = (centre * (256 - amount) + sides * amount) >> 8;
                int ch = (mixed * scale) >> 8;
                if (ch > 255) {
                    ch = 255;
                }
                out |= static_cast<uint32_t>(ch) << s;
            }
            argb[row + x] = out;
        }
    }
}

// Remap the 256-colour DAC to a limited display palette.  The game still runs
// in its original 8-bit mode; only the colours presented to the user change.
void convert_palette_mode(const uint8_t* src, uint8_t* dst, int mode) {
    if (mode <= 0) {
        std::memcpy(dst, src, 768);
        return;
    }
    static const uint8_t ega[16][3] = {
        {0, 0, 0},       {0, 0, 170},     {0, 170, 0},     {0, 170, 170},
        {170, 0, 0},     {170, 0, 170},   {170, 85, 0},    {170, 170, 170},
        {85, 85, 85},    {85, 85, 255},   {85, 255, 85},   {85, 255, 255},
        {255, 85, 85},   {255, 85, 255},  {255, 255, 85},  {255, 255, 255},
    };
    static const uint8_t cga[4][3] = {
        {0, 0, 0}, {0, 255, 255}, {255, 0, 255}, {255, 255, 255},
    };
    const uint8_t(*pal)[3] = mode == 1 ? ega : cga;
    const int count = mode == 1 ? 16 : 4;
    for (int i = 0; i < 256; ++i) {
        const int r = src[i * 3 + 0];
        const int g = src[i * 3 + 1];
        const int b = src[i * 3 + 2];
        long long best = (1LL << 62);
        int pick = 0;
        for (int k = 0; k < count; ++k) {
            const long long dr = r - pal[k][0];
            const long long dg = g - pal[k][1];
            const long long db = b - pal[k][2];
            const long long d = dr * dr + dg * dg + db * db;
            if (d < best) {
                best = d;
                pick = k;
            }
        }
        dst[i * 3 + 0] = pal[pick][0];
        dst[i * 3 + 1] = pal[pick][1];
        dst[i * 3 + 2] = pal[pick][2];
    }
}

// Expand the 8-bit frame with a cached 256-colour lookup table.  The old loop
#if !defined(JILL_PSP)
// did three palette reads and shifts per pixel; this rebuilds a table only
// when the palette itself changes (board loads, story pages, splash art).
// `bgr` writes the channel order the Vita's GXM texture expects directly,
// which removes a second full-frame pass from its presenter.
void expand_palette(const uint8_t* pal, const std::vector<uint8_t>& px,
                    std::vector<uint32_t>& argb, bool bgr) {
    static uint32_t lut[256];
    static uint8_t cached[768];
    static bool cached_bgr = false;
    static bool valid = false;
    if (!valid || cached_bgr != bgr ||
        std::memcmp(cached, pal, sizeof(cached)) != 0) {
        for (int i = 0; i < 256; ++i) {
            const uint32_t r = pal[i * 3 + 0];
            const uint32_t g = pal[i * 3 + 1];
            const uint32_t b = pal[i * 3 + 2];
            lut[i] = 0xFF000000u | (bgr ? ((b << 16) | (g << 8) | r)
                                        : ((r << 16) | (g << 8) | b));
        }
        std::memcpy(cached, pal, sizeof(cached));
        cached_bgr = bgr;
        valid = true;
    }
    for (size_t i = 0; i < px.size(); ++i) {
        argb[i] = lut[px[i]];
    }
}
#endif  // !JILL_PSP

int run_headless(Engine& engine, const Options& opt) {
    // Headless dumps honour --widescreen too, so the PPM shows the same wide
    // playfield and adapted classic HUD as the windowed build.
    if (opt.widescreen) {
        Framebuffer::set_width(432);
    }
    engine.set_playfield_zoom(opt.playfield_zoom);
    engine.set_ant_sharpness(opt.ant_sharpness);
    std::printf("%s\n", engine.status().c_str());
    if (!engine.caption().empty()) {
        std::string cap = engine.caption();
        for (char& c : cap) {
            if (c == '\n') {
                c = '/';
            }
        }
        std::printf("caption: %s\n", cap.c_str());
    }
    if (opt.start_x >= 0 && opt.start_y >= 0) {
        engine.warp_player(opt.start_x, opt.start_y);
    }
    if (opt.text_page > 0) {
        engine.show_text_page(opt.text_page);
    }
    // Debug inventory works in headless runs too, so a scripted throw can be
    // reproduced without a save slot.
    for (int i = 0; i < opt.items; ++i) {
        engine.add_item(2);
    }
    for (int i = 0; i < opt.gems; ++i) {
        engine.add_item(3);
    }
    if (opt.blade) {
        engine.debug_spawn_blade();
    }
    if (opt.morph >= 0) {
        engine.debug_morph(opt.morph);
    }
    if (opt.face != 0) {
        engine.debug_face(opt.face);
    }
    int sfx_requests = 0;
    for (int i = 0; i < opt.ticks; ++i) {
        engine.set_input(0, 0, false, opt.fire && i == 0);
        engine.tick();
        const std::string music = engine.take_music_request();
        if (!music.empty()) {
            std::printf("music: %s\n", music.c_str());
        }
        sfx_requests +=
            static_cast<int>(engine.take_sound_requests().size());
        if (opt.watch_tile >= 0) {
            const TileInfo& t = engine.tile(opt.watch_tile);
            std::printf("tick %3d frame %3d tile 0x%03X shape 0x%04X flags 0x%04X\n",
                        i + 1, engine.frame(), opt.watch_tile,
                        static_cast<unsigned>(t.shape),
                        static_cast<unsigned>(t.flags));
        }
        if ((i + 1) % 60 == 0) {
            std::printf("tick %d: %s\n", i + 1, engine.status().c_str());
        }
    }
    std::printf("done: %s\n", engine.status().c_str());
    if (sfx_requests > 0) {
        std::printf("sfx requests: %d\n", sfx_requests);
    }
    if (!engine.caption().empty()) {
        std::string cap = engine.caption();
        for (char& c : cap) {
            if (c == '\n') {
                c = '/';
            }
        }
        std::printf("caption now: %s\n", cap.c_str());
    }

    if (opt.save_slot >= 0) {
        std::string save_err;
        if (engine.save_game(opt.save_slot, save_err)) {
            std::printf("saved slot %d\n", opt.save_slot);
        } else {
            std::fprintf(stderr, "save slot %d: %s\n", opt.save_slot,
                         save_err.c_str());
        }
    }

    if (!opt.dump_objects.empty()) {
        FILE* f = std::fopen(opt.dump_objects.c_str(), "w");
        if (!f) {
            std::fprintf(stderr, "cannot write %s\n", opt.dump_objects.c_str());
            return 1;
        }
        std::fprintf(f, "# idx kind x y dx dy w h state p0f p11 p13 flags ttl\n");
        const auto& objs = engine.objects();
        for (size_t i = 0; i < objs.size(); ++i) {
            const BoardObject& o = objs[i];
            std::fprintf(f, "%3d %2d %4d %4d %3d %3d %2d %2d %3d %3d %3d %3d 0x%04X %d\n",
                         static_cast<int>(i), o.kind, o.x, o.y, o.dx, o.dy,
                         o.w, o.h, o.state, o.p0f, o.p11, o.p13,
                         static_cast<unsigned>(o.flags), o.ttl);
        }
        std::fclose(f);
    }

    if (!opt.dump_map.empty()) {
        FILE* f = std::fopen(opt.dump_map.c_str(), "w");
        if (!f) {
            std::fprintf(stderr, "cannot write %s\n", opt.dump_map.c_str());
            return 1;
        }
        std::fprintf(f, "# live map: col x row -> tile id and flags\n");
        std::fprintf(f, "     ");
        for (int c = 0; c < Board::kCols; ++c) {
            std::fprintf(f, "%d", (c / 10) % 10);
        }
        std::fprintf(f, "\n     ");
        for (int c = 0; c < Board::kCols; ++c) {
            std::fprintf(f, "%d", c % 10);
        }
        std::fprintf(f, "\n");
        for (int r = 0; r < Board::kRows; ++r) {
            std::fprintf(f, "%3d  ", r);
            for (int c = 0; c < Board::kCols; ++c) {
                const int id = engine.map_tile(c, r);
                const unsigned flags =
                    static_cast<unsigned>(engine.tile(id).flags);
                char ch = '.';
                if (flags & 1) {
                    ch = (flags & 2) ? '#' : '~';
                }
                if (!(flags & 4)) {
                    ch = 'C';
                }
                std::fputc(ch, f);
            }
            std::fputc('\n', f);
        }
        for (int r = 0; r < Board::kRows; ++r) {
            for (int c = 0; c < Board::kCols; ++c) {
                const int id = engine.map_tile(c, r);
                const unsigned flags =
                    static_cast<unsigned>(engine.tile(id).flags);
                std::fprintf(f, "%d %d %d 0x%03X 0x%04X 0x%04X\n", c, r, id,
                             static_cast<unsigned>(id), flags,
                             static_cast<unsigned>(engine.tile(id).shape));
            }
        }
        std::fclose(f);
    }

    if (!opt.dump.empty()) {
        uint8_t palette[768];
        load_palette(opt.palette, palette);
        Framebuffer fb;
        if (kStereoEnabled && opt.stereo == 1) {
            Framebuffer left;
            Framebuffer right;
            const int shift = std::max(1, opt.stereo_depth);
            engine.set_stereo_convergence(opt.stereo_convergence);
            engine.set_stereo_shift(shift);
            engine.render(left);
            engine.set_stereo_shift(-shift);
            engine.render(right);
            engine.set_stereo_shift(0);
            engine.set_stereo_convergence(0);
            compose_stereo(fb, left, right, opt.stereo);
        } else {
            engine.set_stereo_shift(0);
            engine.set_stereo_convergence(0);
            if (opt.camera_x >= 0 && opt.camera_y >= 0) {
                // Clamp the debug camera to the board; render_at itself is also
                // used for arbitrary artwork crops, so it cannot clamp here.
                const int cx = std::min(
                    opt.camera_x, Board::kCols * 16 - Framebuffer::W);
                const int cy = std::min(
                    opt.camera_y, Board::kRows * 16 - Framebuffer::H);
                engine.render_at(fb, cx, cy, false);
            } else {
                engine.render(fb);
            }
        }
        uint8_t dump_palette[768];
        convert_palette_mode(palette, dump_palette, opt.color_mode);
        std::vector<uint32_t> argb(fb.px.size());
        for (size_t i = 0; i < fb.px.size(); ++i) {
            const uint8_t c = fb.px[i];
            const uint32_t r = dump_palette[c * 3 + 0];
            const uint32_t g = dump_palette[c * 3 + 1];
            const uint32_t b = dump_palette[c * 3 + 2];
            argb[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        if (opt.filter == 1) {
            filter_smooth(argb, Framebuffer::W, Framebuffer::H, opt.blur);
        } else if (opt.filter >= 2 && opt.filter <= 4) {
            filter_crt(argb, Framebuffer::W, Framebuffer::H,
                       opt.blur, opt.filter);
        }
        FILE* f = std::fopen(opt.dump.c_str(), "wb");
        if (!f) {
            std::fprintf(stderr, "cannot write %s\n", opt.dump.c_str());
            return 1;
        }
        std::fprintf(f, "P6\n%d %d\n255\n", Framebuffer::W, Framebuffer::H);
        for (uint32_t p : argb) {
            uint8_t rgb[3] = {static_cast<uint8_t>(p >> 16),
                              static_cast<uint8_t>(p >> 8),
                              static_cast<uint8_t>(p)};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
        std::printf("wrote %s\n", opt.dump.c_str());
    }
    return 0;
}

#ifdef JILL_HAVE_SDL

// Keyboard/gamepad bindings.  Every action has two keyboard slots (the second
// may be SDL_SCANCODE_UNKNOWN) and one SDL game-controller button.
enum ActionId {
    ACT_LEFT,
    ACT_RIGHT,
    ACT_UP,
    ACT_DOWN,
    ACT_JUMP,
    ACT_THROW,
    ACT_COUNT
};

struct Bindings {
    SDL_Scancode key1[ACT_COUNT] = {
        SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_UP,
        SDL_SCANCODE_DOWN, SDL_SCANCODE_Z, SDL_SCANCODE_X};
    // Classic DOS defaults: arrows to move, Z jump, X throw, with Left
    // Shift as a second jump key and Left Alt as a second throw key.
    SDL_Scancode key2[ACT_COUNT] = {
        SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN,
        SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_LALT};
    int pad[ACT_COUNT] = {-1, -1, -1, -1, SDL_CONTROLLER_BUTTON_A,
                          SDL_CONTROLLER_BUTTON_X};
};

void reset_bindings(Bindings& b) { b = Bindings{}; }

// Analog stick deadzone, in percent of full tilt.  25% matches the old fixed
// 8000/32767 threshold; RESET CONTROLS TO DEFAULT returns here.
constexpr int kPadDeadzoneDefault = 25;
constexpr int kPadDeadzoneStep = 5;
constexpr int kPadDeadzoneMax = 50;

int clamp_pad_deadzone(int percent) {
    return std::max(0, std::min(kPadDeadzoneMax, percent));
}

const char* const kBindActionKey[ACT_COUNT] = {
    "move_left", "move_right", "move_up", "move_down", "jump", "throw"};

std::string scancode_name(SDL_Scancode sc) {
    if (sc == SDL_SCANCODE_UNKNOWN) {
        return "";
    }
    const char* n = SDL_GetScancodeName(sc);
    return (n && *n) ? std::string(n) : std::string();
}

void load_bindings_ini(const IniFile& ini, Bindings& b,
                       const std::string& section = "controls") {
    for (int a = 0; a < ACT_COUNT; ++a) {
        // A key that is not in the file at all leaves the built-in default
        // alone; an explicitly empty value unbinds.  This matters on the
        // consoles, whose ini files carry no [controls] section: a plain
        // `get()` would return "" and quietly unbind jump/throw so the pad
        // appeared dead in game while the menus still worked.
        if (ini.has(section, kBindActionKey[a])) {
            const std::string value = ini.get(section, kBindActionKey[a]);
            const size_t bar = value.find('|');
            const std::string first = value.substr(0, bar);
            const std::string second =
                bar == std::string::npos ? std::string() : value.substr(bar + 1);
            // Older ports bound move-down to S as well.  S is the original
            // in-game SAVE key, so the default binding gives S back.
            const bool legacy_s_down =
                a == ACT_DOWN && first == "Down" && second == "S";
            if (!first.empty()) {
                b.key1[a] = SDL_GetScancodeFromName(first.c_str());
            }
            // Shipped inis from before the Shift/Alt defaults carry only
            // `jump = Z` / `throw = X`; restore those secondaries so the
            // new defaults reach existing installs (saved back out on exit).
            const bool legacy_secondary =
                second.empty() &&
                ((a == ACT_JUMP && first == "Z") ||
                 (a == ACT_THROW && first == "X"));
            b.key2[a] = legacy_s_down
                              ? SDL_SCANCODE_UNKNOWN
                              : (!second.empty()
                                     ? SDL_GetScancodeFromName(second.c_str())
                                     : (legacy_secondary
                                            ? Bindings{}.key2[a]
                                            : SDL_SCANCODE_UNKNOWN));
        }
        const std::string pad_key = std::string(kBindActionKey[a]) + "_pad";
        if (!ini.has(section, pad_key)) {
            continue;
        }
        const std::string pad = ini.get(section, pad_key);
        b.pad[a] = pad.empty()
                       ? -1
                       : SDL_GameControllerGetButtonFromString(pad.c_str());
    }
}

void save_bindings_ini(IniFile& ini, const Bindings& b,
                       const std::string& section = "controls") {
    for (int a = 0; a < ACT_COUNT; ++a) {
        std::string value = scancode_name(b.key1[a]);
        if (b.key2[a] != SDL_SCANCODE_UNKNOWN) {
            value += "|" + scancode_name(b.key2[a]);
        }
        ini.set(section, kBindActionKey[a], value);
        const char* pad = b.pad[a] >= 0
                              ? SDL_GameControllerGetStringForButton(
                                    static_cast<SDL_GameControllerButton>(b.pad[a]))
                              : "";
        ini.set(section, std::string(kBindActionKey[a]) + "_pad",
                pad ? pad : "");
    }
}

bool bindings_equal(const Bindings& a, const Bindings& b) {
    for (int i = 0; i < ACT_COUNT; ++i) {
        if (a.key1[i] != b.key1[i] || a.key2[i] != b.key2[i] ||
            a.pad[i] != b.pad[i]) {
            return false;
        }
    }
    return true;
}

bool key_down(const uint8_t* keys, const Bindings& b, int action) {
    if (keys[b.key1[action]]) {
        return true;
    }
    return b.key2[action] != SDL_SCANCODE_UNKNOWN && keys[b.key2[action]];
}

#ifdef JILL_PS4
// Current native pad state, refreshed once per frame by the main loop.
Ps4PadState g_ps4_pad;

// Turn pad button edges into SDL controller events, so every existing
// keyboard/controller menu path (navigation, rebinding, text pages, hiscore
// entry, splash skip) works without touching it.
void ps4_pad_emit(const Ps4PadState& prev, const Ps4PadState& now) {
    struct Edge {
        bool now_on;
        bool prev_on;
        int button;
    };
    const Edge edges[] = {
        {now.up, prev.up, SDL_CONTROLLER_BUTTON_DPAD_UP},
        {now.down, prev.down, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
        {now.left, prev.left, SDL_CONTROLLER_BUTTON_DPAD_LEFT},
        {now.right, prev.right, SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
        {now.cross, prev.cross, SDL_CONTROLLER_BUTTON_A},
        {now.circle, prev.circle, SDL_CONTROLLER_BUTTON_B},
        {now.square, prev.square, SDL_CONTROLLER_BUTTON_X},
        {now.triangle, prev.triangle, SDL_CONTROLLER_BUTTON_Y},
        {now.l1, prev.l1, SDL_CONTROLLER_BUTTON_LEFTSHOULDER},
        {now.r1, prev.r1, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
        {now.options, prev.options, SDL_CONTROLLER_BUTTON_START},
        {now.touch, prev.touch, SDL_CONTROLLER_BUTTON_BACK},
        {now.l3, prev.l3, SDL_CONTROLLER_BUTTON_LEFTSTICK},
        {now.r3, prev.r3, SDL_CONTROLLER_BUTTON_RIGHTSTICK},
    };
    for (const Edge& e : edges) {
        if (e.now_on == e.prev_on) {
            continue;
        }
        SDL_Event out;
        SDL_zero(out);
        out.type =
            e.now_on ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
        out.cbutton.type = out.type;
        out.cbutton.timestamp = SDL_GetTicks();
        out.cbutton.which = 0;
        out.cbutton.button = static_cast<Uint8>(e.button);
        out.cbutton.state = e.now_on ? SDL_PRESSED : SDL_RELEASED;
        SDL_PushEvent(&out);
    }
}
#endif

#ifdef JILL_PSP
// Current native pad state, refreshed once per frame by the main loop.  SDL's
// PSP joystick driver has no game-controller mapping, so button edges are
// converted into SDL controller events exactly as on PS4; that makes every
// menu, text-page and editor path work with the PSP buttons.
PspPadState g_psp_pad;

void psp_push_button(int button, bool down) {
    SDL_Event out;
    SDL_zero(out);
    out.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
    out.cbutton.type = out.type;
    out.cbutton.timestamp = SDL_GetTicks();
    out.cbutton.which = 0;
    out.cbutton.button = static_cast<Uint8>(button);
    out.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
    SDL_PushEvent(&out);
}

void psp_pad_emit(const PspPadState& prev, const PspPadState& now) {
    struct Edge {
        bool now_on;
        bool prev_on;
        int button;
    };
    const Edge edges[] = {
        {now.up, prev.up, SDL_CONTROLLER_BUTTON_DPAD_UP},
        {now.down, prev.down, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
        {now.left, prev.left, SDL_CONTROLLER_BUTTON_DPAD_LEFT},
        {now.right, prev.right, SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
        {now.cross, prev.cross, SDL_CONTROLLER_BUTTON_A},
        {now.circle, prev.circle, SDL_CONTROLLER_BUTTON_B},
        {now.square, prev.square, SDL_CONTROLLER_BUTTON_X},
        {now.triangle, prev.triangle, SDL_CONTROLLER_BUTTON_Y},
        {now.l1, prev.l1, SDL_CONTROLLER_BUTTON_LEFTSHOULDER},
        {now.r1, prev.r1, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
        {now.start, prev.start, SDL_CONTROLLER_BUTTON_START},
        {now.select, prev.select, SDL_CONTROLLER_BUTTON_BACK},
    };
    for (const Edge& e : edges) {
        if (e.now_on == e.prev_on) {
            continue;
        }
        psp_push_button(e.button, e.now_on);
    }
}

// The editor moves its cursor on key-down events.  The PSP has no SDL keyboard
// auto-repeat, so held D-pad directions need synthetic repeats; otherwise a
// held direction only takes one step, which reads as "the buttons do nothing".
void psp_pad_repeat(const PspPadState& prev, bool editor_mode) {
    if (!editor_mode) {
        return;
    }
    static Uint32 last_repeat = 0;
    const Uint32 now = SDL_GetTicks();
    if (now - last_repeat < 45) {
        return;
    }
    last_repeat = now;
    if (prev.up && g_psp_pad.up) {
        psp_push_button(SDL_CONTROLLER_BUTTON_DPAD_UP, true);
    }
    if (prev.down && g_psp_pad.down) {
        psp_push_button(SDL_CONTROLLER_BUTTON_DPAD_DOWN, true);
    }
    if (prev.left && g_psp_pad.left) {
        psp_push_button(SDL_CONTROLLER_BUTTON_DPAD_LEFT, true);
    }
    if (prev.right && g_psp_pad.right) {
        psp_push_button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT, true);
    }
}
#endif

bool pad_button(SDL_GameController* gc, const Bindings& b, int action) {
    return gc && b.pad[action] >= 0 &&
           SDL_GameControllerGetButton(
               gc, static_cast<SDL_GameControllerButton>(b.pad[action])) != 0;
}

// Android's SDL joystick list includes the accelerometer as a device with zero
// buttons and live gravity axes.  Opening it with the raw-joystick fallback
// feeds a constant Y axis into the D-pad, which shows up as Jill walking or
// kneeling by herself.  Skip sensor-only devices; real unmapped pads always
// have at least one button.
bool joystick_is_sensor(int index) {
    const char* name = SDL_JoystickNameForIndex(index);
    if (!name) {
        return false;
    }
    return std::strstr(name, "Accelerometer") != nullptr ||
           std::strstr(name, "accelerometer") != nullptr;
}

bool joystick_is_sensor(SDL_Joystick* joy) {
    if (!joy) {
        return true;
    }
    if (SDL_JoystickNumButtons(joy) <= 0) {
        return true;
    }
    const char* name = SDL_JoystickName(joy);
    return name && (std::strstr(name, "Accelerometer") != nullptr ||
                    std::strstr(name, "accelerometer") != nullptr);
}

// SDL keeps its polled keyboard state latched until the matching key-up
// arrives.  A key-up can be eaten by the IME / soft keyboard, by a focus
// change or by a system overlay, and then the game believes the key is still
// held: Jill kneels forever and the level editor pans by itself (the editor's
// auto-repeat reads the same polled state).  Drop the latched state whenever
// the input context changes; a key that really is still down re-registers on
// its next event/auto-repeat.  Bound keys don't auto-repeat on Android, so
// prefer clearing over guessing.
//
// The bundled SDL2 headers on Xbox (NXDK) and PS4 predate/omit
// SDL_ResetKeyboard, and neither target has an IME or a focusable desktop
// window that can swallow a key-up, so the reset is a no-op there.
void reset_held_keys() {
#if !defined(JILL_XBOX) && !defined(JILL_PS4)
    SDL_ResetKeyboard();
#endif
}

// XInput pads arrive through SDL_GameController; DirectInput / HID pads that
// SDL does not map as controllers arrive through the raw SDL_Joystick fallback.
void poll_input(const uint8_t* keys, const Bindings& b,
                SDL_GameController* gc, SDL_Joystick* joy, Engine& engine,
                int deadzone_percent) {
    int h = 0;
    int v = 0;
    if (key_down(keys, b, ACT_LEFT) || pad_button(gc, b, ACT_LEFT)) {
        --h;
    }
    if (key_down(keys, b, ACT_RIGHT) || pad_button(gc, b, ACT_RIGHT)) {
        ++h;
    }
    if (key_down(keys, b, ACT_UP) || pad_button(gc, b, ACT_UP)) {
        --v;
    }
    if (key_down(keys, b, ACT_DOWN) || pad_button(gc, b, ACT_DOWN)) {
        ++v;
    }

    bool jump = key_down(keys, b, ACT_JUMP) || pad_button(gc, b, ACT_JUMP);
    bool throw_btn = key_down(keys, b, ACT_THROW) || pad_button(gc, b, ACT_THROW);

    if (gc) {
        const int dz = deadzone_percent * 32767 / 100;
        int ax = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX);
        int ay = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY);
        if (ax < -dz) {
            --h;
        } else if (ax > dz) {
            ++h;
        }
        if (ay < -dz) {
            --v;
        } else if (ay > dz) {
            ++v;
        }
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) {
            --h;
        }
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) {
            ++h;
        }
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP)) {
            --v;
        }
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) {
            ++v;
        }
    } else if (joy) {
        const int dz = deadzone_percent * 32767 / 100;
        int ax = SDL_JoystickGetAxis(joy, 0);
        int ay = SDL_JoystickGetAxis(joy, 1);
        if (ax < -dz) {
            --h;
        } else if (ax > dz) {
            ++h;
        }
        if (ay < -dz) {
            --v;
        } else if (ay > dz) {
            ++v;
        }
        Uint8 hat = SDL_JoystickGetHat(joy, 0);
        if (hat & SDL_HAT_LEFT) {
            --h;
        }
        if (hat & SDL_HAT_RIGHT) {
            ++h;
        }
        if (hat & SDL_HAT_UP) {
            --v;
        }
        if (hat & SDL_HAT_DOWN) {
            ++v;
        }
        // Standard DirectInput pad layout: 0 = A, 2 = X.
        jump = jump || SDL_JoystickGetButton(joy, 0) != 0;
        throw_btn = throw_btn || SDL_JoystickGetButton(joy, 2) != 0;
    }

#ifdef JILL_PS4
    // Native DualShock 4 state (SDL's PS4 joystick driver provides no usable
    // controller mapping, so it is polled directly).  The sticks are already
    // normalised to -1..1, so the same percentage threshold applies.
    const float dzf = static_cast<float>(deadzone_percent) / 100.0f;
    if (g_ps4_pad.left || g_ps4_pad.stick_x < -dzf) {
        --h;
    }
    if (g_ps4_pad.right || g_ps4_pad.stick_x > dzf) {
        ++h;
    }
    if (g_ps4_pad.up || g_ps4_pad.stick_y < -dzf) {
        --v;
    }
    if (g_ps4_pad.down || g_ps4_pad.stick_y > dzf) {
        ++v;
    }
    jump = jump || g_ps4_pad.cross;
    throw_btn = throw_btn || g_ps4_pad.square;
#endif

#ifdef JILL_PSP
    // Native sceCtrl state (the sticks are already normalised to -1..1).
    const float dzp = static_cast<float>(deadzone_percent) / 100.0f;
    if (g_psp_pad.left || g_psp_pad.stick_x < -dzp) {
        --h;
    }
    if (g_psp_pad.right || g_psp_pad.stick_x > dzp) {
        ++h;
    }
    if (g_psp_pad.up || g_psp_pad.stick_y < -dzp) {
        --v;
    }
    if (g_psp_pad.down || g_psp_pad.stick_y > dzp) {
        ++v;
    }
    jump = jump || g_psp_pad.cross;
    throw_btn = throw_btn || g_psp_pad.square;
#endif

#ifdef JILL_ANDROID
    // On-screen controls feed the same movement/jump/throw state as a pad.
    {
        const touch::State& t = touch::current();
        if (t.left) {
            --h;
        }
        if (t.right) {
            ++h;
        }
        if (t.up) {
            --v;
        }
        if (t.down) {
            ++v;
        }
        jump = jump || t.jump;
        throw_btn = throw_btn || t.throw_btn;
    }
#endif

    engine.set_input(h, v, jump, throw_btn);
#ifdef JILL_VITA
    // Vita diagnostics: log every change of the raw pad state so a silent pad
    // (or a wrong button index) is visible in jill.log.
    {
        static unsigned last_mask = 0;
        static int last_h = 99;
        static int last_v = 99;
        unsigned mask = 0;
        if (gc) {
            for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) {
                if (SDL_GameControllerGetButton(
                        gc, static_cast<SDL_GameControllerButton>(i))) {
                    mask |= 1u << i;
                }
            }
        } else if (joy) {
            const int n = SDL_JoystickNumButtons(joy);
            for (int i = 0; i < n && i < 32; ++i) {
                if (SDL_JoystickGetButton(joy, i)) {
                    mask |= 1u << i;
                }
            }
        }
        if (mask != last_mask || h != last_h || v != last_v) {
            jill_paths::trace(
                "pad: gc=%d joy=%d mask=%08x h=%d v=%d jump=%d throw=%d",
                gc ? 1 : 0, joy ? 1 : 0, mask, h, v, jump ? 1 : 0,
                throw_btn ? 1 : 0);
            last_mask = mask;
            last_h = h;
            last_v = v;
        }
    }
#endif
}

struct LevelSelect {
    bool open = false;
    int game = 0;   // index into the installed game list
    int board = 0;
};

void draw_select(Framebuffer& fb, Engine& engine,
                 const std::vector<GameDef>& games, const LevelSelect& sel) {
    if (sel.game < 0 || sel.game >= static_cast<int>(games.size())) {
        return;
    }
    const GameDef& g = games[static_cast<size_t>(sel.game)];
    int n = g.board_count();
    // A total-conversion board list can exceed the screen (JillE has 21).  Show
    // a scrolling window instead of letting the panel grow past 200 pixels.
    constexpr int kMaxRows = 16;
    const int shown = std::min(n, kMaxRows);
    int first = 0;
    if (n > shown) {
        first = std::max(0, std::min(sel.board - shown / 2, n - shown));
    }
    int boxw = 168;
    int boxh = 46 + shown * 8;
    int x = (Framebuffer::W - boxw) / 2;
    int y = (Framebuffer::H - boxh) / 2;
    if (y < 2) {
        y = 2;
    }
    fb.fill_rect(x, y, boxw, boxh, 0);
    fb.fill_rect(x + 1, y + 1, boxw - 2, boxh - 2, 8);
    char line[64];
    std::snprintf(line, sizeof(line), "%s", upper_ascii(g.title.c_str()).c_str());
    engine.draw_text(fb, x + 6, y + 4, 7, line);
    engine.draw_text(fb, x + 6, y + 12, 7, "UP/DOWN  LEFT/RIGHT  ENTER");
    if (n > shown) {
        std::snprintf(line, sizeof(line), "%d-%d / %d", first + 1,
                      first + shown, n);
        const int w = 6 * static_cast<int>(std::strlen(line));
        engine.draw_text(fb, x + boxw - 6 - w, y + 4, 5, line);
    }
    for (int r = 0; r < shown; ++r) {
        const int i = first + r;
        std::snprintf(line, sizeof(line), "%c %s",
                      i == sel.board ? '>' : ' ', g.board(i).c_str());
        engine.draw_text(fb, x + 8, y + 24 + r * 8,
                         i == sel.board ? 7 : 5, line);
    }
    engine.draw_text(fb, x + 6, y + boxh - 12, 7, "F3/ESC CLOSE");
}

bool apply_hud_frame(Engine& engine, const std::vector<GameDef>& games,
                     int src);
bool apply_theme_frame(Engine& engine, const std::vector<GameDef>& games,
                       int theme);
bool apply_menu_frame(Engine& engine, const std::vector<GameDef>& games,
                      int src, int theme);

// Apply the selected game/board.  A different game needs a fresh Engine (the
// shape bank, tile table and kind tables can all differ).
bool apply_selection(Engine& engine, const std::vector<GameDef>& games,
                     const LevelSelect& sel, int hud_frame,
                     int menu_frame) {
    if (sel.game < 0 || sel.game >= static_cast<int>(games.size())) {
        return false;
    }
    const GameDef& g = games[static_cast<size_t>(sel.game)];
    if (sel.board < 0 || sel.board >= g.board_count()) {
        return false;
    }
    const bool hud = engine.hud_classic();
    const bool hud_portrait = engine.hud_portrait();
    const int hud_bg = engine.hud_bg();
    const int hud_text = engine.hud_text();
    const int hud_health = engine.hud_health();
    const int fly = engine.debug_fly();
    const bool invincible = engine.invincible();
    const int super_jump = engine.super_jump();
    const int menu_theme = engine.menu_theme();
    const bool fire_crouched = engine.fire_while_crouched();
    const int knives = engine.max_knives();
    const bool retain_items = engine.retain_items();
    const bool fast_dialogs = engine.fast_dialogs();
    const bool air_jump = engine.air_jump_buffer();
    const bool minimap = engine.minimap();
    const bool animated_water = engine.animated_water();
    const bool center_fish = engine.center_fish_shot();
    const int player_look = engine.player_look();
    const int player_suit = engine.player_suit();
    const std::string hud_panel = engine.hud_panel();
    const std::string hud_layout = engine.hud_layout();
    const std::string font_name = engine.font_name();
    const int menu_border_ext = engine.menu_border_ext();
    const bool turtle = engine.turtle();
    const int playfield_zoom = engine.playfield_zoom();
    const int ant_sharpness = engine.ant_sharpness();
    const bool hud_hidden = engine.hud_hidden();
    const int respawn_mode = engine.respawn_mode();
    const bool phoenix_water = engine.phoenix_water_death();
    const bool throw_vines = engine.throw_from_vines();
    const bool hud_flash = engine.hud_damage_flash();
    const bool jill_flash = engine.jill_damage_flash();
    std::string err;
    if (engine.game().id != g.id) {
        std::unique_ptr<Engine> fresh_storage(new Engine());
        Engine& fresh = *fresh_storage;
        if (!fresh.init(g, err)) {
            std::fprintf(stderr, "%s: %s\n", g.id.c_str(), err.c_str());
            return false;
        }
        fresh.adopt_external_state(engine);
        engine = std::move(fresh);
    }
    engine.set_hud_panel(hud_panel);
    engine.set_hud_layout(hud_layout);
    engine.set_font_name(font_name);
    engine.set_menu_border_ext(menu_border_ext);
    engine.set_turtle(turtle);
    engine.set_playfield_zoom(playfield_zoom);
    engine.set_ant_sharpness(ant_sharpness);
    engine.set_fast_dialogs(fast_dialogs);
    engine.set_hud_classic(hud);  // camera centre depends on the HUD style
    engine.set_hud_hidden(hud_hidden);
    if (!engine.load_board(g.board(sel.board), err)) {
        std::fprintf(stderr, "load %s: %s\n", g.board(sel.board).c_str(),
                     err.c_str());
        return false;
    }
    engine.set_hud_classic(hud);
    engine.set_hud_portrait(hud_portrait);
    engine.set_hud_bg(hud_bg);
    engine.set_hud_text(hud_text);
    engine.set_hud_health(hud_health);
    engine.set_debug_fly(fly);
    engine.set_invincible(invincible);
    engine.set_super_jump(super_jump);
    engine.set_menu_theme(menu_theme);
    engine.set_fire_while_crouched(fire_crouched);
    engine.set_max_knives(knives);
    engine.set_retain_items(retain_items);
    engine.set_fast_dialogs(fast_dialogs);
    engine.set_air_jump_buffer(air_jump);
    engine.set_minimap(minimap);
    engine.set_animated_water(animated_water);
    engine.set_respawn_mode(respawn_mode);
    engine.set_phoenix_water_death(phoenix_water);
    engine.set_throw_from_vines(throw_vines);
    engine.set_center_fish_shot(center_fish);
    engine.set_hud_damage_flash(hud_flash);
    engine.set_jill_damage_flash(jill_flash);
    apply_player_look(engine, games, player_look, player_suit);
    apply_hud_frame(engine, games, hud_frame);
    apply_theme_frame(engine, games, menu_theme);
    apply_menu_frame(engine, games, menu_frame, menu_theme);
    return true;
}

// --- per-game high scores -----------------------------------------------
struct HiEntry {
    uint32_t score = 0;
    std::string name;
};

struct HiScores {
    std::string game_id;
    std::vector<HiEntry> entries;
    bool loaded = false;
};

std::string hiscore_safe_id(const std::string& id) {
    std::string out;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        out.push_back(ok ? c : '_');
    }
    return out.empty() ? std::string("game") : out;
}

std::string hiscore_path(const std::string& game_id) {
    return jill_paths::resolve("hiscore_" + hiscore_safe_id(game_id) + ".txt");
}

std::string hiscore_default_name(const std::string& game_id) {
    (void)game_id;
    return "JILL";
}

void load_hiscores(HiScores& hi, const std::string& game_id) {
    if (hi.loaded && hi.game_id == game_id) {
        return;
    }
    hi.game_id = game_id;
    hi.entries.clear();
    hi.loaded = true;
    FILE* f = std::fopen(hiscore_path(game_id).c_str(), "rb");
    if (!f) {
        return;
    }
    char line[128];
    while (std::fgets(line, sizeof(line), f)) {
        unsigned long score = 0;
        char name[32] = {0};
        if (std::sscanf(line, "%lu %31[^\r\n]", &score, name) < 1) {
            continue;
        }
        HiEntry e;
        e.score = static_cast<uint32_t>(score);
        e.name = name[0] ? name : hiscore_default_name(game_id);
        hi.entries.push_back(e);
    }
    std::fclose(f);
    std::sort(hi.entries.begin(), hi.entries.end(),
              [](const HiEntry& a, const HiEntry& b) {
                  return a.score > b.score;
              });
    if (hi.entries.size() > 10) {
        hi.entries.resize(10);
    }
}

void save_hiscores(const HiScores& hi) {
    FILE* f = std::fopen(hiscore_path(hi.game_id).c_str(), "wb");
    if (!f) {
        return;
    }
    for (const HiEntry& e : hi.entries) {
        std::fprintf(f, "%lu %s\n", static_cast<unsigned long>(e.score),
                     e.name.c_str());
    }
    std::fclose(f);
}

bool hiscore_qualifies(HiScores& hi, const std::string& game_id,
                       uint32_t score) {
    if (score == 0) {
        return false;
    }
    load_hiscores(hi, game_id);
    return hi.entries.size() < 10 || score > hi.entries.back().score;
}

bool add_hiscore(HiScores& hi, const std::string& game_id, uint32_t score,
                 const std::string& name) {
    if (score == 0) {
        return false;
    }
    load_hiscores(hi, game_id);
    size_t pos = 0;
    while (pos < hi.entries.size() && hi.entries[pos].score >= score) {
        ++pos;
    }
    if (pos >= 10 && hi.entries.size() >= 10) {
        return false;
    }
    HiEntry e;
    e.score = score;
    e.name = name.empty() ? hiscore_default_name(game_id) : name;
    hi.entries.insert(hi.entries.begin() + static_cast<long>(pos), e);
    if (hi.entries.size() > 10) {
        hi.entries.resize(10);
    }
    save_hiscores(hi);
    return true;
}

int game_index_for_id(const std::vector<GameDef>& games,
                      const std::string& id) {
    for (size_t i = 0; i < games.size(); ++i) {
        if (games[i].id == id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int save_slots_for(const GameDef& g) {
    int slots = g.save_slots;
    if (slots <= 0 && g.profile && g.profile->save_slots > 0) {
        slots = g.profile->save_slots;
    }
    if (slots <= 0) {
        slots = 6;
    }
    return slots > 6 ? 6 : slots;
}

std::string save_prefix_for(const GameDef& g) {
    if (!g.save_prefix.empty()) {
        return g.save_prefix;
    }
    if (g.profile && g.profile->save_prefix) {
        return g.profile->save_prefix;
    }
    return g.id;
}

std::string save_label_for(const GameDef& g, int slot) {
    Board b;
    std::string err;
    const std::string path = save_prefix_for(g) + "." + std::to_string(slot);
    if (!b.load(path, err)) {
        return std::string();
    }
    const uint32_t score = static_cast<uint32_t>(b.header[0x26]) |
                           (static_cast<uint32_t>(b.header[0x27]) << 8) |
                           (static_cast<uint32_t>(b.header[0x28]) << 16) |
                           (static_cast<uint32_t>(b.header[0x29]) << 24);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "LV %d  %lu", b.level_id(),
                  static_cast<unsigned long>(score));
    return buf;
}

// Attract demos shipped with the three Jill episodes.  The board/macro pairs
// are the original tables (docs/jill23-frontend-flow.md section 3); Jill 1 has
// no demo table of its own: one recording starts on the intro board at level
// 100 and walks through the three "Scenes From" entrances (0.dem / 1.dem /
// 2.dem).  Onesimus ships no recorded demos, so it has no entries here.
struct DemoDef {
    const char* game;
    const char* board;
    int level;
    const char* macro;
};

constexpr DemoDef kDemos[] = {
    // Jill 1's single demo starts on intro.jn1 at level 100 (the demo card
    // checkpoint).  The macro walks Jill across the three intro entrances,
    // which warp to 0.dem, 1.dem and 2.dem in turn; each `!` return restores
    // the intro board so the recording continues where it left off.
    {"jill1", "intro", 100, "jn1demo.mac"},
    {"jill2", "3.jn2", 3, "jn2dem1.mac"},
    {"jill2", "9.jn2", 9, "jn2dem2.mac"},
    {"jill2", "17.jn2", 17, "jn2dem3.mac"},
    {"jill3", "1.jn3", 1, "jn3dem1.mac"},
    {"jill3", "5.jn3", 5, "jn3dem2.mac"},
    {"jill3", "12.jn3", 12, "jn3dem3.mac"},
};

int demo_count_for(const GameDef& g) {
    int n = 0;
    for (const DemoDef& d : kDemos) {
        if (g.id == d.game) {
            ++n;
        }
    }
    return n;
}

const DemoDef* demo_at(const GameDef& g, int index) {
    if (index < 0) {
        return nullptr;
    }
    for (const DemoDef& d : kDemos) {
        if (g.id != d.game) {
            continue;
        }
        if (index-- == 0) {
            return &d;
        }
    }
    return nullptr;
}

// Indices into `games` that have at least one demo, in installed order.
std::vector<int> demo_games(const std::vector<GameDef>& games) {
    std::vector<int> out;
    for (size_t i = 0; i < games.size(); ++i) {
        if (demo_count_for(games[i]) > 0) {
            out.push_back(static_cast<int>(i));
        }
    }
    return out;
}

// Custom levels saved by JILL MAKER live under editor/<game id>/<name>.<ext>.
struct CustomLevelEntry {
    int game = -1;
    std::string path;
    std::string stem;
};

std::vector<CustomLevelEntry> custom_levels(const std::vector<GameDef>& games,
                                            int only_game) {
    // The menu asks every frame; a one-second cache keeps the directory scan
    // off the per-frame path on Vita/Android storage.
    static std::vector<CustomLevelEntry> cache;
    static uint32_t cache_ms = 0;
    static bool cache_valid = false;
    const uint32_t now = SDL_GetTicks();
    if (!cache_valid || now < cache_ms || now - cache_ms >= 1000) {
        cache.clear();
        for (int gi = 0; gi < static_cast<int>(games.size()); ++gi) {
            const GameDef& g = games[static_cast<size_t>(gi)];
            std::string ext = g.board_ext;
            for (char& c : ext) {
                if (c >= 'A' && c <= 'Z') {
                    c = static_cast<char>(c - 'A' + 'a');
                }
            }
            const std::string dir = jill_paths::resolve("editor/" + g.id);
            std::error_code ec;
            jill_fs::directory_iterator it(jill_fs::path(dir), ec);
            if (ec) {
                continue;
            }
            for (const auto& entry : it) {
                std::error_code file_ec;
                if (!entry.is_regular_file(file_ec) || file_ec) {
                    continue;
                }
                const std::string name = entry.path().filename().string();
                std::string lower = name;
                for (char& c : lower) {
                    if (c >= 'A' && c <= 'Z') {
                        c = static_cast<char>(c - 'A' + 'a');
                    }
                }
                if (ext.empty() || lower.size() <= ext.size() ||
                    lower.compare(lower.size() - ext.size(), ext.size(),
                                  ext) != 0) {
                    continue;
                }
                CustomLevelEntry e;
                e.game = gi;
                e.path = jill_paths::resolve("editor/" + g.id + "/" + name);
                e.stem = name.substr(0, name.size() - ext.size());
                cache.push_back(std::move(e));
            }
        }
        std::sort(cache.begin(), cache.end(),
                  [](const CustomLevelEntry& a, const CustomLevelEntry& b) {
                      if (a.game != b.game) {
                          return a.game < b.game;
                      }
                      return a.stem < b.stem;
                  });
        cache_ms = now;
        cache_valid = true;
    }
    if (only_game < 0) {
        return cache;
    }
    std::vector<CustomLevelEntry> out;
    for (const CustomLevelEntry& e : cache) {
        if (e.game == only_game) {
            out.push_back(e);
        }
    }
    return out;
}

// Front end: main menu -> episode select / options -> controls/enhancements.
enum class MenuScreen {
    Closed,
    Main,
    Episodes,
    CustomLevels,  // play a board saved by JILL MAKER
    DemoSelect,   // choose an installed game that ships attract demos
    DemoChoice,   // choose which recorded demo of that game to play
    StorySelect,  // choose which installed game's story to read
    Story,        // full-screen intro-board story page
    Options,
    Hud,
    Video,
    Audio,
    Menus,
    Controls,
    Cheats,
    Enhancements,
    SaveGame,
    LoadGame,
    HighScores,
    NoisemakerSelect,  // choose which episode's board noisemaker to open
    Noisemaker,        // original board page 99 "NOISE BLASTER" screen
    SoundTest,         // OPTIONS > SOUND raw-slot audition screen
    MusicPlayer,       // OPTIONS > MUSIC PLAYER: audition the game's tracks
    Assets,
    EditorSelect,      // choose which installed game to edit
    EditorBoards       // choose which board of that game to edit
};

struct Menu {
    MenuScreen screen = MenuScreen::Main;
    int hud_frame = 0;     // classic HUD art source (0 = current game)
    std::string hud_panel;  // external HUD panel name ("" = default)
    std::string hud_layout;  // .hudlayout name ("" = original classic HUD)
    int menu_frame = -1;   // border: -1 theme, 0 current, N = game,
                           // > games = external border
    std::string menu_font;  // external font set ("" = game font)
    int main_sel = 0;
    int ep_sel = 0;
    int custom_sel = 0;   // row on the CUSTOM LEVELS screen
    int demo_game = -1;   // chosen game index (into `games`)
    int demo_game_sel = 0;  // row on the game selector
    int demo_sel = 0;     // which recorded demo of that game
    int story_game = -1;  // chosen game index for the STORY viewer
    int story_page = 0;   // current story page
    int story_pages = 0;  // page count for the current story
    int story_sel = 0;    // row on the story game selector
    int opt_sel = 0;
    int hud_sel = 0;
    int video_sel = 0;
    int audio_sel = 0;
    int menus_sel = 0;
    int menu_scale = 100;       // whole-menu zoom, percent
    int menu_font_scale = 100;  // menu text size, percent of the zoomed cell
    int ctrl_sel = 0;
    int deadzone = kPadDeadzoneDefault;  // analog stick deadzone, percent
    int cheat_sel = 0;
    int enh_sel = 0;
    int save_sel = 0;
    // Where SAVE GAME / RESTORE GAME goes on BACK or after saving: the main
    // menu when opened from there, Closed (resume the game) for the S/R keys.
    MenuScreen save_return = MenuScreen::Main;
    int load_game_index = -1;      // episode shown on RESTORE GAME
    std::vector<std::string> load_labels;
    int hi_sel = 0;
    int hi_game = -1;              // episode shown on HIGH SCORES
    HiScores hi_scores;
    int noise_sel = 0;       // front-end sound-test row
    int music_sel = 0;       // OPTIONS > MUSIC PLAYER row
    std::vector<std::string> music_tracks;  // scanned *.ddt names
    std::string music_track;                // track started from the player
    int nm_sel = 0;          // NOISEMAKER episode selector
    int nm_game = 0;         // episode whose board page 99 is open
    int assets_sel = 0;      // external pack row
    int editor_sel = 0;      // game row on the LEVEL EDITOR selector
    int editor_game = -1;    // chosen game for EditorBoards
    int editor_board_sel = 0;  // board row on EditorBoards
    int noise_set = 0;       // installed game whose .vcl is auditioned
    int noise_sound = 1;     // raw sample slot 0..49
    bool noise_loaded = false;  // bank matches noise_set
    int rebind_action = -1;  // >= 0: waiting for the next key/button
    bool music_on = true;    // mirrored from the player for the SOUND screen
    int music_volume = 80;
    bool sfx_on = true;
    int sfx_volume = 80;
    bool pc_speaker = false;  // 1-bit square-wave effect mode
};

void ensure_hiscores(Menu& m, const std::vector<GameDef>& games, int index) {
    if (index < 0 || index >= static_cast<int>(games.size())) {
        return;
    }
    if (m.hi_game != index) {
        m.hi_game = index;
        load_hiscores(m.hi_scores, games[static_cast<size_t>(index)].id);
    }
}

void ensure_load_labels(Menu& m, const std::vector<GameDef>& games,
                        int index) {
    if (index < 0 || index >= static_cast<int>(games.size())) {
        return;
    }
    if (m.load_game_index == index && !m.load_labels.empty()) {
        return;
    }
    m.load_game_index = index;
    const GameDef& g = games[static_cast<size_t>(index)];
    const int slots = save_slots_for(g);
    m.load_labels.assign(static_cast<size_t>(slots), std::string());
    for (int i = 0; i < slots; ++i) {
        m.load_labels[static_cast<size_t>(i)] = save_label_for(g, i);
    }
}

bool menu_open(const Menu& m) { return m.screen != MenuScreen::Closed; }

// OPTIONS row indices.  The touch layout row only exists on Android, where the
// on-screen controls are drawn at all.
constexpr int kOptionsMusicRow = 7;
#ifdef JILL_ANDROID
constexpr int kOptionsTouchRow = 8;
constexpr int kOptionsTouchEnableRow = 9;
constexpr int kOptionsBackRow = 10;
#else
constexpr int kOptionsBackRow = 8;
#endif

int& menu_sel(Menu& m) {
    switch (m.screen) {
        case MenuScreen::Episodes:
            return m.ep_sel;
        case MenuScreen::CustomLevels:
            return m.custom_sel;
        case MenuScreen::DemoSelect:
            return m.demo_game_sel;
        case MenuScreen::DemoChoice:
            return m.demo_sel;
        case MenuScreen::StorySelect:
            return m.story_sel;
        case MenuScreen::Story:
            return m.story_page;
        case MenuScreen::Options:
            return m.opt_sel;
        case MenuScreen::Hud:
            return m.hud_sel;
        case MenuScreen::Video:
            return m.video_sel;
        case MenuScreen::Audio:
            return m.audio_sel;
        case MenuScreen::Menus:
            return m.menus_sel;
        case MenuScreen::Controls:
            return m.ctrl_sel;
        case MenuScreen::Cheats:
            return m.cheat_sel;
        case MenuScreen::Enhancements:
            return m.enh_sel;
        case MenuScreen::SaveGame:
        case MenuScreen::LoadGame:
            return m.save_sel;
        case MenuScreen::HighScores:
            return m.hi_sel;
        case MenuScreen::NoisemakerSelect:
        case MenuScreen::Noisemaker:
            return m.nm_sel;
        case MenuScreen::SoundTest:
            return m.noise_sel;
        case MenuScreen::MusicPlayer:
            return m.music_sel;
        case MenuScreen::Assets:
            return m.assets_sel;
        case MenuScreen::EditorSelect:
            return m.editor_sel;
        case MenuScreen::EditorBoards:
            return m.editor_board_sel;
        default:
            return m.main_sel;
    }
}

const char* const kActionLabel[ACT_COUNT] = {"MOVE LEFT", "MOVE RIGHT",
                                             "MOVE UP", "MOVE DOWN", "JUMP",
                                             "THROW"};

std::string upper_ascii(const char* s) {
    std::string out = s ? s : "";
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

std::string key_name(SDL_Scancode sc) {
    if (sc == SDL_SCANCODE_UNKNOWN) {
        return "-";
    }
    const char* n = SDL_GetScancodeName(sc);
    return (n && *n) ? upper_ascii(n) : "?";
}

std::string pad_name(int button) {
    if (button < 0) {
        return "-";
    }
    const char* n = SDL_GameControllerGetStringForButton(
        static_cast<SDL_GameControllerButton>(button));
    std::string out = upper_ascii(n);
    for (char& c : out) {
        if (c == '_') {
            c = ' ';
        }
    }
    return out.empty() ? "?" : out;
}

std::string binding_label(const Bindings& b, int action) {
    std::string s = key_name(b.key1[action]);
    if (b.key2[action] != SDL_SCANCODE_UNKNOWN) {
        s += "/" + key_name(b.key2[action]);
    }
    if (b.pad[action] >= 0) {
        s += " [" + pad_name(b.pad[action]) + "]";
    }
    return s;
}

const char* hud_bg_name(int bg) {
    switch (bg) {
        case 0: return "BLACK";
        case 1: return "DARK BLUE";
        case 2: return "DARK GREEN";
        case 4: return "DARK RED";
        case 5: return "DARK PURPLE";
        case 6: return "BROWN";
        case 8: return "GREY";
        case -2: return "SUIT";
        case -3: return "SUIT VIBRANT";
        default: return "CUSTOM";
    }
}

int next_hud_bg(int bg) {
    static const int kOrder[] = {8, 0, 1, 2, 4, 6, 5, -2, -3};
    const int n = static_cast<int>(sizeof(kOrder) / sizeof(kOrder[0]));
    for (int i = 0; i < n; ++i) {
        if (kOrder[i] == bg) {
            return kOrder[(i + 1) % n];
        }
    }
    return 8;
}

// HUD text colours: the 16 EGA palette entries the original text routines use.
const char* hud_text_name(int c) {
    static const char* const kNames[16] = {
        "BLACK", "BLUE", "GREEN", "CYAN", "RED", "PURPLE", "BROWN", "WHITE",
        "GREY", "LT BLUE", "LT GREEN", "LT CYAN", "LT RED", "LT PURPLE",
        "YELLOW", "BRIGHT WHITE"};
    return kNames[c & 0x0F];
}

int next_hud_text(int c) { return (c + 1) & 0x0F; }

// HUD/menu text size and menu layout zoom.  Percent of the original cells;
// 100 is the default and leaves every existing layout byte-identical.
const int kUiScales[] = {50, 75, 100, 125, 150, 200};
constexpr int kUiScaleCount =
    static_cast<int>(sizeof(kUiScales) / sizeof(kUiScales[0]));

std::string ui_scale_name(int pct) { return std::to_string(pct) + "%"; }

int ui_scale_step(int pct, int dir) {
    int i = 0;
    for (int k = 0; k < kUiScaleCount; ++k) {
        if (kUiScales[k] == pct) {
            i = k;
            break;
        }
    }
    i = (i + (dir < 0 ? kUiScaleCount - 1 : 1)) % kUiScaleCount;
    return kUiScales[i];
}

int clamp_ui_scale(int pct) {
    int best = kUiScales[2];  // 100
    int best_delta = 1000000;
    for (int k = 0; k < kUiScaleCount; ++k) {
        const int delta = std::abs(pct - kUiScales[k]);
        if (delta < best_delta) {
            best_delta = delta;
            best = kUiScales[k];
        }
    }
    return best;
}

// HUD health colour: -1 keeps the original pip art, 0..15 repaints the pips.
const char* hud_health_name(int c) {
    if (c < 0) {
        return "ORIGINAL";
    }
    return hud_text_name(c);
}

int next_hud_health(int c) {
    if (c < 0) {
        return 0;
    }
    return (c >= 15) ? -1 : c + 1;
}

// --- video settings -------------------------------------------------------
struct VideoSettings {
    int mode = 0;        // 0 windowed, 1 fullscreen, 2 borderless
    int scale = 3;       // windowed integer scale, 1..6
    int resolution = 0;  // 0 desktop, else index into kResolutions
    int high_fps = 60;   // presentation rate, 0 = 18.2 Hz
    int splash = -1;     // -1 auto, 0 off, N = games[N-1] splash
    bool interpolate = true;  // high-framerate smoothing (needs high_fps > 0)
    int interp_pct = 100;     // 0 snap, 100 full smoothing
    int interp_mode = 0;      // 0 linear, 1 smoothstep, 2 ease-out
    bool fps_counter = false; // frame-rate counter overlay
    bool input_lag = false;   // interpolation/response lag overlay
    bool perf_overlay = false; // per-stage CPU timing overlay
    int filter = 0;      // 0 none, 1 smooth, 2 CRT, 3 CRT crisp, 4 CRT blurry
    int blur = 35;       // smooth/CRT blur amount, 0..100
    int color_mode = 0;  // 0 VGA, 1 EGA, 2 CGA
    int playfield_zoom = 100;  // Ant Mode, 75..100 percent
    int ant_sharpness = 0;     // bilinear sharpness, 0..100
    int scaler = 0;      // 0 integer, 1 fractional, 2 vertical, 3 bilinear, 4 fill
    int pixel_aspect = 1;  // 1 DOS 4:3 (1.2x tall pixels), 0 square pixels
    bool widescreen = false;  // wider framebuffer, expanded horizontal view
    int stereo = 0;      // 0 off, 1 row-interlaced, 2 half-width SBS
    int stereo_depth = 2;  // per-eye horizontal separation in source pixels
    int stereo_convergence = 0;  // common inward pull for both eyes
};

// Presentation rates.  The world always ticks at 18.2065 Hz; these only change
// how often the already-ticked frame is presented.
const int kHighFps[] = {0, 36, 60, 90, 120, 144};
constexpr int kHighFpsCount =
    static_cast<int>(sizeof(kHighFps) / sizeof(kHighFps[0]));

std::string high_fps_name(int hz) {
    if (hz <= 0) {
        return "OFF (18.2 FPS)";
    }
    return std::to_string(hz) + " FPS";
}

const char* filter_name(int filter) {
    switch (filter) {
        case 1: return "SMOOTH";
        case 2: return "CRT";
        case 3: return "CRT CRISP";
        case 4: return "CRT BLURRY";
        default: return "NONE";
    }
}

// Both directions are reversible: NONE -> SMOOTH -> CRT -> CRT CRISP ->
// CRT BLURRY -> NONE, and left walks the same chain backwards.
int filter_step(int filter, int delta) { return (filter + 5 + delta) % 5; }

// DOS VGA's 320x200 mode was displayed on a 4:3 monitor, so each source row
// is 1.2x taller than a square pixel (effective picture 320x240).
constexpr float kDosPixelAspect = 1.2f;
float pixel_aspect_value(int mode) { return mode ? kDosPixelAspect : 1.0f; }
const char* pixel_aspect_name(int mode) { return mode ? "DOS 4:3" : "SQUARE"; }

// Frame width for the expanded view.  The Vita's 960x544 panel fits 30 tiles
// at 2x (960 px) with DOS tall pixels (480 px high), so use 480 there; on PC
// 27 tiles (432 px) keeps the picture a comfortable 1.8:1.
int widescreen_width() {
#ifdef JILL_VITA
    return 480;
#else
    return 432;
#endif
}
int ui_center_offset() {
    return Framebuffer::W > 320 ? (Framebuffer::W - 320) / 2 : 0;
}

const char* interp_mode_name(int mode) {
    switch (mode) {
        case 1: return "SMOOTHSTEP";
        case 2: return "EASE OUT";
        default: return "LINEAR";
    }
}

const char* color_mode_name(int mode) {
    switch (mode) {
        case 1: return "EGA";
        case 2: return "CGA";
        default: return "VGA";
    }
}

const char* scaler_name(int scaler) {
    switch (scaler) {
        case 1: return "FRACTIONAL NEAREST";
        case 2: return "VERTICAL BILINEAR";
        case 3: return "FULL BILINEAR";
        case 4: return "FILL (4:3 HANDHELD)";
        default: return "INTEGER";
    }
}

struct ResolutionOption {
    const char* label;
    int w;
    int h;
};

const ResolutionOption kResolutions[] = {
#if defined(JILL_XBOX)
    // Xbox output modes.  The XBE is always full-screen; "DESKTOP" means
    // whatever the console/dashboard booted with, and is presented as 640x480
    // because NXDK's video layer starts unset (the game sets 640x480 itself).
    // 480p/720p need a component/HD AV pack and the dashboard's display
    // settings to allow them; XVideoSetMode fails gracefully when unavailable.
    {"DESKTOP", 0, 0},        {"480p (640x480)", 640, 480},
    {"480p (720x480)", 720, 480}, {"720p (1280x720)", 1280, 720},
#elif defined(JILL_VITA)
    // The Vita panel is 960x544; keep every option inside it.
    {"DESKTOP", 0, 0}, {"960x544", 960, 544}, {"640x480", 640, 480},
    {"480x272", 480, 272},
#else
    {"DESKTOP", 0, 0},   {"640x480", 640, 480},   {"800x600", 800, 600},
    {"1024x768", 1024, 768}, {"1280x720", 1280, 720}, {"1600x900", 1600, 900},
    {"1920x1080", 1920, 1080},
#endif
};
constexpr int kResolutionCount =
    static_cast<int>(sizeof(kResolutions) / sizeof(kResolutions[0]));

int match_resolution(int w, int h) {
    for (int i = 0; i < kResolutionCount; ++i) {
        if (kResolutions[i].w == w && kResolutions[i].h == h) {
            return i;
        }
    }
    return 0;
}
const char* const kWindowModes[] = {"WINDOWED", "FULLSCREEN", "BORDERLESS"};

int window_width(const VideoSettings& v) {
#ifdef JILL_XBOX
    // The window must match the video mode: SDL's Xbox driver asserts that the
    // window surface fits in the framebuffer, and the mode itself comes from
    // XVideoSetMode (see create_screen_sdl()).
    const int w = v.resolution ? kResolutions[v.resolution].w : 640;
#else
    int w = v.resolution ? kResolutions[v.resolution].w
                         : Framebuffer::W * v.scale;
#endif
#ifdef JILL_VITA
    w = std::min(w, 960);
#endif
    return w;
}

int window_height(const VideoSettings& v) {
#ifdef JILL_XBOX
    const int h = v.resolution ? kResolutions[v.resolution].h : 480;
#else
    int h = v.resolution ? kResolutions[v.resolution].h
                         : static_cast<int>(Framebuffer::H * v.scale *
                                            pixel_aspect_value(v.pixel_aspect) +
                                            0.5f);
#endif
#ifdef JILL_VITA
    h = std::min(h, 544);
#endif
    return h;
}

std::string super_jump_name(int n) {
    if (n <= 0) {
        return "OFF";
    }
    return std::to_string(n) + " FEATHERS";
}

int external_theme_count(const Engine& engine) {
    const ExternalVisuals* ext = engine.external_visuals();
    return ext ? static_cast<int>(ext->themes().size()) : 0;
}

std::string menu_theme_name(int t, const std::vector<GameDef>& games,
                            const ExternalVisuals* ext) {
    const int game_count = static_cast<int>(games.size());
    const int ext_count =
        ext ? static_cast<int>(ext->theme_names().size()) : 0;
    if (t <= 0 || t > game_count + ext_count) {
        return "PORT";
    }
    if (t > game_count) {
        return upper_ascii(
            ext->theme_names()[static_cast<size_t>(t - game_count - 1)].c_str());
    }
    return upper_ascii(games[static_cast<size_t>(t - 1)].title.c_str());
}

std::string splash_name(int t, const std::vector<GameDef>& games) {
    if (t < 0) {
        return "AUTO";
    }
    if (t == 0) {
        return "OFF";
    }
    if (t > static_cast<int>(games.size())) {
        return "AUTO";
    }
    return upper_ascii(games[static_cast<size_t>(t - 1)].id.c_str());
}

// Theme 0 is the plain port backdrop, 1..N are the installed games' intro
// boards and N+1.. are the mounted pack's `themes/` images, so the cycle
// length follows the game list plus the pack instead of a fixed 3.
int menu_theme_next(int t, int step, const std::vector<GameDef>& games,
                    int ext_themes) {
    const int n = static_cast<int>(games.size()) + 1 + ext_themes;
    int v = (t + step) % n;
    return (v < 0) ? v + n : v;
}

int splash_next(int t, int step, const std::vector<GameDef>& games) {
    const int n = static_cast<int>(games.size()) + 2;
    int v = ((t + 1) + step) % n;
    if (v < 0) {
        v += n;
    }
    return v - 1;
}

// Classic HUD/menu frame sources: 0 = the running game's own shapes, N = the
// N-th installed game's shape bank (shape entry 3 frame, entry 7 window).
std::string frame_source_name(int src, const std::vector<GameDef>& games) {
    if (src <= 0 || src > static_cast<int>(games.size())) {
        return "CURRENT";
    }
    return upper_ascii(games[static_cast<size_t>(src - 1)].title.c_str());
}

int frame_source_next(int src, int step, int game_count) {
    const int n = game_count + 1;
    int v = (src + step) % n;
    return (v < 0) ? v + n : v;
}

int external_border_count(const Engine& engine) {
    const ExternalVisuals* ext = engine.external_visuals();
    return ext ? static_cast<int>(ext->border_names().size()) : 0;
}

// Menu BORDER values: -1 = THEME, 0 = CURRENT, 1..N = installed game,
// N+1..N+B = external `borders/` assets in discovery order.
std::string menu_border_name(int src, const std::vector<GameDef>& games,
                             const ExternalVisuals* ext) {
    if (src < 0) {
        return "THEME";
    }
    const int game_count = static_cast<int>(games.size());
    if (src > game_count && ext) {
        const int i = src - game_count - 1;
        if (i >= 0 && i < static_cast<int>(ext->border_names().size())) {
            return upper_ascii(
                ext->border_names()[static_cast<size_t>(i)].c_str());
        }
    }
    return frame_source_name(src, games);
}

int menu_border_next(int src, int step, int game_count, int ext_borders) {
    const int n = game_count + 2 + ext_borders;
    int v = ((src + 1) + step) % n;
    if (v < 0) {
        v += n;
    }
    return v - 1;
}

std::string hud_panel_name(const std::string& name) {
    return name.empty() ? "ORIGINAL" : upper_ascii(name.c_str());
}

// The HUD list depends on the current style: classic panels are 64x84, modern
// ones are the full-width bar.
std::vector<std::string> hud_panel_names(const ExternalVisuals* ext,
                                         bool classic) {
    std::vector<std::string> out;
    if (!ext) {
        return out;
    }
    for (const ExternalHud& h : ext->huds()) {
        if (h.classic == classic) {
            out.push_back(h.name);
        }
    }
    return out;
}

std::string hud_panel_next(const std::string& current, bool classic,
                           const ExternalVisuals* ext) {
    std::vector<std::string> names = hud_panel_names(ext, classic);
    if (names.empty()) {
        return std::string();
    }
    int idx = -1;
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i] == current) {
            idx = static_cast<int>(i);
            break;
        }
    }
    idx = (idx + 1) % static_cast<int>(names.size() + 1);
    return idx == 0 ? std::string() : names[static_cast<size_t>(idx - 1)];
}

std::string hud_layout_name(const ExternalVisuals* ext,
                            const std::string& name) {
    if (name.empty()) {
        return "ORIGINAL";
    }
    if (ext && ext->layout(name)) {
        return upper_ascii(name.c_str());
    }
    return upper_ascii(name.c_str()) + " (MISSING)";
}

std::string hud_layout_next(const ExternalVisuals* ext,
                            const std::string& current, int dir) {
    std::vector<std::string> names;
    names.push_back(std::string());
    if (ext) {
        for (const std::string& name : ext->layout_names()) {
            names.push_back(name);
        }
    }
    int idx = -1;
    auto same_name = [](const std::string& a, const std::string& b) {
        if (a.size() != b.size()) {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i) {
            char ca = a[i];
            char cb = b[i];
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
            if (ca != cb) {
                return false;
            }
        }
        return true;
    };
    for (size_t i = 0; i < names.size(); ++i) {
        if (same_name(names[i], current)) {
            idx = static_cast<int>(i);
            break;
        }
    }
    const int count = static_cast<int>(names.size());
    idx = (idx + (dir < 0 ? count - 1 : 1)) % count;
    return names[static_cast<size_t>(idx)];
}

std::string font_name_next(const std::string& current,
                           const ExternalVisuals* ext) {
    const int count =
        ext ? static_cast<int>(ext->font_names().size()) : 0;
    int idx = -1;
    for (int i = 0; i < count; ++i) {
        if (ext->font_names()[static_cast<size_t>(i)] == current) {
            idx = i;
            break;
        }
    }
    idx = (idx + 1) % (count + 1);
    return idx == 0 ? std::string()
                    : ext->font_names()[static_cast<size_t>(idx - 1)];
}

std::string font_name(const std::string& name) {
    return name.empty() ? "ORIGINAL" : upper_ascii(name.c_str());
}

std::string midi_device_label(const MusicPlayer& audio) {
    const int index = audio.midi_device();
    if (index >= 0) {
        const std::vector<std::string> names = MusicPlayer::midi_devices();
        if (index < static_cast<int>(names.size())) {
            return upper_ascii(names[static_cast<size_t>(index)].c_str());
        }
    }
    const std::vector<std::string> names = MusicPlayer::midi_devices();
    return names.empty() ? "OFF (NO DEVICE)" : "OFF (OPL2)";
}

const GameDef* frame_source_game(int src,
                                 const std::vector<GameDef>& games) {
    if (src <= 0 || src > static_cast<int>(games.size())) {
        return nullptr;
    }
    return &games[static_cast<size_t>(src - 1)];
}

bool apply_hud_frame(Engine& engine, const std::vector<GameDef>& games,
                     int src) {
    std::string err;
    if (!engine.set_hud_frame_game(frame_source_game(src, games), err)) {
        std::fprintf(stderr, "hud frame: %s\n", err.c_str());
        return false;
    }
    return true;
}

bool apply_theme_frame(Engine& engine, const std::vector<GameDef>& games,
                       int theme) {
    const GameDef* g = nullptr;
    if (theme >= 1 && theme <= static_cast<int>(games.size())) {
        g = &games[static_cast<size_t>(theme - 1)];
    }
    std::string err;
    if (!engine.set_classic_frame_game(g, err)) {
        std::fprintf(stderr, "menu theme frame: %s\n", err.c_str());
        return false;
    }
    return true;
}

bool apply_menu_frame(Engine& engine, const std::vector<GameDef>& games,
                      int src, int theme) {
    const int game_count = static_cast<int>(games.size());
    engine.set_menu_border_ext(src > game_count ? src - game_count - 1 : -1);
    const GameDef* g = nullptr;
    if (src < 0) {
        // BORDER = THEME follows the selected menu theme's game (plain/external
        // themes fall back to the running game's shape 7).
        if (theme >= 1 && theme <= game_count) {
            g = &games[static_cast<size_t>(theme - 1)];
        }
    } else {
        g = frame_source_game(src, games);
    }
    std::string err;
    if (!engine.set_menu_frame_game(g, err)) {
        std::fprintf(stderr, "menu frame: %s\n", err.c_str());
        return false;
    }
    return true;
}

std::vector<std::string> menu_items(const Menu& m, bool started,
                                    const VideoSettings& video,
                                    const Engine& engine,
                                    const Bindings& bindings,
                                    const std::vector<GameDef>& games,
                                    const MusicPlayer& audio,
                                    const ExternalAssets& assets) {
    switch (m.screen) {
        case MenuScreen::Main: {
            std::vector<std::string> v;
            if (started) {
                v.push_back("RESUME");
                v.push_back("SAVE GAME");
                v.push_back("RESTORE GAME");
                v.push_back("START GAME");
                v.push_back("HIGH SCORES");
                v.push_back("OPTIONS");
                v.push_back("CHEATS");
                v.push_back("NOISEMAKER");
                v.push_back("JILL MAKER");
                v.push_back("QUIT TO MAIN MENU");
                v.push_back("QUIT");
            } else {
                v.push_back("START GAME");
                v.push_back("DEMO");
                v.push_back("RESTORE GAME");
                v.push_back("STORY");
                v.push_back("HIGH SCORES");
                v.push_back("OPTIONS");
                v.push_back("NOISEMAKER");
                v.push_back("JILL MAKER");
                v.push_back("QUIT");
            }
            return v;
        }
        case MenuScreen::EditorSelect: {
            std::vector<std::string> v;
            for (const GameDef& g : games) {
                v.push_back(upper_ascii(g.title.c_str()));
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::EditorBoards: {
            std::vector<std::string> v;
            if (m.editor_game >= 0 &&
                m.editor_game < static_cast<int>(games.size())) {
                const GameDef& g = games[static_cast<size_t>(m.editor_game)];
                for (int i = 0; i < g.board_count(); ++i) {
                    v.push_back("BOARD " + upper_ascii(g.board(i).c_str()));
                }
            }
            v.push_back("NEW LEVEL");
            // Both styles use only standard object records.  The original
            // games recognise a map by its "map" filename, so use the
            // maker's SAVE MAP TO GAME DATA row after authoring one.
            v.push_back("NEW MAP (BOARD)");
            v.push_back("NEW MAP (OVERWORLD)");
            if (m.editor_game >= 0) {
                for (const CustomLevelEntry& c :
                     custom_levels(games, m.editor_game)) {
                    v.push_back("CUSTOM " + upper_ascii(c.stem.c_str()));
                }
            }
            v.push_back("DIALOG EDITOR");
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::CustomLevels: {
            std::vector<std::string> v;
            for (const CustomLevelEntry& c : custom_levels(games, -1)) {
                if (c.game < 0 || c.game >= static_cast<int>(games.size())) {
                    continue;
                }
                v.push_back(upper_ascii(
                                games[static_cast<size_t>(c.game)].title.c_str()) +
                            ": " + upper_ascii(c.stem.c_str()));
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::NoisemakerSelect: {
            std::vector<std::string> v;
            for (const GameDef& g : games) {
                v.push_back(upper_ascii(g.title.c_str()));
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::Noisemaker:
            return {};
        case MenuScreen::Episodes: {
            std::vector<std::string> v;
            for (const GameDef& g : games) {
                v.push_back(upper_ascii(g.title.c_str()));
            }
            v.push_back("CUSTOM LEVELS");
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::DemoSelect: {
            std::vector<std::string> v;
            for (int i : demo_games(games)) {
                v.push_back(upper_ascii(games[static_cast<size_t>(i)].title.c_str()));
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::DemoChoice: {
            std::vector<std::string> v;
            if (m.demo_game >= 0 &&
                m.demo_game < static_cast<int>(games.size())) {
                const int count =
                    demo_count_for(games[static_cast<size_t>(m.demo_game)]);
                for (int i = 0; i < count; ++i) {
                    v.push_back("DEMO " + std::to_string(i + 1));
                }
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::StorySelect: {
            std::vector<std::string> v;
            for (const GameDef& g : games) {
                v.push_back(upper_ascii(g.title.c_str()));
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::Story:
            return {};
        case MenuScreen::MusicPlayer: {
            std::vector<std::string> v;
            for (const std::string& track : m.music_tracks) {
                const bool playing =
                    !m.music_track.empty() &&
                    lower_ascii(track) == lower_ascii(m.music_track);
                v.push_back((playing ? "* " : "") +
                            upper_ascii(track.c_str()));
            }
            if (v.empty()) {
                v.push_back("NO TRACKS IN GAME DATA");
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::Options:
#ifdef JILL_ANDROID
            return {"HUD", "VIDEO", "SOUND", "CONTROLS", "MENUS",
                    "GAMEPLAY", "ASSETS", "MUSIC PLAYER", "TOUCH CONTROLS",
                    std::string("ON-SCREEN PAD: ") +
                        (g_touch_enabled ? "ON" : "OFF"),
                    "BACK"};
#else
            return {"HUD", "VIDEO", "SOUND", "CONTROLS", "MENUS",
                    "GAMEPLAY", "ASSETS", "MUSIC PLAYER", "BACK"};
#endif
        case MenuScreen::Video: {
            char size[64];
            if (video.resolution) {
                std::snprintf(size, sizeof(size), "WINDOW SIZE: AUTO (%dx%d)",
                              window_width(video), window_height(video));
            } else {
                std::snprintf(size, sizeof(size), "WINDOW SIZE: %dx (%dx%d)",
                              video.scale, window_width(video),
                              window_height(video));
            }
            return {std::string("WINDOW TYPE: ") +
                        kWindowModes[video.mode % 3],
                    size,
                    std::string("RESOLUTION: ") +
                        kResolutions[video.resolution % kResolutionCount].label,
                    std::string("HIGH FRAMERATE: ") +
                        high_fps_name(video.high_fps),
                    std::string("INTERPOLATION: ") +
                        (video.high_fps <= 0
                             ? "N/A (HIGH FRAMERATE OFF)"
                             : std::to_string(video.interp_pct) + "%"),
                    std::string("INTERP MODE: ") +
                        interp_mode_name(video.interp_mode),
                    std::string("FILTER: ") + filter_name(video.filter),
                    std::string("BLUR: ") + std::to_string(video.blur) + "%",
                    std::string("COLOUR: ") + color_mode_name(video.color_mode),
                    std::string("SCALER: ") + scaler_name(video.scaler),
                    std::string("PIXEL ASPECT: ") +
                        pixel_aspect_name(video.pixel_aspect),
                    std::string("WIDESCREEN: ") +
                        (video.widescreen ? "ON" : "OFF"),
                    std::string("FPS COUNTER: ") +
                        (video.fps_counter ? "ON" : "OFF"),
                    "BACK"};
        }
        case MenuScreen::Audio:
            return {std::string("MUSIC: ") + (m.music_on ? "ON" : "OFF"),
                    std::string("MUSIC VOLUME: ") +
                        std::to_string(m.music_volume) + "%",
                    std::string("SFX: ") + (m.sfx_on ? "ON" : "OFF"),
                    std::string("SFX VOLUME: ") +
                        std::to_string(m.sfx_volume) + "%",
                    std::string("PC SPEAKER: ") +
                        (m.pc_speaker ? "ON" : "OFF"),
                    std::string("MIDI OUT: ") + midi_device_label(audio),
                    std::string("MUSIC MODE: ") +
                        MusicPlayer::music_mode_name(audio.music_mode()),
                    "SOUND TEST",
                    "BACK"};
        case MenuScreen::Hud:
            return {std::string("STYLE: ") +
                        (engine.hud_classic() ? "CLASSIC" : "MODERN"),
                    std::string("BACKGROUND: ") +
                        hud_bg_name(engine.hud_bg()),
                    std::string("TEXT: ") + hud_text_name(engine.hud_text()),
                    std::string("HEALTH: ") +
                        hud_health_name(engine.hud_health()),
                    std::string("PORTRAIT: ") +
                        (engine.hud_portrait() ? "ON" : "OFF"),
                    std::string("PANEL: ") +
                        hud_panel_name(m.hud_panel),
                    std::string("FRAME: ") +
                        frame_source_name(m.hud_frame, games),
                    std::string("LAYOUT: ") +
                        hud_layout_name(engine.external_visuals(),
                                        m.hud_layout),
                    std::string("FONT SIZE: ") +
                        ui_scale_name(engine.hud_font_scale()),
                    std::string("NO HUD: ") +
                        (engine.hud_hidden() ? "ON" : "OFF"),
                    std::string("INPUT LAG: ") +
                        (video.input_lag ? "ON" : "OFF"),
                    std::string("PERF: ") +
                        (video.perf_overlay ? "ON" : "OFF"),
                    "BACK"};
        case MenuScreen::Menus:
            return {std::string("BORDER: ") +
                        menu_border_name(m.menu_frame, games,
                                         engine.external_visuals()),
                    std::string("THEME: ") +
                        menu_theme_name(engine.menu_theme(), games,
                                        engine.external_visuals()),
                    std::string("SPLASH: ") + splash_name(video.splash, games),
                    std::string("FONT: ") + font_name(m.menu_font),
                    std::string("SCALE: ") + ui_scale_name(m.menu_scale),
                    std::string("TEXT SIZE: ") +
                        ui_scale_name(m.menu_font_scale),
                    "BACK"};
        case MenuScreen::Controls: {
            std::vector<std::string> v;
            for (int i = 0; i < ACT_COUNT; ++i) {
                v.push_back(std::string(kActionLabel[i]) + ": " +
                            binding_label(bindings, i));
            }
            v.push_back("STICK DEADZONE: " + std::to_string(m.deadzone) + "%");
            v.push_back("RESET CONTROLS TO DEFAULT");
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::Cheats:
            return {std::string("INVINCIBLE: ") +
                        (engine.invincible() ? "ON" : "OFF"),
                    std::string("DEBUG FLY: ") +
                        Engine::debug_fly_label(engine.debug_fly()),
                    std::string("SUPER JUMP: ") +
                        super_jump_name(engine.super_jump()),
                    "ADD KNIFE", "ADD KEY", "ADD GEM", "ADD BLADE",
                    "REFILL HEALTH",
                    "BECOME JILL", "BECOME FROG", "BECOME PHOENIX",
                    "BECOME SPIDER", "BECOME FISH", "LEVEL SELECT", "BACK"};
        case MenuScreen::SaveGame: {
            std::vector<std::string> v;
            const int slots = engine.save_slots();
            for (int i = 0; i < slots; ++i) {
                const std::string& label = engine.save_label(i);
                char line[80];
                std::snprintf(line, sizeof(line), "SLOT %d: %s", i + 1,
                              label.empty() ? "EMPTY" : label.c_str());
                v.push_back(line);
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::LoadGame: {
            std::vector<std::string> v;
            int idx = m.load_game_index;
            if (idx < 0 || idx >= static_cast<int>(games.size())) {
                idx = 0;
            }
            v.push_back(std::string("EPISODE: ") +
                        upper_ascii(games[static_cast<size_t>(idx)].title.c_str()));
            const int slots = static_cast<int>(m.load_labels.size());
            for (int i = 0; i < slots; ++i) {
                const std::string& label = m.load_labels[static_cast<size_t>(i)];
                char line[80];
                std::snprintf(line, sizeof(line), "SLOT %d: %s", i + 1,
                              label.empty() ? "EMPTY" : label.c_str());
                v.push_back(line);
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::HighScores: {
            std::vector<std::string> v;
            int idx = m.hi_game;
            if (idx < 0 || idx >= static_cast<int>(games.size())) {
                idx = 0;
            }
            v.push_back(std::string("EPISODE: ") +
                        upper_ascii(games[static_cast<size_t>(idx)].title.c_str()));
            if (m.hi_scores.entries.empty()) {
                v.push_back("NO SCORES YET");
            } else {
                for (size_t i = 0; i < m.hi_scores.entries.size(); ++i) {
                    const HiEntry& e = m.hi_scores.entries[i];
                    std::string name = e.name;
                    if (name.size() > 8) {
                        name.resize(8);
                    }
                    char line[80];
                    std::snprintf(line, sizeof(line), "%2d  %-8s %lu",
                                  static_cast<int>(i + 1), name.c_str(),
                                  static_cast<unsigned long>(e.score));
                    v.push_back(line);
                }
            }
            v.push_back("BACK");
            return v;
        }
        case MenuScreen::Enhancements:
            return {std::string("FIRE WHILE CROUCHED: ") +
                        (engine.fire_while_crouched() ? "ON" : "OFF"),
                    std::string("MAX KNIVES: ") +
                        (engine.max_knives() >= 5 ? "5" : "3"),
                    std::string("RETAIN ITEMS BETWEEN LEVELS: ") +
                        (engine.retain_items() ? "ON" : "OFF"),
                    std::string("FASTER DIALOG BOXES: ") +
                        (engine.fast_dialogs() ? "ON" : "OFF"),
                    std::string("AIR JUMP BUFFER: ") +
                        (engine.air_jump_buffer() ? "ON" : "OFF"),
                    std::string("MINIMAP: ") +
                        (engine.minimap() ? "ON" : "OFF"),
                    std::string("CENTER FISH SHOT: ") +
                        (engine.center_fish_shot() ? "ON" : "OFF"),
                    std::string("JILL LOOK: ") +
                        player_look_name(games, engine.player_look()),
                    std::string("JILL COLOUR: ") +
                        player_suit_name(engine.player_suit()),
                    std::string("ANIMATED WATER: ") +
                        (engine.animated_water() ? "ON" : "OFF"),
                    std::string("TURTLE MODE: ") +
                        (engine.turtle() ? "ON" : "OFF"),
                    std::string("RESPAWN: ") +
                        (engine.respawn_mode() == 1
                             ? "RESET TO LEVEL START"
                             : (engine.respawn_mode() == 2 ? "NO RESET"
                                                           : "CHECKPT STATE")),
                    std::string("PHOENIX WATER DEATH: ") +
                        (engine.phoenix_water_death() ? "ON" : "OFF"),
                    std::string("THROW FROM VINES: ") +
                        (engine.throw_from_vines() ? "ON" : "OFF"),
                    std::string("HUD DAMAGE FLASH: ") +
                        (engine.hud_damage_flash() ? "ON" : "OFF"),
                    std::string("JILL DAMAGE FLASH: ") +
                        (engine.jill_damage_flash() ? "ON" : "OFF"),
                    "BACK"};
        case MenuScreen::SoundTest: {
            std::string set = "SET: ";
            if (!games.empty()) {
                const size_t i = static_cast<size_t>(
                    std::max(0, std::min(m.noise_set,
                                         static_cast<int>(games.size()) - 1)));
                set += upper_ascii(games[i].title.c_str());
            } else {
                set += "NO GAMES";
            }
            if (!m.noise_loaded) {
                set += "  (NO BANK)";
            }
            char line[96];
            const int slot = m.noise_sound & 0x3F;
            if (audio.sfx_has_sample(slot)) {
                std::snprintf(line, sizeof(line), "SOUND %02X: %s  %.2fS",
                              slot, sfx_sample_name(slot),
                              audio.sfx_sample_seconds(slot));
            } else {
                std::snprintf(line, sizeof(line), "SOUND %02X: %s  SILENT",
                              slot, sfx_sample_name(slot));
            }
            return {set, line, "PLAY", "BACK"};
        }
        case MenuScreen::Assets: {
            std::vector<std::string> v;
            std::string pack_label = "ORIGINAL ART";
            if (assets.active()) {
                pack_label = upper_ascii(assets.active()->name.c_str());
            } else if (assets.autoload()) {
                pack_label = "AUTOLOAD";
            }
            v.push_back(std::string("PACK: ") + pack_label);
            for (const PackInfo& p : assets.packs()) {
                const bool active =
                    assets.active() && assets.active()->id == p.id;
                v.push_back(std::string(active ? "* " : "  ") +
                            upper_ascii(p.name.c_str()) +
                            (p.is_zip ? " [ZIP]" : ""));
            }
            v.push_back("RESCAN FOLDER");
            v.push_back("BACK");
            return v;
        }
        default:
            return {};
    }
}

// Cached 320x200 backdrop for the menu themes.  The original front end shows
// each episode's intro board behind the text menu; the menu panel itself is
// framed with that board's own tiles (a solid tile for the border ring, its
// most common walkable tile for the interior).
struct ThemeTile {
    bool ok = false;
    int w = 0;
    int h = 0;
    std::vector<uint8_t> px;
};

struct ThemeBackdrop {
    int built = -1;
    std::vector<uint8_t> px;
    // Classic menu picture section from the intro board: tiles (113,54) to
    // (127,63), 15x10 cells = 240x160 px.
    std::vector<uint8_t> classic_px;
    ThemeTile frame;
    ThemeTile fill;
};

// Front-end STORY: board-page screens from a game's intro board.  Each page is
// a full 320x200 render anchored on a CHECKPT whose p13 is the page number and
// whose p1b links to the next page (0 = end).
struct StoryViewer {
    int built = -1;
    std::vector<std::vector<uint8_t>> pages;
    uint8_t palette[768] = {};
    bool palette_ready = false;
};

// Start-up publisher/loading and Onesimus title cards.  The Jill loading card
// uses each episode's own shape-7 window; the Onesimus cards rebuild the ARK
// and title pages from the original strings with the game font.
struct SplashImage {
    int built = -1;
    std::vector<std::vector<uint8_t>> pages;
    uint8_t palette[768] = {};
    bool palette_ready = false;
};

void splash_text_6(Framebuffer& fb, Engine& engine, int y, uint8_t colour,
                   const char* s) {
    const int w = static_cast<int>(std::strlen(s)) * 6;
    engine.draw_text(fb, (Framebuffer::W - w) / 2, y, colour, s);
}

void splash_text_8(Framebuffer& fb, Engine& engine, int y, uint8_t colour,
                   const char* s) {
    const int w = static_cast<int>(std::strlen(s)) * 8;
    engine.draw_text_8(fb, (Framebuffer::W - w) / 2, y, colour, s);
}

void splash_scaled_text(Framebuffer& fb, Engine& engine, int x, int y,
                        uint8_t colour, int scale, const char* s) {
    if (scale <= 1) {
        engine.draw_text(fb, x, y, colour, s);
        return;
    }
    Framebuffer tmp;
    engine.draw_text(tmp, 0, 0, colour, s);
    const int w = static_cast<int>(std::strlen(s)) * 6;
    for (int yy = 0; yy < 8; ++yy) {
        for (int xx = 0; xx < w; ++xx) {
            if (tmp.get(xx, yy) != 0) {
                fb.fill_rect(x + xx * scale, y + yy * scale, scale, scale,
                             colour);
            }
        }
    }
}

void splash_scaled_colour_text(Framebuffer& fb, Engine& engine, int x, int y,
                               int scale, const char* s,
                               const uint8_t* colours, int colour_count) {
    const int adv = 6 * scale;
    int ci = 0;
    for (int i = 0; s[i] != '\0'; ++i) {
        if (s[i] != ' ') {
            char one[2] = {s[i], '\0'};
            splash_scaled_text(fb, engine, x + i * adv, y,
                               colours[ci % colour_count], scale, one);
            ++ci;
        }
    }
}

std::string splash_game_title(const GameDef& g) {
    if (g.id == "jill1") {
        return "Jill of the Jungle";
    }
    if (g.id == "jill2") {
        return "Jill Goes Underground";
    }
    if (g.id == "jill3") {
        return "Jill Saves The Prince";
    }
    return upper_ascii(g.title.c_str());
}

void build_loading_splash(SplashImage& img, const GameDef& g, Engine& art) {
    Framebuffer fb;
    const int bx = 64;
    const int by = 60;
    const int bw = 192;
    const int bh = 72;
    art.draw_menu_window(fb, bx, by, bw, bh);
    splash_text_6(fb, art, by + 8, 15, "A NEW RELEASE FROM");
    splash_text_8(fb, art, by + 18, 15, "Epic MegaGames");
    const std::string title = splash_game_title(g);
    splash_text_8(fb, art, by + 32, 10, title.c_str());
    splash_text_6(fb, art, by + 47, 15, "PRODUCED BY");
    splash_text_6(fb, art, by + 55, 15, "TIM SWEENEY");
    splash_text_6(fb, art, 164, 9, "NOW LOADING, PLEASE WAIT...");
    img.pages.push_back(std::move(fb.px));
}

void build_onesimus_ark_splash(SplashImage& img, Engine& art) {
    Framebuffer fb;
    static const uint8_t ark_colours[3] = {12, 14, 10};
    const int ark_scale = 9;
    const char* ark = "A R K";
    const int ark_w = static_cast<int>(std::strlen(ark)) * 6 * ark_scale;
    splash_scaled_colour_text(fb, art, (Framebuffer::W - ark_w) / 2, 14,
                              ark_scale, ark, ark_colours, 3);
    const char* multi = "Multimedia Publishing";
    const int multi_scale = 2;
    const int multi_w =
        static_cast<int>(std::strlen(multi)) * 6 * multi_scale;
    splash_scaled_text(fb, art, (Framebuffer::W - multi_w) / 2, 98, 15,
                       multi_scale, multi);
    const char* presents = "Presents";
    const int pres_w =
        static_cast<int>(std::strlen(presents)) * 6 * multi_scale;
    splash_scaled_text(fb, art, (Framebuffer::W - pres_w) / 2, 120, 15,
                       multi_scale, presents);
    img.pages.push_back(std::move(fb.px));
}

void build_onesimus_title_splash(SplashImage& img, Engine& art) {
    Framebuffer fb;
    static const uint8_t title_colours[8] = {12, 6, 14, 10, 10, 9, 13, 12};
    const int title_scale = 5;
    const char* title = "ONESIMUS";
    const int title_w =
        static_cast<int>(std::strlen(title)) * 6 * title_scale;
    splash_scaled_colour_text(fb, art, (Framebuffer::W - title_w) / 2, 8,
                              title_scale, title, title_colours, 8);
    const char* quest = "A QUEST FOR";
    const int quest_scale = 3;
    const int quest_w = static_cast<int>(std::strlen(quest)) * 6 * quest_scale;
    splash_scaled_text(fb, art, (Framebuffer::W - quest_w) / 2, 54, 6,
                       quest_scale, quest);
    const char* freedom = "FREEDOM";
    const int free_w =
        static_cast<int>(std::strlen(freedom)) * 6 * quest_scale;
    splash_scaled_text(fb, art, (Framebuffer::W - free_w) / 2, 76, 6,
                       quest_scale, freedom);
    splash_text_8(fb, art, 112, 15, "Bible quotes from The Living Bible (c)");
    splash_text_8(fb, art, 126, 15, "1971 used with permission of Tyndale");
    splash_text_8(fb, art, 140, 15, "House Publishers, Inc., Wheaton IL");
    splash_text_8(fb, art, 154, 15, "60189.  All rights reserved.");
    img.pages.push_back(std::move(fb.px));
}

void ensure_splash_image(SplashImage& img, int index,
                         const std::vector<GameDef>& games) {
    if (img.built == index) {
        return;
    }
    img.built = index;
    img.pages.clear();
    img.palette_ready = false;
    if (index < 1 || index > static_cast<int>(games.size())) {
        return;
    }
    const GameDef& g = games[static_cast<size_t>(index - 1)];
    img.palette_ready = load_palette(g.palette, img.palette);
    std::unique_ptr<Engine> art_storage(new Engine());
    Engine& art = *art_storage;
    std::string err;
    if (!art.init(g, err)) {
        std::fprintf(stderr, "splash %s: %s\n", g.id.c_str(), err.c_str());
        return;
    }
    if (g.id == "onesimus") {
        build_onesimus_ark_splash(img, art);
        build_onesimus_title_splash(img, art);
    } else {
        build_loading_splash(img, g, art);
    }
}

void dump_splash_pages(const std::vector<GameDef>& games, int index,
                       const std::string& prefix) {
    SplashImage img;
    ensure_splash_image(img, index, games);
    uint8_t palette[768];
    if (img.palette_ready) {
        std::memcpy(palette, img.palette, sizeof(palette));
    } else {
        vga_default_palette(palette);
    }
    for (size_t i = 0; i < img.pages.size(); ++i) {
        const std::string path =
            prefix + std::to_string(i + 1) + std::string(".ppm");
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) {
            std::fprintf(stderr, "cannot write %s\n", path.c_str());
            continue;
        }
        std::fprintf(f, "P6\n%d %d\n255\n", Framebuffer::W, Framebuffer::H);
        for (uint8_t c : img.pages[i]) {
            uint8_t rgb[3] = {palette[c * 3 + 0], palette[c * 3 + 1],
                              palette[c * 3 + 2]};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
        std::printf("wrote %s\n", path.c_str());
    }
}

void ensure_theme_backdrop(ThemeBackdrop& tb, int theme,
                           const std::vector<GameDef>& games,
                           const ExternalVisuals* ext) {
    if (tb.built == theme) {
        return;
    }
    tb.built = theme;
    tb.px.clear();
    tb.classic_px.clear();
    tb.frame = ThemeTile{};
    tb.fill = ThemeTile{};
    const int game_count = static_cast<int>(games.size());
    if (theme < 1 || theme > game_count) {
        // Pack themes are plain 320x200 pictures; no board frame tiles.
        const int ext_count =
            ext ? static_cast<int>(ext->themes().size()) : 0;
        if (theme > game_count && theme <= game_count + ext_count) {
            tb.px = ext->themes()[static_cast<size_t>(theme - game_count - 1)];
        }
        return;
    }
    const GameDef& g = games[static_cast<size_t>(theme - 1)];
    std::unique_ptr<Engine> tmp_storage(new Engine());
    Engine& tmp = *tmp_storage;
    std::string err;
    if (!tmp.init(g, err)) {
        return;
    }
    if (!tmp.load_board(g.intro_board, err)) {
        return;
    }
    tmp.finish_dialogs();  // the backdrop shows the whole intro page at once
    // Intro-board picture panel: tiles (36,0) to (55,13) inclusive, i.e. a
    // 20x14-cell (320x224 px) rectangle.  The TEXT6/TEXT8 objects inside it are
    // the story/credits copy, so they are hidden; the tiles alone make the
    // menu artwork.  The panel is exactly one screen wide, so only the vertical
    // centre crop is needed.
    constexpr int kPanelCol = 36;
    constexpr int kPanelRow = 0;
    constexpr int kPanelW = 20;
    constexpr int kPanelH = 14;
    const int panel_x = kPanelCol * 16;
    const int panel_y = kPanelRow * 16;
    const int cam_x = panel_x + (kPanelW * 16 - Framebuffer::W) / 2;
    const int cam_y = panel_y + (kPanelH * 16 - Framebuffer::H) / 2;
    tmp.set_hide_text_kinds(true);
    Framebuffer fb;
    tmp.render_at(fb, cam_x, cam_y, false);
    tb.px = std::move(fb.px);

    // Classic menu picture: the original intro board section at tiles
    // (113,54)..(127,63).  Keep TEXT6/TEXT8 visible: this section includes the
    // "THIS GAME IS SHAREWARE" copy.
    constexpr int kClassicCol = 113;
    constexpr int kClassicRow = 54;
    constexpr int kClassicW = 240;
    constexpr int kClassicH = 160;
    tmp.set_hide_text_kinds(false);
    Framebuffer classic;
    tmp.render_at(classic, kClassicCol * 16, kClassicRow * 16, false);
    tb.classic_px.resize(static_cast<size_t>(kClassicW) * kClassicH);
    for (int y = 0; y < kClassicH; ++y) {
        std::memcpy(tb.classic_px.data() + static_cast<size_t>(y) * kClassicW,
                    classic.px.data() + static_cast<size_t>(y) * Framebuffer::W,
                    kClassicW);
    }

    tb.frame.ok = tmp.tile_pixels(tmp.theme_tile(true), tb.frame.px,
                                  tb.frame.w, tb.frame.h);
    tb.fill.ok = tmp.tile_pixels(tmp.theme_tile(false), tb.fill.px, tb.fill.w,
                                 tb.fill.h);
    if (!tb.fill.ok) {
        tb.fill = tb.frame;
    }
}

// Build/cached the STORY pages for one installed game.  The original front end
// scrolls the intro board to each CHECKPT page (p13) and follows p1b to the
// next page; we render those exact 320x200 board regions with their text.
bool ensure_story_pages(StoryViewer& sv, int game_index,
                        const std::vector<GameDef>& games) {
    if (game_index < 0 || game_index >= static_cast<int>(games.size())) {
        return false;
    }
    if (sv.built == game_index) {
        return !sv.pages.empty();
    }
    sv.built = game_index;
    sv.pages.clear();
    sv.palette_ready = false;
    const GameDef& g = games[static_cast<size_t>(game_index)];
    sv.palette_ready = load_palette(g.palette, sv.palette);
    std::unique_ptr<Engine> tmp_storage(new Engine());
    Engine& tmp = *tmp_storage;
    std::string err;
    if (!tmp.init(g, err)) {
        std::fprintf(stderr, "story %s: %s\n", g.id.c_str(), err.c_str());
        return false;
    }
    if (!tmp.load_board(g.intro_board, err)) {
        std::fprintf(stderr, "story %s: %s\n", g.id.c_str(), err.c_str());
        return false;
    }
    tmp.finish_dialogs();

    int page_no = 0;
    std::vector<int> seen;
    for (int guard = 0; guard < 16; ++guard) {
        const BoardObject* page = nullptr;
        for (const BoardObject& o : tmp.objects()) {
            if (o.kind == 12 && o.p13 == page_no) {
                page = &o;
                break;
            }
        }
        if (!page) {
            break;
        }
        Framebuffer fb;
        tmp.render_at(fb, page->x, page->y, false);
        sv.pages.push_back(std::move(fb.px));
        const int next = page->p1b;
        if (next <= 0 || next == 0xFFFF || next == page_no ||
            std::find(seen.begin(), seen.end(), next) != seen.end()) {
            break;
        }
        seen.push_back(page_no);
        page_no = next;
    }
    if (sv.pages.empty()) {
        // Mods without a p13=0 anchor: use the intro-board front-end panel
        // directly.  Retail Jill 1/2/3 and Onesimus all have the anchor above.
        Framebuffer fb;
        tmp.render_at(fb, 576, 12, false);
        sv.pages.push_back(std::move(fb.px));
    }
    return !sv.pages.empty();
}

void draw_story_page(Framebuffer& fb, const StoryViewer& sv, int page) {
    if (page >= 0 && page < static_cast<int>(sv.pages.size())) {
        fb.px = sv.pages[static_cast<size_t>(page)];
    } else {
        fb.fill_rect(0, 0, Framebuffer::W, Framebuffer::H, 0);
    }
}

// Centred menu title with a percent-scaled cell, shrunk to fit the frame.
void menu_title_pct(Framebuffer& fb, Engine& engine, int y, const char* s,
                    int pct) {
    if (!s || !*s) {
        return;
    }
    const int len = static_cast<int>(std::strlen(s));
    const int max_adv = std::max(1, (Framebuffer::W - 4) / len);
    const int fit = std::min(pct, max_adv * 100 / 6);
    const int adv = Engine::text_advance_pct(6, fit);
    engine.draw_text_pct(fb, (Framebuffer::W - adv * len) / 2, y, 7, s, fit);
}

void draw_classic_hiscores(Framebuffer& fb, Engine& engine,
                           const HiScores& hi) {
    const int x = 8;
    const int y = 32;
    const int w = 64;
    const int h = 84;
    fb.fill_rect(x, y, w, h, 4);
    fb.fill_rect(x, y, w, 1, 12);
    fb.fill_rect(x, y + h - 1, w, 1, 12);
    fb.fill_rect(x, y, 1, h, 12);
    fb.fill_rect(x + w - 1, y, 1, h, 12);
    engine.draw_text(fb, x + 4, y + 4, 12, "HI SCORES");
    if (hi.entries.empty()) {
        engine.draw_text(fb, x + 4, y + 18, 14, "NO SCORES");
        return;
    }
    for (size_t i = 0; i < hi.entries.size() && i < 10; ++i) {
        std::string name = hi.entries[i].name;
        if (name.size() > 5) {
            name.resize(5);
        }
        char score[16];
        std::snprintf(score, sizeof(score), "%lu",
                      static_cast<unsigned long>(hi.entries[i].score));
        const int row = y + 16 + static_cast<int>(i) * 6;
        engine.draw_text(fb, x + 3, row, 14, name.c_str());
        const int sw = static_cast<int>(std::strlen(score)) * 6;
        engine.draw_text(fb, x + w - 3 - sw, row, 7, score);
    }
}

void draw_classic_status(Framebuffer& fb, Engine& engine) {
    const int x = 8;
    const int y = 120;
    const int w = 64;
    const int h = 44;
    fb.fill_rect(x, y, w, h, 0);
    fb.fill_rect(x, y, w, 1, 12);
    fb.fill_rect(x, y + h - 1, w, 1, 12);
    fb.fill_rect(x, y, 1, h, 12);
    fb.fill_rect(x + w - 1, y, 1, h, 12);
    engine.draw_text(fb, x + 2, y + 4, 12, "HEALTH");
    const int hp = std::max(0, std::min(8, engine.health()));
    fb.fill_rect(x + 40, y + 4, 20, 7, 0);
    fb.fill_rect(x + 40, y + 4, 20, 1, 8);
    fb.fill_rect(x + 40, y + 10, 20, 1, 8);
    fb.fill_rect(x + 40, y + 4, 1, 7, 8);
    fb.fill_rect(x + 59, y + 4, 1, 7, 8);
    if (hp > 0) {
        fb.fill_rect(x + 41, y + 5, std::max(1, 18 * hp / 8), 5, 4);
    }
    engine.draw_text(fb, x + 1, y + 16, 7, "LEVEL");
    engine.draw_text(fb, x + 33, y + 16, 7, "SCORE");
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d", engine.level_id());
    engine.draw_text(fb, x + 2, y + 25, 7, buf);
    std::snprintf(buf, sizeof(buf), "%u",
                  static_cast<unsigned>(engine.score()));
    const int sw = static_cast<int>(std::strlen(buf)) * 6;
    engine.draw_text(fb, x + w - 3 - sw, y + 25, 7, buf);
}

void draw_classic_inventory_caption(Framebuffer& fb, Engine& engine) {
    const int x = 8;
    const int y = 166;
    fb.fill_rect(x, y, 64, 8, 0);
    engine.draw_text(fb, x + 2, y + 1, 7, "INVENTORY");
}

void draw_classic_menu(Framebuffer& fb, Engine& engine, const Menu& m,
                       const char* sub,
                       const std::vector<std::string>& items, int sel,
                       bool in_game,
                       const std::vector<uint8_t>& classic_px) {
    // In widescreen, fixed 320-px menu art is centred with black side bars.
    // Front-end menus render into a temporary 320-wide frame (so this is 0);
    // in-game overlays stay in the wide frame and need the shift.
    const int xoff = in_game ? ui_center_offset() : 0;
    if (!in_game) {
        // The classic viewport is the 240x160 intro-board section.  It is
        // drawn before the frame so the frame edges cover its border.
        if (classic_px.size() == static_cast<size_t>(240) * 160) {
            const int vx = 80 + xoff;
            constexpr int vy = 16;
            constexpr int vw = 232;
            constexpr int vh = 160;
            constexpr int sx0 = (240 - vw) / 2;
            constexpr int sy0 = (160 - vh) / 2;
            for (int y = 0; y < vh; ++y) {
                for (int x = 0; x < vw; ++x) {
                    fb.put(vx + x, vy + y,
                           classic_px[static_cast<size_t>(y + sy0) * 240 +
                                      sx0 + x]);
                }
            }
        }
        engine.draw_classic_backdrop(fb, engine.game().title, true);
        if (m.screen != MenuScreen::HighScores) {
            draw_classic_hiscores(fb, engine, m.hi_scores);
            draw_classic_status(fb, engine);
            draw_classic_inventory_caption(fb, engine);
        }
    }

    int maxlen = 0;
    for (const std::string& item : items) {
        maxlen = std::max(maxlen, static_cast<int>(item.size()));
    }
    // At most 10 rows per page; the page follows the selection.
    constexpr int kMenuPageSize = 10;
    const int page_count =
        std::max(1, (static_cast<int>(items.size()) + kMenuPageSize - 1) /
                        kMenuPageSize);
    int page = sel / kMenuPageSize;
    if (page >= page_count) {
        page = page_count - 1;
    }
    if (page < 0) {
        page = 0;
    }
    const int first_item = page * kMenuPageSize;
    const int last_item =
        std::min(first_item + kMenuPageSize, static_cast<int>(items.size()));
    const int shown_items = std::max(0, last_item - first_item);
    const int S = m.menu_scale;
    int T = std::max(50, std::min(300, S * m.menu_font_scale / 100));
    const int padx = 32 * S / 100;
    const int avail = 232;
    const int max_adv =
        std::max(1, (avail - padx) / std::max(1, maxlen + 2));
    T = std::max(50, T);
    if (T > 100) {
        T = std::min(T, std::max(100, max_adv * 100 / 6));
    }
    const int adv = Engine::text_advance_pct(6, T);
    int line_h = std::max(10 * S / 100, std::max(8, (8 * T + 99) / 100));
    int boxw = std::max(168 * S / 100, padx + (maxlen + 2) * adv);
    boxw = std::min(boxw, avail);
    boxw = ((boxw + 7) / 8) * 8;
    int boxh = 20 * S / 100 + shown_items * line_h + 8 * S / 100;
    boxh = std::min(boxh, 152);
    boxh = ((boxh + 7) / 8) * 8;

    int bx = std::max(76, std::min(80, 312 - boxw)) + xoff;
    int by = (Framebuffer::H - boxh) / 2;
    by = std::max(28, std::min(by, 176 - boxh));
    engine.draw_menu_window(fb, bx, by, boxw, boxh);

    const char* header =
        (m.screen == MenuScreen::Main) ? "PICK A CHOICE:" : sub;
    engine.draw_text_pct(fb, bx + 12 * S / 100, by + 10 * S / 100, 15,
                         header, T);
    if (page_count > 1) {
        char page_text[16];
        std::snprintf(page_text, sizeof(page_text), "%d/%d", page + 1,
                      page_count);
        const int pw = Engine::text_advance_pct(6, T) *
                       static_cast<int>(std::strlen(page_text));
        engine.draw_text_pct(fb, bx + boxw - pw - 8 * S / 100,
                             by + 10 * S / 100, 14, page_text, T);
    }

    int y = by + 20 * S / 100;
    for (int i = first_item; i < last_item; ++i) {
        char line[96];
        std::snprintf(line, sizeof(line), "%c %s",
                      i == sel ? '>' : ' ',
                      items[static_cast<size_t>(i)].c_str());
        uint8_t colour = 10;  // classic green
        if (i == sel) {
            colour = 15;
        } else if (items[static_cast<size_t>(i)].find("QUIT") !=
                       std::string::npos ||
                   items[static_cast<size_t>(i)].find("BACK") !=
                       std::string::npos) {
            colour = 12;
        }
        engine.draw_text_pct(fb, bx + 10 * S / 100, y, colour, line, T);
        y += line_h;
    }

    const char* hint = page_count > 1
                           ? "UP/DOWN MOVE (PAGES)   ENTER SELECT   ESC BACK"
                           : "UP/DOWN MOVE   ENTER SELECT   ESC BACK";
    if (m.rebind_action >= 0) {
        hint = "PRESS A KEY OR PAD BUTTON   ESC CANCEL";
    } else if (m.screen == MenuScreen::SoundTest) {
        hint = "LEFT/RIGHT CHANGE   ENTER PLAY   ESC BACK";
    } else if (m.screen == MenuScreen::LoadGame ||
               m.screen == MenuScreen::HighScores) {
        hint = "LEFT/RIGHT EPISODE   UP/DOWN MOVE   ESC BACK";
    } else if (m.screen == MenuScreen::Assets) {
        hint = "UP/DOWN MOVE   ENTER MOUNT   ESC BACK";
    }
    // The classic hint line lives in the plain black strip below the frame.
    menu_title_pct(fb, engine, Framebuffer::H - 7, hint, T);
}

void draw_menu(Framebuffer& fb, Engine& engine, Menu& m, bool started,
               const VideoSettings& video, const Bindings& bindings,
               ThemeBackdrop& backdrop, const std::vector<GameDef>& games,
               const MusicPlayer& audio, const ExternalAssets& assets) {
    const int current_game = game_index_for_id(games, engine.game().id);
    if (m.screen != MenuScreen::HighScores && current_game >= 0) {
        ensure_hiscores(m, games, current_game);
    }
    // The classic menu is an overlay: keep the live game screen behind an
    // in-game menu.  A front-end menu still uses its theme backdrop.
    const bool keep_game = started;
    if (!keep_game) {
        ensure_theme_backdrop(backdrop, engine.menu_theme(), games,
                              engine.external_visuals());
        if (backdrop.px.empty()) {
            fb.fill_rect(0, 0, Framebuffer::W, Framebuffer::H, 0);
        } else {
            // 50% checkerboard dim so the menu text stays readable on top of
            // the intro-board artwork.
            for (int y = 0; y < Framebuffer::H; ++y) {
                for (int x = 0; x < Framebuffer::W; ++x) {
                    size_t i = static_cast<size_t>(y) * Framebuffer::W + x;
                    if (((x + y) & 1) != 0) {
                        fb.px[i] = backdrop.px[i];
                    } else {
                        fb.px[i] = 0;
                    }
                }
            }
        }
    }
    const char* sub = "MAIN MENU";
    switch (m.screen) {
        case MenuScreen::Episodes: sub = "SELECT EPISODE"; break;
        case MenuScreen::CustomLevels: sub = "CUSTOM LEVELS"; break;
        case MenuScreen::DemoSelect: sub = "SELECT EPISODE"; break;
        case MenuScreen::DemoChoice: sub = "SELECT DEMO"; break;
        case MenuScreen::StorySelect: sub = "SELECT STORY"; break;
        case MenuScreen::Story: sub = "STORY"; break;
        case MenuScreen::Options: sub = "OPTIONS"; break;
        case MenuScreen::Hud: sub = "HUD"; break;
        case MenuScreen::Video: sub = "VIDEO"; break;
        case MenuScreen::Audio: sub = "SOUND"; break;
        case MenuScreen::Menus: sub = "MENUS"; break;
        case MenuScreen::Controls: sub = "CONTROLS"; break;
        case MenuScreen::Cheats: sub = "CHEATS"; break;
        case MenuScreen::Enhancements: sub = "GAMEPLAY"; break;
        case MenuScreen::SaveGame: sub = "SAVE GAME"; break;
        case MenuScreen::LoadGame: sub = "RESTORE GAME"; break;
        case MenuScreen::HighScores: sub = "HI SCORES"; break;
        case MenuScreen::SoundTest: sub = "SOUND TEST"; break;
        case MenuScreen::MusicPlayer: sub = "MUSIC PLAYER"; break;
        case MenuScreen::NoisemakerSelect: sub = "NOISEMAKER"; break;
        case MenuScreen::Assets: sub = "EXTERNAL ASSETS"; break;
        case MenuScreen::EditorSelect: sub = "SELECT EPISODE"; break;
        case MenuScreen::EditorBoards: sub = "JILL MAKER"; break;
        default: break;
    }

    std::vector<std::string> items =
        menu_items(m, started, video, engine, bindings, games, audio, assets);
    int sel = menu_sel(m);
    if (sel < 0 || sel >= static_cast<int>(items.size())) {
        sel = 0;
    }
    draw_classic_menu(fb, engine, m, sub, items, sel, started,
                      backdrop.classic_px);
}

// Front-end menus are authored for the original 320-px frame.  In widescreen
// render them into a temporary 320-wide frame and centre-blit with black side
// bars, so the menu layout does not stretch or lose its fixed positions.
void draw_menu_centered(Framebuffer& out, Engine& engine, Menu& m, bool started,
                        const VideoSettings& video, const Bindings& bindings,
                        ThemeBackdrop& backdrop, const std::vector<GameDef>& games,
                        const MusicPlayer& audio, const ExternalAssets& assets) {
    if (Framebuffer::W <= 320 || started) {
        draw_menu(out, engine, m, started, video, bindings, backdrop, games,
                  audio, assets);
        return;
    }
    const int wide = Framebuffer::W;
    Framebuffer::set_width(320);
    Framebuffer ui;
    draw_menu(ui, engine, m, started, video, bindings, backdrop, games, audio,
              assets);
    Framebuffer::set_width(wide);
    const int off = (wide - 320) / 2;
    out.fill_rect(0, 0, wide, Framebuffer::H, 0);
    for (int y = 0; y < Framebuffer::H; ++y) {
        std::memcpy(out.px.data() + static_cast<size_t>(y) * wide + off,
                    ui.px.data() + static_cast<size_t>(y) * 320, 320);
    }
}

// Jill Select: find the chosen game's player colour table.  Look 0 keeps the
// running episode; 1..N indexes the installed game list.
std::string player_look_name(const std::vector<GameDef>& games, int look) {
    if (look < 0) {
        return "EXTERNAL PACK";
    }
    if (look == 0 || look > static_cast<int>(games.size())) {
        return "GAME DEFAULT";
    }
    return upper_ascii(games[static_cast<size_t>(look - 1)].title.c_str());
}

std::string player_suit_name(int suit) {
    static const char* const kNames[9] = {
        "DEFAULT", "GREEN", "RED", "BLUE", "YELLOW",
        "ORANGE", "CYAN", "PURPLE", "SILVER"};
    if (suit < 0 || suit > 8) {
        return kNames[0];
    }
    return kNames[suit];
}

std::string path_join(const std::string& dir, const std::string& name) {
    if (dir.empty()) {
        return name;
    }
    const char last = dir.back();
    return dir + ((last == '/' || last == '\\') ? "" : "/") + name;
}

void apply_player_look(Engine& engine, const std::vector<GameDef>& games,
                       int look, int suit) {
    std::string path;
    if (look >= 1 && look <= static_cast<int>(games.size())) {
        const GameDef& g = games[static_cast<size_t>(look - 1)];
        path = path_join(g.data_dir, g.shape_file);
    }
    if (!engine.set_player_look(look, path)) {
        engine.set_player_look(0, std::string());
    }
    engine.set_player_suit(suit);
}

// --- ending cards ---------------------------------------------------------
// Ending boards (50.jn1 / 20.jn2 / 14.jn3) keep their text in ordinary
// TEXT6/TEXT8 objects, grouped around CHECKPT objects whose p13 is 200+.  The
// original scrolls the viewport through those groups; the port presents them
// as full-screen cards and then returns to the front end.
struct EndingCard {
    int x = 0;
    int y = 0;
};

struct EndingViewer {
    bool active = false;
    std::vector<EndingCard> cards;
    int index = 0;
    uint32_t started = 0;
};

struct ScoreEntryPrompt {
    bool active = false;
    bool to_menu = true;
    std::string game_id;
    std::string name;
    uint32_t score = 0;
};

bool begin_hiscore_entry(ScoreEntryPrompt& p, HiScores& hi,
                         const std::string& game_id, uint32_t score,
                         bool to_menu) {
    if (!hiscore_qualifies(hi, game_id, score)) {
        return false;
    }
    p.active = true;
    p.to_menu = to_menu;
    p.game_id = game_id;
    p.name.clear();
    p.score = score;
    return true;
}

void commit_hiscore_entry(ScoreEntryPrompt& p, HiScores& hi) {
    if (!p.active) {
        return;
    }
    add_hiscore(hi, p.game_id, p.score, p.name);
    p.active = false;
}

void draw_hiscore_entry(Framebuffer& fb, Engine& engine,
                        const ScoreEntryPrompt& p, const TextKeyboard* kb) {
    if (!p.active) {
        return;
    }
    const int xoff = ui_center_offset();
    if (kb && kb->active()) {
        const int x = 6 + xoff;
        const int y = 10;
        const int w = 308;
        const int h = 172;
        fb.fill_rect(x, y, w, h, 8);
        fb.fill_rect(x + 1, y + 1, w - 2, h - 2, 0);
        engine.draw_text(fb, x + 10, y + 8, 15, "NEW HIGH SCORE");
        char line[96];
        std::snprintf(line, sizeof(line), "SCORE: %lu",
                      static_cast<unsigned long>(p.score));
        engine.draw_text(fb, x + 10, y + 20, 14, line);
        const size_t cur = std::min(kb->cursor(), p.name.size());
        const std::string shown =
            p.name.substr(0, cur) + "_" + p.name.substr(cur);
        engine.draw_text(fb, x + 10, y + 32, 7, "NAME:");
        engine.draw_text(fb, x + 58, y + 32, 15, shown.c_str());
        kb->draw(fb, engine, x + (w - TextKeyboard::kWidth) / 2, y + 46);
        engine.draw_text(fb, x + 10, y + h - 10, 11,
                         "DPAD MOVE  A TYPE  Y DEL  LB/RB CURSOR  START OK");
        return;
    }
    const int x = 46 + xoff;
    const int y = 66;
    const int w = 228;
    const int h = 68;
    fb.fill_rect(x, y, w, h, 8);
    fb.fill_rect(x + 1, y + 1, w - 2, h - 2, 0);
    engine.draw_text(fb, x + 10, y + 8, 15, "NEW HIGH SCORE");
    char line[96];
    std::snprintf(line, sizeof(line), "SCORE: %lu",
                  static_cast<unsigned long>(p.score));
    engine.draw_text(fb, x + 10, y + 22, 14, line);
    std::string shown = p.name.empty() ? std::string("_") : (p.name + "_");
    engine.draw_text(fb, x + 10, y + 36, 7, "NAME:");
    engine.draw_text(fb, x + 58, y + 36, 15, shown.c_str());
    engine.draw_text(fb, x + 10, y + 52, 11, "ENTER ACCEPT   ESC = JILL");
}

int clamp_int(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

int ending_text_width(const BoardObject& o) {
    const int cw = o.kind == 21 ? 8 : 6;
    return static_cast<int>(o.text.size()) * cw;
}

int ending_text_height(const BoardObject& o) {
    return o.kind == 21 ? 8 : 7;
}

EndingCard ending_camera(int minx, int miny, int maxx, int maxy) {
    EndingCard c;
    c.x = clamp_int((minx + maxx) / 2 - Framebuffer::W / 2, 0,
                    Board::kCols * 16 - Framebuffer::W);
    c.y = clamp_int((miny + maxy) / 2 - Framebuffer::H / 2, 0,
                    Board::kRows * 16 - Framebuffer::H);
    return c;
}

std::vector<EndingCard> build_ending_cards(const Engine& engine) {
    std::vector<const BoardObject*> texts;
    std::vector<const BoardObject*> anchors;
    for (const BoardObject& o : engine.objects()) {
        if ((o.kind == 20 || o.kind == 21) && !o.text.empty()) {
            texts.push_back(&o);
        } else if (o.kind == 12 && o.p13 >= 200) {
            anchors.push_back(&o);
        }
    }
    std::sort(anchors.begin(), anchors.end(),
              [](const BoardObject* a, const BoardObject* b) {
                  return a->p13 < b->p13;
              });
    std::vector<bool> used(texts.size(), false);
    std::vector<EndingCard> cards;
    // Use the checkpoint anchors as screen positions, assigning the text
    // groups that sit in each anchor's 320x200 window.
    for (const BoardObject* a : anchors) {
        int minx = 0x7FFF, miny = 0x7FFF, maxx = -0x7FFF, maxy = -0x7FFF;
        bool any = false;
        for (size_t i = 0; i < texts.size(); ++i) {
            if (used[i]) {
                continue;
            }
            const BoardObject& o = *texts[i];
            const int tw = ending_text_width(o);
            const int th = ending_text_height(o);
            if (o.x + tw < a->x - 64 || o.x > a->x + 320 ||
                o.y + th < a->y - 64 || o.y > a->y + 220) {
                continue;
            }
            used[i] = true;
            any = true;
            minx = std::min(minx, o.x);
            miny = std::min(miny, o.y);
            maxx = std::max(maxx, o.x + tw);
            maxy = std::max(maxy, o.y + th);
        }
        if (!any) {
            continue;
        }
        EndingCard c;
        c.x = clamp_int(a->x, 0, Board::kCols * 16 - Framebuffer::W);
        c.y = clamp_int(a->y, 0, Board::kRows * 16 - Framebuffer::H);
        if (minx < c.x) {
            c.x = clamp_int(minx, 0, Board::kCols * 16 - Framebuffer::W);
        } else if (maxx > c.x + Framebuffer::W) {
            c.x = clamp_int(maxx - Framebuffer::W, 0,
                            Board::kCols * 16 - Framebuffer::W);
        }
        if (miny < c.y) {
            c.y = clamp_int(miny, 0, Board::kRows * 16 - Framebuffer::H);
        } else if (maxy > c.y + Framebuffer::H) {
            c.y = clamp_int(maxy - Framebuffer::H, 0,
                            Board::kRows * 16 - Framebuffer::H);
        }
        cards.push_back(c);
    }
    // Mods/endings without p13>=200 anchors: cluster the text objects by
    // proximity and centre each cluster instead.
    if (cards.empty()) {
        for (size_t i = 0; i < texts.size(); ++i) {
            if (used[i]) {
                continue;
            }
            used[i] = true;
            const BoardObject& first = *texts[i];
            int minx = first.x;
            int miny = first.y;
            int maxx = first.x + ending_text_width(first);
            int maxy = first.y + ending_text_height(first);
            bool changed = true;
            while (changed) {
                changed = false;
                for (size_t j = 0; j < texts.size(); ++j) {
                    if (used[j]) {
                        continue;
                    }
                    const BoardObject& o = *texts[j];
                    const int tw = ending_text_width(o);
                    const int th = ending_text_height(o);
                    if (o.x + tw < minx - 48 || o.x > maxx + 48 ||
                        o.y + th < miny - 24 || o.y > maxy + 24) {
                        continue;
                    }
                    used[j] = true;
                    changed = true;
                    minx = std::min(minx, o.x);
                    miny = std::min(miny, o.y);
                    maxx = std::max(maxx, o.x + tw);
                    maxy = std::max(maxy, o.y + th);
                }
            }
            cards.push_back(ending_camera(minx, miny, maxx, maxy));
        }
    }
    return cards;
}

bool start_ending_viewer(Engine& engine, EndingViewer& viewer) {
    viewer.cards = build_ending_cards(engine);
    viewer.index = 0;
    viewer.started = SDL_GetTicks();
    viewer.active = !viewer.cards.empty();
    if (viewer.active) {
        engine.finish_dialogs();  // show every line of the card at once
    }
    return viewer.active;
}

// Returns true when the last card has been passed.
bool advance_ending_viewer(EndingViewer& viewer) {
    if (!viewer.active) {
        return true;
    }
    ++viewer.index;
    viewer.started = SDL_GetTicks();
    if (viewer.index >= static_cast<int>(viewer.cards.size())) {
        viewer.active = false;
        viewer.index = 0;
        return true;
    }
    return false;
}

void draw_ending_viewer(Framebuffer& fb, Engine& engine,
                        const EndingViewer& viewer) {
    if (!viewer.active || viewer.index < 0 ||
        viewer.index >= static_cast<int>(viewer.cards.size())) {
        return;
    }
    const EndingCard& c = viewer.cards[static_cast<size_t>(viewer.index)];
    engine.render_at_fullscreen(fb, c.x, c.y);
    fb.fill_rect(0, 188, Framebuffer::W, 12, 0);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%d/%d  ENTER NEXT  ESC SKIP",
                  viewer.index + 1, static_cast<int>(viewer.cards.size()));
    engine.draw_text(fb, 4, 190, 7, buf);
}

// Start a fresh game on a game's first board, keeping the current
// display/engine options.
bool start_game(Engine& engine, const std::vector<GameDef>& games, int index,
                int hud_frame, int menu_frame,
                const std::string& board = std::string(), int level = -1,
                const std::string& macro = std::string()) {
    if (index < 0 || index >= static_cast<int>(games.size())) {
        return false;
    }
    const GameDef& g = games[static_cast<size_t>(index)];
    const bool hud = engine.hud_classic();
    const bool hud_portrait = engine.hud_portrait();
    const int hud_bg = engine.hud_bg();
    const int hud_text = engine.hud_text();
    const int hud_health = engine.hud_health();
    const int fly = engine.debug_fly();
    const bool inv = engine.invincible();
    const int super_jump = engine.super_jump();
    const int menu_theme = engine.menu_theme();
    const bool crouch_fire = engine.fire_while_crouched();
    const int knives = engine.max_knives();
    const bool retain = engine.retain_items();
    const bool fast_dialogs = engine.fast_dialogs();
    const bool air_jump = engine.air_jump_buffer();
    const bool minimap = engine.minimap();
    const bool animated_water = engine.animated_water();
    const bool center_fish = engine.center_fish_shot();
    const int player_look = engine.player_look();
    const int player_suit = engine.player_suit();
    const std::string hud_panel = engine.hud_panel();
    const std::string hud_layout = engine.hud_layout();
    const std::string font_name = engine.font_name();
    const int menu_border_ext = engine.menu_border_ext();
    const bool turtle = engine.turtle();
    const int playfield_zoom = engine.playfield_zoom();
    const int ant_sharpness = engine.ant_sharpness();
    const bool hud_hidden = engine.hud_hidden();
    const int respawn_mode = engine.respawn_mode();
    const bool phoenix_water = engine.phoenix_water_death();
    const bool throw_vines = engine.throw_from_vines();
    const bool hud_flash = engine.hud_damage_flash();
    const bool jill_flash = engine.jill_damage_flash();
    std::string err;
    if (engine.game().id != g.id) {
        std::unique_ptr<Engine> fresh_storage(new Engine());
        Engine& fresh = *fresh_storage;
        if (!fresh.init(g, err)) {
            std::fprintf(stderr, "%s: %s\n", g.id.c_str(), err.c_str());
            return false;
        }
        fresh.adopt_external_state(engine);
        engine = std::move(fresh);
    }
    engine.set_hud_panel(hud_panel);
    engine.set_hud_layout(hud_layout);
    engine.set_font_name(font_name);
    engine.set_menu_border_ext(menu_border_ext);
    engine.set_turtle(turtle);
    engine.set_playfield_zoom(playfield_zoom);
    engine.set_ant_sharpness(ant_sharpness);
    engine.set_fast_dialogs(fast_dialogs);
    engine.set_hud_classic(hud);  // camera centre depends on the HUD style
    engine.set_hud_hidden(hud_hidden);
    engine.reset_gems();          // a new game starts with no gems
    const std::string& start_board = board.empty() ? g.first_board : board;
    if (!engine.load_board(start_board, err, level)) {
        std::fprintf(stderr, "load %s: %s\n", start_board.c_str(),
                     err.c_str());
        return false;
    }
    // Start playback before the entry spawn: the spawn centres the camera and
    // builds the object list, and during a macro those must use the original
    // 232x160 simulation view rather than the HUD style's larger view.
    if (!macro.empty() && !engine.start_macro(macro)) {
        std::fprintf(stderr, "demo macro %s could not be started\n",
                     macro.c_str());
        return false;
    }
    if (level >= 0) {
        engine.spawn_at_checkpoint(level);
    }
    engine.set_hud_classic(hud);
    engine.set_hud_portrait(hud_portrait);
    engine.set_hud_bg(hud_bg);
    engine.set_hud_text(hud_text);
    engine.set_hud_health(hud_health);
    engine.set_debug_fly(fly);
    engine.set_invincible(inv);
    engine.set_super_jump(super_jump);
    engine.set_menu_theme(menu_theme);
    engine.set_fire_while_crouched(crouch_fire);
    engine.set_max_knives(knives);
    engine.set_retain_items(retain);
    engine.set_fast_dialogs(fast_dialogs);
    engine.set_air_jump_buffer(air_jump);
    engine.set_minimap(minimap);
    engine.set_animated_water(animated_water);
    engine.set_respawn_mode(respawn_mode);
    engine.set_phoenix_water_death(phoenix_water);
    engine.set_throw_from_vines(throw_vines);
    engine.set_center_fish_shot(center_fish);
    engine.set_hud_damage_flash(hud_flash);
    engine.set_jill_damage_flash(jill_flash);
    apply_player_look(engine, games, player_look, player_suit);
    apply_hud_frame(engine, games, hud_frame);
    apply_theme_frame(engine, games, menu_theme);
    apply_menu_frame(engine, games, menu_frame, menu_theme);
    return true;
}

// Load a demo board and begin its recorded input macro.  The macro drives the
// engine exactly like the ending scripts, so the normal input poller is
// bypassed until playback ends or the player backs out.
bool start_demo(Engine& engine, const std::vector<GameDef>& games,
                int game_index, int demo_index, int hud_frame, int menu_frame) {
    if (game_index < 0 || game_index >= static_cast<int>(games.size())) {
        return false;
    }
    const DemoDef* demo = demo_at(games[static_cast<size_t>(game_index)],
                                  demo_index);
    if (!demo) {
        return false;
    }
    return start_game(engine, games, game_index, hud_frame, menu_frame,
                      demo->board, demo->level, demo->macro);
}

int run_sdl(const Options& opt, Engine& engine,
            const std::vector<GameDef>& games) {
    g_touch_enabled = opt.touch;
    jill_paths::trace("startup: run_sdl enter");
    // Let SDL drive Xbox pads through XInput and legacy pads through the
    // DirectInput path (both hints default to on; set them explicitly).
#ifdef SDL_HINT_XINPUT_ENABLED
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "1");
#endif
#if defined(SDL_HINT_DIRECTINPUT_ENABLED) && SDL_VERSION_ATLEAST(2, 0, 18)
    SDL_SetHint(SDL_HINT_DIRECTINPUT_ENABLED, "1");
#endif
    // PS4 display backend: OpenGL ES (Piglet) on hardware, SDL software under
    // shadPS4 (which mounts /hostapp and where Piglet init hangs).  An explicit
    // `renderer = gl|sdl` in jill.ini or --renderer overrides the choice.
#if defined(JILL_VITA)
    // The Vita screen is libvita2d; SDL is only used for events, the pad and
    // audio, so SDL video must stay uninitialised (vita2d owns GXM/display).
    const bool want_sdl_video = false;
#elif defined(JILL_PSP)
    // SDL video is not used at all: port/psp/screen_psp.cpp owns the display.
    const bool want_sdl_video = false;
#elif defined(JILL_PS4)
    std::string backend = opt.renderer.empty() ? "auto" : opt.renderer;
    const bool emulator = jill_paths::exists("/hostapp");
    jill_paths::trace("display: /hostapp %s", emulator ? "present" : "missing");
    const bool want_sdl_video = backend == "sdl";
#else
    const bool want_sdl_video = true;
#endif
    // PS4: the display comes from Piglet/EGL on hardware, so only the event and
    // audio subsystems are initialised through SDL there.  Input uses libScePad
    // directly (see ps4_pad.h): SDL's PS4 joystick driver never exposes a game
    // controller mapping, so no menu ever saw a button press.
#ifdef JILL_PS4
    const Uint32 sdl_subsystems = (want_sdl_video ? SDL_INIT_VIDEO : 0) |
                                  SDL_INIT_EVENTS;
#elif defined(JILL_PSP)
    // Initialise the controller subsystem so injected SDL_CONTROLLERBUTTON*
    // events are unconditionally routed, but do not open SDL's PSP joystick
    // below: it has no game-controller mapping and its raw button order would
    // feed a second, wrong copy of every button into play.
    const Uint32 sdl_subsystems = (want_sdl_video ? SDL_INIT_VIDEO : 0) |
                                  SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER |
                                  SDL_INIT_JOYSTICK;
#elif defined(JILL_VITA)
    const Uint32 sdl_subsystems =
        (want_sdl_video ? SDL_INIT_VIDEO : 0) | SDL_INIT_TIMER |
        SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK;
#else
    const Uint32 sdl_subsystems = (want_sdl_video ? SDL_INIT_VIDEO : 0) |
                                  SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER |
                                  SDL_INIT_JOYSTICK;
#endif
#if defined(JILL_XBOX)
    // SDL's Xbox video driver reads the current video mode during
    // SDL_VideoInit; until XVideoSetMode() has been called that mode is 0x0,
    // so video init fails.  The NXDK SDL sample sets the mode up front too.
    // VIDEO > RESOLUTION selects 480p/720p here (Xbox output modes).
    {
        const int mode_index =
            (opt.resolution >= 0 && opt.resolution < kResolutionCount)
                ? opt.resolution
                : 0;
        int want_w = mode_index ? kResolutions[mode_index].w : 640;
        int want_h = mode_index ? kResolutions[mode_index].h : 480;
        if (want_w <= 0 || want_h <= 0) {
            want_w = 640;
            want_h = 480;
        }
        if (!XVideoSetMode(want_w, want_h, 32, REFRESH_DEFAULT)) {
            jill_paths::trace(
                "startup: XVideoSetMode %dx%dx32 unavailable, using 640x480",
                want_w, want_h);
            XVideoSetMode(640, 480, 32, REFRESH_DEFAULT);
        }
        const VIDEO_MODE vm = XVideoGetMode();
        jill_paths::trace("startup: xbox video mode %dx%d %dbpp refresh %d",
                          vm.width, vm.height, vm.bpp, vm.refresh);
    }
#endif
    jill_paths::trace("startup: SDL_Init subsystems=0x%x", sdl_subsystems);
#if defined(JILL_XBOX)
    // One subsystem at a time: a single SDL_Init() gives no clue which driver
    // failed when there is no debugger attached to the console.
    {
        const Uint32 order[] = {SDL_INIT_VIDEO, SDL_INIT_JOYSTICK,
                                SDL_INIT_GAMECONTROLLER, SDL_INIT_EVENTS};
        for (Uint32 subsystem : order) {
            if ((sdl_subsystems & subsystem) == 0) {
                continue;
            }
            jill_paths::trace("startup: SDL init 0x%x", subsystem);
            if (SDL_InitSubSystem(subsystem) != 0) {
                jill_paths::trace("startup: SDL init 0x%x failed: %s",
                                  subsystem, SDL_GetError());
                return 1;
            }
            jill_paths::trace("startup: SDL init 0x%x ok", subsystem);
        }
    }
#else
    if (SDL_Init(sdl_subsystems) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
#endif
    jill_paths::trace("startup: SDL ready");
    std::atexit(SDL_Quit);

#ifdef JILL_PS4
    if (!ps4_pad_init()) {
        jill_paths::trace("pad: no controller at startup");
    }
#endif
#ifdef JILL_PSP
    if (!psp_pad_init()) {
        jill_paths::trace("pad: sceCtrl init failed");
    }
#endif

    VideoSettings video;
    video.mode = opt.fullscreen ? 1 : opt.window_mode;
#if defined(JILL_VITA) || defined(JILL_PSP)
    // Both handheld panels are always borderless fullscreen.
    video.mode = 2;
#endif
    video.scale = opt.scale;
    video.resolution = opt.resolution;
    video.high_fps = opt.high_fps;
    video.splash = opt.splash;
    video.interp_pct = std::max(0, std::min(100, opt.interp_pct));
    video.interp_mode = std::max(0, std::min(2, opt.interp_mode));
    video.interpolate = video.interp_pct > 0;
    video.fps_counter = opt.fps_counter;
    video.input_lag = opt.input_lag;
    video.perf_overlay = opt.perf_overlay;
    video.filter = opt.filter;
    video.blur = std::max(0, std::min(100, opt.blur));
    video.color_mode = std::max(0, std::min(2, opt.color_mode));
    video.playfield_zoom = std::max(75, std::min(100, opt.playfield_zoom));
    video.ant_sharpness = std::max(0, std::min(100, opt.ant_sharpness));
    engine.set_playfield_zoom(video.playfield_zoom);
    engine.set_ant_sharpness(video.ant_sharpness);
    video.scaler = opt.scaler;
    video.pixel_aspect = opt.pixel_aspect ? 1 : 0;
    video.widescreen = opt.widescreen;
    video.stereo = kStereoEnabled && opt.stereo == 1 ? 1 : 0;
    video.stereo_depth = opt.stereo_depth;
    video.stereo_convergence = opt.stereo_convergence;

    std::unique_ptr<Screen> screen;
    std::string screen_err;
    const int screen_w = window_width(video);
    const int screen_h = window_height(video);
#ifdef JILL_PS4
    // Preference order per requested backend.  `videoout` avoids the SDL PS4
    // driver's flip stall (30 Hz); `auto` prefers it and falls back to SDL.
    std::vector<std::string> order;
    if (backend == "gl") {
        order = {"gl", "videoout", "sdl"};
    } else if (backend == "sdl") {
        order = {"sdl"};
    } else if (backend == "videoout") {
        order = {"videoout", "sdl"};
    } else {
        order = {"videoout", "gl", "sdl"};
    }
    std::string chosen;
    for (const std::string& name : order) {
        if (name == "gl") {
            screen = create_screen_gl();
        } else if (name == "videoout") {
            screen = create_screen_videoout();
        } else {
            screen = create_screen_sdl();
        }
        screen_err.clear();
        if (screen && screen->init(screen_w, screen_h, video.mode, screen_err)) {
            chosen = name;
            break;
        }
        jill_paths::trace("display: %s init failed: %s", name.c_str(),
                          screen_err.c_str());
        screen.reset();
    }
    if (!screen) {
        std::fprintf(stderr, "%s\n",
                     screen_err.empty() ? "no display backend"
                                        : screen_err.c_str());
        return 1;
    }
    backend = chosen;
    jill_paths::trace("display: backend=%s active (requested=%s)",
                      backend.c_str(), opt.renderer.c_str());
#else
#ifdef JILL_VITA
    screen = create_screen_vita2d();
#elif defined(JILL_PSP)
    screen = create_screen_psp();
#else
    screen = create_screen_sdl();
#endif
    if (!screen || !screen->init(screen_w, screen_h, video.mode, screen_err)) {
        std::fprintf(stderr, "%s\n",
                     screen_err.empty() ? "no display backend"
                                        : screen_err.c_str());
        return 1;
    }
#endif
    jill_paths::trace("display: ready");

    uint8_t palette[768];
    if (!load_palette(opt.palette.empty() ? engine.game().palette : opt.palette,
                      palette)) {
        return 1;
    }
    // Ant Mode is temporarily disabled, so the DAC LUT it needs is not built.
    std::vector<uint32_t> argb(static_cast<size_t>(Framebuffer::W) * Framebuffer::H);

    // External pack root (`<base>/external` by default).  Missing folders are
    // created so pack authors have somewhere to drop files.
    ExternalAssets ext_assets;
    {
        std::string ext_err;
        if (!ext_assets.scan(opt.external_dir, ext_err)) {
            std::fprintf(stderr, "%s\n", ext_err.c_str());
        }
    }

    Framebuffer fb;
    Framebuffer stereo_left;
    Framebuffer stereo_right;
    ThemeBackdrop theme_backdrop;
    StoryViewer story;
    SplashImage splash_image;
    LevelSelect select;
    EndingViewer ending;
    ScoreEntryPrompt score_entry;
    // Controller keyboard for PS4/Xbox hi-score names (native text input is
    // used on desktop/Android and Vita's IME).
    TextKeyboard score_keyboard;
    // Controller grid for the QWERTY Noisemaker page (all targets: a pad has
    // no keys, and it replaces the page's keyboard art with a usable grid).
    TextKeyboard noisemaker_keyboard;
    LevelEditor editor;
    std::unique_ptr<Engine> noisemaker_engine;
    int noisemaker_cam_x = 0;
    int noisemaker_cam_y = 0;
    Menu menu;
    menu.hud_frame = opt.hud_frame;
    menu.hud_panel = opt.hud_panel;
    menu.hud_layout = opt.hud_layout;
    menu.menu_frame = opt.menu_frame;
    menu.menu_font = opt.menu_font;
    engine.set_hud_panel(menu.hud_panel);
    engine.set_hud_layout(menu.hud_layout);
    engine.set_font_name(menu.menu_font);
    engine.set_turtle(opt.turtle);
    engine.set_hud_hidden(opt.hud_hidden);
    engine.set_hud_damage_flash(opt.hud_damage_flash);
    engine.set_jill_damage_flash(opt.jill_damage_flash);
    menu.music_on = opt.music;
    menu.music_volume = std::max(0, std::min(100, opt.music_volume));
    menu.sfx_on = opt.sfx;
    menu.sfx_volume = std::max(0, std::min(100, opt.sfx_volume));
    menu.pc_speaker = opt.pc_speaker;
    MusicPlayer music_player;
    music_player.set_enabled(menu.music_on);
    music_player.set_volume(menu.music_volume / 100.0f);
    music_player.set_sfx_volume(menu.sfx_on ? menu.sfx_volume / 100.0f : 0.0f);
    music_player.set_pc_speaker(menu.pc_speaker);
    music_player.set_music_mode(opt.music_mode);
    {
        std::string audio_err;
        jill_paths::trace("startup: opening audio");
        if (!music_player.open(audio_err)) {
            std::fprintf(stderr, "%s\n", audio_err.c_str());
        }
        jill_paths::trace("startup: audio ready");
    }
    if (opt.midi_device >= 0) {
        std::string midi_err;
        if (!music_player.set_midi_device(opt.midi_device, midi_err)) {
            std::fprintf(stderr, "midi: %s\n", midi_err.c_str());
        }
    }
    if (!engine.game().pages_file.empty()) {
        std::string sfx_err;
        if (!music_player.load_sfx(
                track_path(engine.game(), engine.game().pages_file),
                sfx_err)) {
            std::fprintf(stderr, "%s\n", sfx_err.c_str());
        }
    }
    std::string music_game = engine.game().id;
    // External pack audio: a `music/<name>.<ext>` file replaces the matching
    // CMF track, and `sfx/<slot>.<ext>` replaces an individual effect.
    auto decode_pack_audio = [&](const std::string& rel,
                                 std::shared_ptr<const DecodedAudio>& out) {
        std::vector<uint8_t> data;
        if (!ext_assets.read(rel, data)) {
            return false;
        }
        const size_t dot = rel.find_last_of('.');
        const std::string ext =
            dot == std::string::npos ? std::string() : rel.substr(dot + 1);
        auto audio = std::make_shared<DecodedAudio>();
        std::string derr;
        if (!decode_audio_memory(data.data(), data.size(), ext, *audio, derr)) {
            std::fprintf(stderr, "external: %s: %s\n", rel.c_str(), derr.c_str());
            return false;
        }
        out = std::move(audio);
        return true;
    };
    auto play_music = [&](const std::string& name) {
        if (name.empty()) {
            music_player.stop();
            menu.music_track.clear();
            return;
        }
#ifdef JILL_PS4
        // Trace writes to jill.log and flushes, so track changes survive a
        // hang or the stdout/g_log double-redirect.
        jill_paths::trace("music: %s", name.c_str());
#else
        std::printf("music: %s\n", name.c_str());
#endif
        {
            std::string rel;
            std::shared_ptr<const DecodedAudio> audio;
            if (ext_assets.mounted() && ext_assets.find_music(name, rel) &&
                decode_pack_audio(rel, audio)) {
                music_player.play_pcm(audio);
                menu.music_track = name;
                return;
            }
        }
        std::string merr;
        auto song = load_track(engine.game(), name, merr);
        if (song) {
            music_player.play(song);
            menu.music_track = name;
        } else {
            menu.music_track.clear();
            jill_paths::trace("music: FAILED %s (%s)", name.c_str(), merr.c_str());
            std::fprintf(stderr, "%s\n", merr.c_str());
        }
    };
    if (!engine.game().title_music.empty()) {
        play_music(engine.game().title_music);
    }
    if (!opt.board.empty()) {
        menu.screen = MenuScreen::Closed;  // explicit --board run: skip the menu
    }
    bool game_started = !opt.board.empty();
    bool demo_active = false;  // playing a recorded attract demo
    // Held-direction repeat for menus on pads and the Android on-screen pad.
    // SDL only sends one BUTTONDOWN per press, so repeat is generated here.
    // PSP repeats from the polled sceCtrl state instead.
#ifndef JILL_PSP
    Uint32 menu_nav_held_at = 0;
    Uint32 menu_nav_last_at = 0;
    int menu_nav_held = 0;
#endif
    auto finish_demo = [&]() {
        demo_active = false;
        engine.stop_macro();
        menu.screen = MenuScreen::Main;
        menu.main_sel = 1;  // DEMO row
        game_started = false;
        play_music(engine.game().title_music);
    };
    auto finish_ending = [&]() {
        ending.active = false;
        ending.index = 0;
        if (game_started &&
            begin_hiscore_entry(score_entry, menu.hi_scores,
                                engine.game().id,
                                static_cast<uint32_t>(engine.score()), true)) {
            menu.screen = MenuScreen::Closed;
            return;
        }
        menu.screen = MenuScreen::Main;
        menu.main_sel = 0;
        game_started = false;
        play_music(engine.game().title_music);
    };
    // Returning to the front end from a level used to leave that level's song
    // playing under the map/menu backdrop (Jill 1: 1.jn1 -> map screen).  The
    // front end always uses the game's title track.
    auto front_end_music = [&]() {
        play_music(engine.game().title_music);
    };
    bool running = true;
    int page_axis_y = 0;  // text-page stick edge latch
#ifdef JILL_ANDROID
    touch::State touch_prev;
    // Set when a window/focus change may have swallowed SDL_FINGERUP events;
    // the next touch block drops the tracked fingers and emits the releases.
    bool touch_release_pending = false;
    // TOUCH CONTROLS calibration mode: normal pad input is suppressed and the
    // fingers drag the overlay buttons; the layout is written to jill.ini.
    bool touch_layout_open = false;
    auto save_touch_layout = [&]() {
        IniFile ini;
        std::string ini_err;
        if (ini.load(jill_paths::resolve("jill.ini"), ini_err)) {
            touch::save_ini(ini);
            ini.save(jill_paths::resolve("jill.ini"));
        }
    };
    auto finish_touch_layout = [&]() {
        touch_layout_open = false;
        touch::edit_end();
        save_touch_layout();
        menu.screen = MenuScreen::Options;
        menu.opt_sel = kOptionsTouchRow;
    };
#endif
    // -1 = auto: show the splash for the game being started.  0 disables it.
    int splash_index = video.splash;
    if (splash_index < 0) {
        splash_index = game_index_for_id(games, engine.game().id) + 1;
    }
    splash_index =
        std::max(0, std::min(splash_index, static_cast<int>(games.size())));
    bool splash_active = false;
    size_t splash_page = 0;
    Uint32 splash_page_start = 0;
    if (splash_index > 0) {
        ensure_splash_image(splash_image, splash_index, games);
        if (!splash_image.pages.empty()) {
            splash_active = true;
            splash_page = 0;
            splash_page_start = SDL_GetTicks();
        }
    }
    if (opt.text_page > 0) {
        engine.show_text_page(opt.text_page);
    }

    // Apply the current WINDOW TYPE / WINDOW SIZE / RESOLUTION triple.
    auto apply_video = [&]() {
        const int display_w =
            video.resolution ? kResolutions[video.resolution].w : 0;
        const int display_h =
            video.resolution ? kResolutions[video.resolution].h : 0;
        // Widescreen widens the game frame to 27 tiles (432 px).  With DOS
        // tall pixels that presents as 432x240, a wide viewport with more of
        // the level visible instead of a stretched 320x200 image.
        const int new_w = video.widescreen ? widescreen_width() : 320;
        // Check the live buffers too, not just the global width.  The global
        // can be 432 (e.g. restored by draw_menu_centered) while fb/argb are
        // still 320-wide; presenting those as 432 columns left the extra 112
        // columns black.  Resizing whenever anything disagrees keeps them in
        // lockstep with the window.
        // While the editor is open it owns the framebuffer size; don't let a
        // video-setting change pull it back to the gameplay viewport.
        const bool need_resize = !editor.active() &&
            (Framebuffer::W != new_w || fb.w != new_w ||
             static_cast<int>(argb.size()) / Framebuffer::H != new_w);
        if (need_resize) {
            Framebuffer::set_width(new_w);
            fb.resize();
            stereo_left.resize();
            stereo_right.resize();
            argb.assign(static_cast<size_t>(Framebuffer::W) * Framebuffer::H, 0);
            theme_backdrop.built = -1;  // cached art was sized for the old width
        }
        screen->set_scale_mode(video.scaler);
        screen->set_pixel_aspect(pixel_aspect_value(video.pixel_aspect));
        jill_paths::trace("video: apply fb=%d window=%dx%d wide=%d",
                          Framebuffer::W, window_width(video),
                          window_height(video), video.widescreen ? 1 : 0);
        screen->apply(window_width(video), window_height(video), video.mode,
                      display_w, display_h);
    };
    apply_video();
    // One original BIOS timer tick per update.  See timing.h: the game's
    // custom int 1Ch handler divides PIT channel 0 by 64 and its own counter
    // by 64, i.e. 1,193,182 / 65,536 Hz exactly.
    const double step = jill_time::kLogicStep;
    double accumulator = 0.0;
    uint64_t last = SDL_GetPerformanceCounter();
    const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
    // FPS counter: exponential average of the presentation interval.
    double fps_display = 0.0;
    uint64_t fps_last = SDL_GetPerformanceCounter();
    uint64_t last_input_at = 0;  // for the input-lag overlay
    float frame_alpha = 1.0f;    // interpolation fraction used by this frame
    bool lag_pending = false;    // latch new stats on the next frame after input
    double latched_interp_ms = 0.0;
    double latched_response_ms = 0.0;
    uint32_t title_timer = SDL_GetTicks();
    // Editor: held-direction repeat for the gamepad cursor.
    int editor_pad_dx = 0;
    int editor_pad_dy = 0;
    uint32_t editor_pad_next = 0;
    bool editor_mouse_grabbed = false;
    bool native_touch_down = false;
    int native_touch_x = 0;
    int native_touch_y = 0;
    // A desktop mouse press that landed on the editor's touch toolbar.
    bool editor_bar_press = false;
    // The editor can use a different framebuffer than gameplay: on the Vita it
    // takes the whole 960x544 panel while the game keeps its DOS viewport.
    int gameplay_fb_w = Framebuffer::W;
    int gameplay_fb_h = Framebuffer::H;
    auto resize_frame_buffers = [&]() {
        fb.resize();
        stereo_left.resize();
        stereo_right.resize();
        argb.assign(static_cast<size_t>(Framebuffer::W) * Framebuffer::H, 0);
        theme_backdrop.built = -1;
    };
    auto set_editor_viewport = [&](bool enter) {
        if (enter) {
            gameplay_fb_w = Framebuffer::W;
            gameplay_fb_h = Framebuffer::H;
#ifdef JILL_VITA
            const int ew = 960;
            const int eh = 544;
#else
            const int ew = gameplay_fb_w;
            const int eh = gameplay_fb_h;
#endif
            if (ew != Framebuffer::W || eh != Framebuffer::H) {
                Framebuffer::set_size(ew, eh);
                resize_frame_buffers();
            }
            editor.clamp_to_viewport();
        } else if (Framebuffer::W != gameplay_fb_w ||
                   Framebuffer::H != gameplay_fb_h) {
            Framebuffer::set_size(gameplay_fb_w, gameplay_fb_h);
            resize_frame_buffers();
        }
    };
    bool hiscore_text_active = false;
    bool editor_text_active = false;
    // Press = test from the cursor; keeping the playtest button held for this
    // long restarts the playtest from the board's own spawn point.
    bool playtest_hold_armed = false;
    uint32_t playtest_hold_at = 0;

    // Bindings: `[controls]` is the base; `[controls.<game id>]` overrides it
    // for one installed game.  Editing in the Controls menu changes the active
    // game's set and is written back to its section.
    Bindings base_bindings;
    std::map<std::string, Bindings> game_bindings;
    // Analog stick deadzone, percent of full tilt (`[controls] deadzone`).
    menu.deadzone = clamp_pad_deadzone(opt.pad_deadzone);
    {
        IniFile ini;
        std::string ini_err;
        if (ini.load(jill_paths::resolve("jill.ini"), ini_err)) {
            load_bindings_ini(ini, base_bindings);
            menu.deadzone = clamp_pad_deadzone(
                ini.get_int("controls", "deadzone", menu.deadzone));
            menu.menu_scale = clamp_ui_scale(
                ini.get_int("menus", "scale", menu.menu_scale));
            menu.menu_font_scale = clamp_ui_scale(
                ini.get_int("menus", "font_scale", menu.menu_font_scale));
#ifdef JILL_ANDROID
            touch::load_ini(ini);
#endif
            for (const std::string& sec : ini.sections()) {
                static const std::string kPrefix = "controls.";
                if (sec.compare(0, kPrefix.size(), kPrefix) == 0 &&
                    sec.size() > kPrefix.size()) {
                    Bindings b = base_bindings;
                    load_bindings_ini(ini, b, sec);
                    game_bindings[sec.substr(kPrefix.size())] = b;
                }
            }
        }
    }
    std::string bindings_game = engine.game().id;
    Bindings bindings = base_bindings;
    {
        const auto it = game_bindings.find(bindings_game);
        if (it != game_bindings.end()) {
            bindings = it->second;
        }
    }
    SDL_GameController* controller = nullptr;
    SDL_Joystick* joystick = nullptr;
    auto close_pads = [&]() {
        if (controller) {
            SDL_GameControllerClose(controller);
            controller = nullptr;
        }
        if (joystick) {
            SDL_JoystickClose(joystick);
            joystick = nullptr;
        }
    };
    auto open_pads = [&]() {
        if (controller || joystick) {
            return;
        }
#ifdef JILL_PSP
        // sceCtrl is the only input source; SDL's PSP joystick has no mapping
        // and its raw button indices differ from the D-pad/Cross layout.
        return;
#endif
#ifdef JILL_VITA
        jill_paths::trace("pad: %d joystick device(s)", SDL_NumJoysticks());
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            SDL_JoystickGUID guid = SDL_JoystickGetDeviceGUID(i);
            char guid_str[64] = {};
            SDL_JoystickGetGUIDString(guid, guid_str, sizeof(guid_str));
            jill_paths::trace("pad: %d name=%s guid=%s controller=%d", i,
                              SDL_JoystickNameForIndex(i), guid_str,
                              SDL_IsGameController(i) ? 1 : 0);
        }
#endif
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            if (SDL_IsGameController(i)) {
                controller = SDL_GameControllerOpen(i);
                if (controller) {
#ifdef JILL_VITA
                    char* mapping = SDL_GameControllerMapping(controller);
                    SDL_Joystick* js = SDL_GameControllerGetJoystick(controller);
                    jill_paths::trace(
                        "pad: opened controller %s buttons=%d axes=%d",
                        SDL_GameControllerName(controller),
                        js ? SDL_JoystickNumButtons(js) : -1,
                        js ? SDL_JoystickNumAxes(js) : -1);
                    jill_paths::trace("pad: mapping %s",
                                      mapping ? mapping : "(none)");
                    if (mapping) {
                        SDL_free(mapping);
                    }
#endif
                    return;
                }
            }
        }
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            if (SDL_IsGameController(i) || joystick_is_sensor(i)) {
                continue;
            }
            SDL_Joystick* js = SDL_JoystickOpen(i);
            if (!js) {
                continue;
            }
            if (joystick_is_sensor(js)) {
                SDL_JoystickClose(js);
                continue;
            }
            joystick = js;
#ifdef JILL_VITA
            jill_paths::trace("pad: opened raw joystick %s",
                              SDL_JoystickName(joystick));
#endif
            break;
        }
    };
    open_pads();

    // Front-end sound test: switch the sampled bank to any installed game so
    // the same screen can audition every episode/pack.  The game's own bank is
    // restored when the screen closes (and whenever the episode changes).
    auto load_game_sfx = [&](const GameDef& g) -> bool {
        if (g.pages_file.empty()) {
            std::fprintf(stderr, "%s has no sound bank\n", g.id.c_str());
            return false;
        }
        std::string sfx_err;
        if (!music_player.load_sfx(track_path(g, g.pages_file), sfx_err)) {
            std::fprintf(stderr, "%s\n", sfx_err.c_str());
            return false;
        }
        music_player.set_sfx_volume(menu.sfx_on ? menu.sfx_volume / 100.0f
                                                : 0.0f);
        return true;
    };
    auto select_noise_set = [&](int index) {
        if (games.empty()) {
            return;
        }
        const int n = static_cast<int>(games.size());
        menu.noise_set = ((index % n) + n) % n;
        menu.noise_loaded =
            load_game_sfx(games[static_cast<size_t>(menu.noise_set)]);
        if (menu.noise_loaded) {
            // A sound test should be audible even when gameplay SFX are off.
            music_player.set_sfx_volume(menu.sfx_volume / 100.0f);
        }
        if (menu.noise_loaded &&
            !music_player.sfx_has_sample(menu.noise_sound)) {
            for (int i = 1; i < 50; ++i) {
                if (music_player.sfx_has_sample(i)) {
                    menu.noise_sound = i;
                    break;
                }
            }
        }
    };
    auto restore_game_sfx = [&]() {
        if (load_game_sfx(engine.game())) {
            menu.noise_loaded = false;
        }
    };
    // Original front-end NOISEMAKER: open the selected episode's intro board at
    // its page-99 checkpoint ("NOISE BLASTER ...") and use the QWERTY sound
    // keyboard there.  The board is rendered by a private Engine so the
    // running game is untouched.
    auto start_noisemaker = [&](int index) {
        if (index < 0 || index >= static_cast<int>(games.size())) {
            return;
        }
        const GameDef& g = games[static_cast<size_t>(index)];
        auto nm = std::make_unique<Engine>();
        std::string err;
        if (!nm->init(g, err)) {
            std::fprintf(stderr, "%s: %s\n", g.id.c_str(), err.c_str());
            return;
        }
        const std::string board =
            g.intro_board.empty() ? std::string("intro") : g.intro_board;
        if (!nm->load_board(board, err)) {
            std::fprintf(stderr, "noisemaker: %s\n", err.c_str());
            return;
        }
        nm->finish_dialogs();
        if (ext_assets.mounted()) {
            nm->apply_external(ext_assets, palette);
        }
        int cx = 0;
        int cy = 0;
        for (const BoardObject& o : nm->objects()) {
            if (o.kind == 12 && o.p13 == 99) {
                // The page-99 CHECKPT sits 8 px right of the visible screen
                // edge; that placement lines the MEGA logo up at the left and
                // the text objects at the original 24 px margin.
                cx = std::max(0, o.x - 8);
                cy = std::max(0, o.y);
                break;
            }
        }
        noisemaker_engine = std::move(nm);
        noisemaker_cam_x = cx;
        noisemaker_cam_y = cy;
        menu.nm_game = index;
        select_noise_set(index);
        menu.screen = MenuScreen::Noisemaker;
        if (textkey::pad_noisemaker()) {
            noisemaker_keyboard.open(nullptr, 0);
        }
    };

    // Build the pack's effect overrides (raw 0..49 slots).  Called whenever the
    // pack changes; the bank itself stays the game's own `.vcl`.
    auto build_sfx_overrides = [&]() {
        auto overrides = std::make_shared<SfxOverrides>();
        if (ext_assets.mounted()) {
            int used = 0;
            for (int slot = 0; slot < 50; ++slot) {
                std::string rel;
                if (!ext_assets.find_sfx(slot, rel)) {
                    continue;
                }
                std::shared_ptr<const DecodedAudio> audio;
                if (decode_pack_audio(rel, audio)) {
                    (*overrides)[static_cast<size_t>(slot)] = std::move(audio);
                    ++used;
                }
            }
            if (used > 0) {
                std::printf("external: %d effect override(s) from %s\n", used,
                            ext_assets.active() ? ext_assets.active()->name.c_str()
                                                : "autoload");
            }
        }
        music_player.set_sfx_overrides(overrides);
    };
    auto refresh_external_visuals = [&]() {
        JILL_TRY {
            if (ext_assets.mounted()) {
                if (!engine.apply_external(ext_assets, palette)) {
                    std::fprintf(stderr, "external: %s has no usable art\n",
                                 ext_assets.active() ? ext_assets.active()->name.c_str()
                                                     : "autoload");
                }
            } else {
                engine.apply_external(ext_assets, palette);  // clears overrides
            }
        } JILL_CATCH(const std::exception& e) {
            // Console filesystems throw on calls the desktop tolerates; never
            // let a pack with bad art take the whole game down.
            jill_paths::trace("external: visuals failed: %s", JILL_EXC_TEXT(e));
        }
    };
    auto apply_pack = [&](int index) {
        JILL_TRY {
            if (index < 0 || index >= static_cast<int>(ext_assets.packs().size())) {
                ext_assets.unmount();
                refresh_external_visuals();
                build_sfx_overrides();
                if (!engine.game().title_music.empty()) {
                    play_music(engine.game().title_music);
                } else {
                    music_player.stop();
                }
                return;
            }
            std::string mount_err;
            if (!ext_assets.mount(index, mount_err)) {
                std::fprintf(stderr, "external: %s\n", mount_err.c_str());
                return;
            }
            std::printf("external: mounted %s\n", ext_assets.active()->name.c_str());
            refresh_external_visuals();
            build_sfx_overrides();
            if (!engine.game().title_music.empty()) {
                play_music(engine.game().title_music);
            } else {
                music_player.stop();
            }
        } JILL_CATCH(const std::exception& e) {
            jill_paths::trace("external: pack switch failed: %s",
                              JILL_EXC_TEXT(e));
        }
    };
    // Mount the initial pack from --pack / [external] pack.
    if (!opt.pack.empty()) {
        const int index = ext_assets.find(opt.pack);
        if (index < 0) {
            std::fprintf(stderr, "external: pack '%s' not found in %s\n",
                         opt.pack.c_str(), opt.external_dir.c_str());
        } else {
            apply_pack(index);
        }
    } else {
        refresh_external_visuals();
        build_sfx_overrides();
    }
    std::string ext_game = engine.game().id;
    if (opt.audio_check) {
        SDL_Delay(1500);
        std::printf("audio-check: device %s, %d Hz, %d ch, music '%s', "
                    "frames %llu, peak %.3f\n",
                    music_player.is_open() ? "open" : "FAILED",
                    music_player.sample_rate(), music_player.channels(),
                    music_player.title().c_str(),
                    music_player.frames_mixed(), music_player.peak_level());
        music_player.play_sfx(6, 0x19);  // APPLE pickup sound
        SDL_Delay(400);
        std::printf("audio-check: sfx peak %.3f\n", music_player.sfx_peak());
        return music_player.is_open() ? 0 : 1;
    }

    for (size_t i = 0; i < games.size(); ++i) {
        if (games[i].id == engine.game().id) {
            menu.noise_set = static_cast<int>(i);
            break;
        }
    }

    // Shared menu/level-select navigation.  Codes: 1 up, 2 down, 3 left,
    // 4 right, 5 confirm, 6 cancel/back.
    auto menu_nav = [&](int nav) {
        if (select.open) {
            const GameDef* sg =
                (select.game >= 0 && select.game < static_cast<int>(games.size()))
                    ? &games[static_cast<size_t>(select.game)]
                    : nullptr;
            int n = sg ? sg->board_count() : 1;
            switch (nav) {
                case 6:
                    select.open = false;
                    break;
                case 1:
                    select.board = (select.board + n - 1) % n;
                    break;
                case 2:
                    select.board = (select.board + 1) % n;
                    break;
                case 3:
                case 4: {
                    const int count = static_cast<int>(games.size());
                    select.game = (select.game + (nav == 3 ? count - 1 : 1)) % count;
                    select.board = 0;
                    break;
                }
                case 5:
                    if (apply_selection(engine, games, select, menu.hud_frame,
                                        menu.menu_frame)) {
                        select.open = false;
                        game_started = true;
                    }
                    break;
                default:
                    break;
            }
            return;
        }
        if (!menu_open(menu) || menu.rebind_action >= 0) {
            return;
        }
        std::vector<std::string> items =
            menu_items(menu, game_started, video, engine, bindings, games,
                       music_player, ext_assets);
        int& sel = menu_sel(menu);
        const int n = static_cast<int>(items.size());
        if (sel < 0 || sel >= n) {
            sel = 0;
        }
        // Paged lists: D-pad left/right flips a whole page of ten rows.  This
        // is the pad equivalent of PageUp/PageDown and makes long Jill Maker
        // board lists reachable on the PSP without a keyboard.
        if ((nav == 3 || nav == 4) && n > 10 &&
            (menu.screen == MenuScreen::Main ||
             menu.screen == MenuScreen::EditorSelect ||
             menu.screen == MenuScreen::EditorBoards ||
             menu.screen == MenuScreen::CustomLevels)) {
            constexpr int kPageRows = 10;
            const int pages = (n + kPageRows - 1) / kPageRows;
            int page = sel / kPageRows;
            page = (page + (nav == 3 ? -1 : 1) + pages) % pages;
            sel = page * kPageRows;
            return;
        }
        auto toggle_option = [&](int dir) {
            if (dir == 0) {
                dir = 1;
            }
            if (menu.screen == MenuScreen::Hud && sel == 0) {
                engine.set_hud_classic(!engine.hud_classic());
            } else if (menu.screen == MenuScreen::Hud && sel == 1) {
                engine.set_hud_bg(next_hud_bg(engine.hud_bg()));
            } else if (menu.screen == MenuScreen::Hud && sel == 2) {
                engine.set_hud_text(next_hud_text(engine.hud_text()));
            } else if (menu.screen == MenuScreen::Hud && sel == 3) {
                engine.set_hud_health(next_hud_health(engine.hud_health()));
            } else if (menu.screen == MenuScreen::Hud && sel == 4) {
                engine.set_hud_portrait(!engine.hud_portrait());
            } else if (menu.screen == MenuScreen::Hud && sel == 5) {
                menu.hud_panel = hud_panel_next(
                    engine.hud_panel(), engine.hud_classic(),
                    engine.external_visuals());
                engine.set_hud_panel(menu.hud_panel);
            } else if (menu.screen == MenuScreen::Hud && sel == 6) {
                menu.hud_frame = frame_source_next(
                    menu.hud_frame, 1, static_cast<int>(games.size()));
                apply_hud_frame(engine, games, menu.hud_frame);
            } else if (menu.screen == MenuScreen::Menus && sel == 0) {
                menu.menu_frame = menu_border_next(
                    menu.menu_frame, 1, static_cast<int>(games.size()),
                    external_border_count(engine));
                apply_menu_frame(engine, games, menu.menu_frame,
                                 engine.menu_theme());
            } else if (menu.screen == MenuScreen::Menus && sel == 1) {
                engine.set_menu_theme(menu_theme_next(
                    engine.menu_theme(), 1, games,
                    external_theme_count(engine)));
                apply_theme_frame(engine, games, engine.menu_theme());
                if (menu.menu_frame < 0) {
                    apply_menu_frame(engine, games, menu.menu_frame,
                                     engine.menu_theme());
                }
            } else if (menu.screen == MenuScreen::Menus && sel == 2) {
                video.splash = splash_next(video.splash, 1, games);
            } else if (menu.screen == MenuScreen::Menus && sel == 3) {
                menu.menu_font = font_name_next(
                    engine.font_name(), engine.external_visuals());
                engine.set_font_name(menu.menu_font);
            } else if (menu.screen == MenuScreen::Enhancements && sel == 0) {
                engine.set_fire_while_crouched(!engine.fire_while_crouched());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 1) {
                engine.set_max_knives(engine.max_knives() >= 5 ? 3 : 5);
            } else if (menu.screen == MenuScreen::Enhancements && sel == 2) {
                engine.set_retain_items(!engine.retain_items());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 3) {
                engine.set_fast_dialogs(!engine.fast_dialogs());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 4) {
                engine.set_air_jump_buffer(!engine.air_jump_buffer());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 5) {
                engine.set_minimap(!engine.minimap());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 6) {
                engine.set_center_fish_shot(!engine.center_fish_shot());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 7) {
                // Reversible chain: default -> game 1 .. N -> external -> default.
                int look = engine.player_look();
                const int count = static_cast<int>(games.size());
                if (dir > 0) {
                    look = look < 0 ? 0
                           : look >= count ? -1
                                           : look + 1;
                } else {
                    look = look < 0 ? count - 1
                           : look == 0 ? -1
                                       : look - 1;
                }
                apply_player_look(engine, games, look, engine.player_suit());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 8) {
                const int suit =
                    (engine.player_suit() + 9 + dir) % 9;
                engine.set_player_suit(suit);
            } else if (menu.screen == MenuScreen::Enhancements && sel == 9) {
                engine.set_animated_water(!engine.animated_water());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 10) {
                engine.set_turtle(!engine.turtle());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 11) {
                engine.set_respawn_mode(
                    (engine.respawn_mode() + 3 + dir) % 3);
            } else if (menu.screen == MenuScreen::Enhancements && sel == 12) {
                engine.set_phoenix_water_death(!engine.phoenix_water_death());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 13) {
                engine.set_throw_from_vines(!engine.throw_from_vines());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 14) {
                engine.set_hud_damage_flash(!engine.hud_damage_flash());
            } else if (menu.screen == MenuScreen::Enhancements && sel == 15) {
                engine.set_jill_damage_flash(!engine.jill_damage_flash());
            }
        };
        auto video_step = [&](int delta) {
            if (sel == 0) {
                video.mode = (video.mode + 3 + delta) % 3;
            } else if (sel == 1) {
                video.scale = ((video.scale - 1 + 6 + delta) % 6) + 1;
            } else if (sel == 2) {
                video.resolution =
                    (video.resolution + kResolutionCount + delta) % kResolutionCount;
            } else if (sel == 3) {
                int i = 0;
                for (int k = 0; k < kHighFpsCount; ++k) {
                    if (kHighFps[k] == video.high_fps) {
                        i = k;
                        break;
                    }
                }
                i = (i + kHighFpsCount + delta) % kHighFpsCount;
                video.high_fps = kHighFps[i];
                return;  // presentation rate only; no window change
            } else if (sel == 9) {
                video.scaler = (video.scaler + 5 + delta) % 5;
            } else {
                return;  // other rows handled by menu_nav
            }
            apply_video();
        };

        if (nav == 6) {  // cancel / back
            if (menu.screen == MenuScreen::Main) {
                if (game_started) {
                    menu.screen = MenuScreen::Closed;
                } else {
                    running = false;
                }
            } else if (menu.screen == MenuScreen::SaveGame ||
                       menu.screen == MenuScreen::LoadGame) {
                menu.screen = menu.save_return;
            } else if (menu.screen == MenuScreen::Enhancements ||
                       menu.screen == MenuScreen::Controls ||
                       menu.screen == MenuScreen::Hud ||
                       menu.screen == MenuScreen::Video ||
                       menu.screen == MenuScreen::Audio ||
                       menu.screen == MenuScreen::Menus ||
                       menu.screen == MenuScreen::Assets ||
                       menu.screen == MenuScreen::MusicPlayer ||
                       menu.screen == MenuScreen::Cheats) {
                menu.screen = MenuScreen::Options;
            } else if (menu.screen == MenuScreen::SoundTest) {
                restore_game_sfx();
                music_player.set_enabled(menu.music_on);
                menu.screen = MenuScreen::Audio;
                menu.audio_sel = 7;
            } else if (menu.screen == MenuScreen::Noisemaker) {
                restore_game_sfx();
                noisemaker_engine.reset();
                menu.screen = MenuScreen::Main;
                menu.main_sel = 6;
            } else if (menu.screen == MenuScreen::Story) {
                menu.screen = MenuScreen::StorySelect;
                menu.story_page = 0;
            } else if (menu.screen == MenuScreen::CustomLevels) {
                menu.screen = MenuScreen::Episodes;
                menu.ep_sel = 0;
            } else if (menu.screen == MenuScreen::StorySelect) {
                menu.screen = MenuScreen::Main;
                menu.main_sel = 3;
            } else if (menu.screen == MenuScreen::DemoChoice) {
                menu.screen = MenuScreen::DemoSelect;
            } else if (menu.screen == MenuScreen::EditorBoards) {
                menu.screen = MenuScreen::EditorSelect;
            } else if (menu.screen == MenuScreen::EditorSelect) {
                menu.screen = MenuScreen::Main;
                menu.main_sel = 7;
            } else {
                menu.screen = MenuScreen::Main;
            }
            return;
        }
        if (menu.screen == MenuScreen::Story) {
            if (nav == 3) {
                if (menu.story_page > 0) {
                    --menu.story_page;
                } else {
                    menu.screen = MenuScreen::StorySelect;
                }
            } else if (nav == 4 || nav == 5) {
                if (menu.story_page + 1 < menu.story_pages) {
                    ++menu.story_page;
                } else {
                    menu.screen = MenuScreen::StorySelect;
                    menu.story_page = 0;
                }
            }
            return;
        }
        if (nav == 1) {
            sel = (sel + n - 1) % n;
            return;
        }
        if (nav == 2) {
            sel = (sel + 1) % n;
            return;
        }

        switch (menu.screen) {
            case MenuScreen::Main: {
                if (nav != 5) {
                    break;
                }
                if (game_started) {
                    switch (sel) {
                        case 0: menu.screen = MenuScreen::Closed; break;
                        case 1:
                            menu.save_return = MenuScreen::Main;
                            menu.screen = MenuScreen::SaveGame;
                            menu.save_sel = 0;
                            break;
                        case 2: {
                            int idx = game_index_for_id(games, engine.game().id);
                            if (idx < 0) idx = 0;
                            menu.save_return = MenuScreen::Main;
                            menu.screen = MenuScreen::LoadGame;
                            menu.save_sel = 0;
                            menu.load_labels.clear();
                            ensure_load_labels(menu, games, idx);
                            break;
                        }
                        case 3:
                            menu.screen = MenuScreen::Episodes;
                            menu.ep_sel = 0;
                            for (size_t i = 0; i < games.size(); ++i) {
                                if (games[i].id == engine.game().id) {
                                    menu.ep_sel = static_cast<int>(i);
                                    break;
                                }
                            }
                            break;
                        case 4: {
                            int idx = game_index_for_id(games, engine.game().id);
                            if (idx < 0) idx = 0;
                            ensure_hiscores(menu, games, idx);
                            menu.hi_sel = 0;
                            menu.screen = MenuScreen::HighScores;
                            break;
                        }
                        case 5: menu.screen = MenuScreen::Options; break;
                        case 6: menu.screen = MenuScreen::Cheats; break;
                        case 7: {
                            int idx = game_index_for_id(games, engine.game().id);
                            if (idx < 0) idx = 0;
                            menu.nm_sel = idx;
                            menu.screen = MenuScreen::NoisemakerSelect;
                            break;
                        }
                        case 8: {
                            // JILL MAKER: pick a game, then NEW LEVEL or a board.
                            int idx = game_index_for_id(games, engine.game().id);
                            menu.editor_sel = idx < 0 ? 0 : idx;
                            menu.editor_game = -1;
                            menu.editor_board_sel = 0;
                            menu.screen = MenuScreen::EditorSelect;
                            break;
                        }
                        case 9:
                            if (!begin_hiscore_entry(
                                    score_entry, menu.hi_scores,
                                    engine.game().id,
                                    static_cast<uint32_t>(engine.score()),
                                    true)) {
                                menu.main_sel = 0;
                                menu.screen = MenuScreen::Main;
                                game_started = false;
                                front_end_music();
                            } else {
                                menu.screen = MenuScreen::Closed;
                            }
                            break;
                        default: running = false; break;
                    }
                } else {
                    switch (sel) {
                        case 0:
                            menu.screen = MenuScreen::Episodes;
                            menu.ep_sel = 0;
                            for (size_t i = 0; i < games.size(); ++i) {
                                if (games[i].id == engine.game().id) {
                                    menu.ep_sel = static_cast<int>(i);
                                    break;
                                }
                            }
                            break;
                        case 1: {
                            // DEMO: choose one of the installed games that
                            // ships a recorded attract macro, then the demo.
                            const std::vector<int> demos = demo_games(games);
                            if (demos.empty()) {
                                break;
                            }
                            menu.demo_game_sel = 0;
                            const int cur =
                                game_index_for_id(games, engine.game().id);
                            for (size_t i = 0; i < demos.size(); ++i) {
                                if (demos[i] == cur) {
                                    menu.demo_game_sel = static_cast<int>(i);
                                    break;
                                }
                            }
                            menu.screen = MenuScreen::DemoSelect;
                            break;
                        }
                        case 2: {
                            int idx = game_index_for_id(games, engine.game().id);
                            if (idx < 0) idx = 0;
                            menu.screen = MenuScreen::LoadGame;
                            menu.save_sel = 0;
                            menu.load_labels.clear();
                            ensure_load_labels(menu, games, idx);
                            break;
                        }
                        case 3: {
                            menu.story_sel = 0;
                            const int idx =
                                game_index_for_id(games, engine.game().id);
                            if (idx >= 0 &&
                                idx < static_cast<int>(games.size())) {
                                menu.story_sel = idx;
                            }
                            menu.screen = MenuScreen::StorySelect;
                            break;
                        }
                        case 4: {
                            int idx = game_index_for_id(games, engine.game().id);
                            if (idx < 0) idx = 0;
                            ensure_hiscores(menu, games, idx);
                            menu.hi_sel = 0;
                            menu.screen = MenuScreen::HighScores;
                            break;
                        }
                        case 5: menu.screen = MenuScreen::Options; break;
                        case 6: {
                            int idx = game_index_for_id(games, engine.game().id);
                            if (idx < 0) idx = 0;
                            menu.nm_sel = idx;
                            menu.screen = MenuScreen::NoisemakerSelect;
                            break;
                        }
                        case 7: {
                            int idx = game_index_for_id(games, engine.game().id);
                            menu.editor_sel = idx < 0 ? 0 : idx;
                            menu.screen = MenuScreen::EditorSelect;
                            break;
                        }
                        default: running = false; break;
                    }
                }
                break;
            }
            case MenuScreen::Episodes: {
                const int count = static_cast<int>(games.size());
                if (nav == 3 || nav == 4) {
                    menu.ep_sel =
                        (menu.ep_sel + (nav == 3 ? count - 1 : 1)) % count;
                } else if (sel < count) {
                    if (start_game(engine, games, sel, menu.hud_frame,
                                   menu.menu_frame)) {
                        game_started = true;
                        menu.screen = MenuScreen::Closed;
                        // Starting an episode lands on its map board: the
                        // F1 reminder goes in the bottom message bar (as
                        // the original's PRESS F1 FOR HELP), not a card.
                        engine.put_bottom_msg("PRESS F1 FOR HELP!", 4);
                    }
                } else if (sel == count) {
                    menu.custom_sel = 0;
                    menu.screen = MenuScreen::CustomLevels;
                } else {
                    menu.screen = MenuScreen::Main;
                }
                break;
            }
            case MenuScreen::CustomLevels: {
                const std::vector<CustomLevelEntry> list =
                    custom_levels(games, -1);
                if (nav == 5 && sel < static_cast<int>(list.size())) {
                    const CustomLevelEntry& c =
                        list[static_cast<size_t>(sel)];
                    std::string err;
                    if (start_game(engine, games, c.game, menu.hud_frame,
                                   menu.menu_frame)) {
                        if (engine.load_board_file(c.path, err)) {
                            game_started = true;
                            menu.screen = MenuScreen::Closed;
                            engine.show_message_box(
                                "CUSTOM LEVEL",
                                "PRESS F1 AT ANY TIME TO GET HELP.");
                        } else {
                            std::fprintf(stderr, "custom level: %s\n",
                                         err.c_str());
                        }
                    }
                } else if (nav == 5) {
                    menu.screen = MenuScreen::Episodes;
                }
                break;
            }
            case MenuScreen::DemoSelect: {
                const std::vector<int> demos = demo_games(games);
                const int count = static_cast<int>(demos.size());
                if (count <= 0) {
                    menu.screen = MenuScreen::Main;
                    break;
                }
                if (nav == 3 || nav == 4) {
                    menu.demo_game_sel =
                        (menu.demo_game_sel + (nav == 3 ? count - 1 : 1)) %
                        count;
                } else if (sel < count) {
                    menu.demo_game = demos[static_cast<size_t>(sel)];
                    const int dc = demo_count_for(
                        games[static_cast<size_t>(menu.demo_game)]);
                    if (dc <= 0) {
                        menu.screen = MenuScreen::Main;
                    } else if (dc == 1) {
                        if (start_demo(engine, games, menu.demo_game, 0,
                                       menu.hud_frame, menu.menu_frame)) {
                            engine.ensure_demo_watermark();
                            demo_active = true;
                            menu.screen = MenuScreen::Closed;
                        }
                    } else {
                        menu.demo_sel = 0;
                        menu.screen = MenuScreen::DemoChoice;
                    }
                } else {
                    menu.screen = MenuScreen::Main;
                }
                break;
            }
            case MenuScreen::DemoChoice: {
                const int dc =
                    (menu.demo_game >= 0 &&
                     menu.demo_game < static_cast<int>(games.size()))
                        ? demo_count_for(games[static_cast<size_t>(menu.demo_game)])
                        : 0;
                if (sel < dc) {
                    if (start_demo(engine, games, menu.demo_game, sel,
                                   menu.hud_frame, menu.menu_frame)) {
                        engine.ensure_demo_watermark();
                        demo_active = true;
                        menu.screen = MenuScreen::Closed;
                    }
                } else {
                    menu.screen = MenuScreen::DemoSelect;
                }
                break;
            }
            case MenuScreen::StorySelect: {
                const int count = static_cast<int>(games.size());
                if (count <= 0) {
                    menu.screen = MenuScreen::Main;
                    break;
                }
                if (nav == 3 || nav == 4) {
                    menu.story_sel =
                        (menu.story_sel + (nav == 3 ? count - 1 : 1)) % count;
                } else if (nav == 5 && sel < count) {
                    menu.story_game = sel;
                    menu.story_page = 0;
                    menu.screen = MenuScreen::Story;
                } else if (nav == 5) {
                    menu.screen = MenuScreen::Main;
                    menu.main_sel = 3;
                }
                break;
            }
            case MenuScreen::Story:
                break;  // handled before list navigation
            case MenuScreen::NoisemakerSelect: {
                const int count = static_cast<int>(games.size());
                if (count <= 0) {
                    menu.screen = MenuScreen::Main;
                    break;
                }
                if (nav == 3 || nav == 4) {
                    menu.nm_sel =
                        (menu.nm_sel + (nav == 3 ? count - 1 : 1)) % count;
                } else if (nav == 5 && sel < count) {
                    start_noisemaker(sel);
                } else if (nav == 5) {
                    menu.screen = MenuScreen::Main;
                }
                break;
            }
            case MenuScreen::Noisemaker:
                if (nav == 6) {
                    restore_game_sfx();
                    noisemaker_engine.reset();
                    menu.screen = MenuScreen::Main;
                }
                break;
            case MenuScreen::Options:
                if (nav == 5 && sel == 0) {
                    menu.screen = MenuScreen::Hud;
                } else if (nav == 5 && sel == 1) {
                    menu.screen = MenuScreen::Video;
                } else if (nav == 5 && sel == 2) {
                    menu.screen = MenuScreen::Audio;
                    menu.audio_sel = 0;
                } else if (nav == 5 && sel == 3) {
                    menu.screen = MenuScreen::Controls;
                } else if (nav == 5 && sel == 4) {
                    menu.screen = MenuScreen::Menus;
                } else if (nav == 5 && sel == 5) {
                    menu.screen = MenuScreen::Enhancements;
                } else if (nav == 5 && sel == 6) {
                    menu.assets_sel = 0;
                    menu.screen = MenuScreen::Assets;
                } else if (nav == 5 && sel == kOptionsMusicRow) {
                    scan_music_tracks(engine.game(), menu.music_tracks);
                    menu.music_sel = 0;
                    for (int i = 0;
                         i < static_cast<int>(menu.music_tracks.size()); ++i) {
                        if (lower_ascii(menu.music_tracks[static_cast<size_t>(i)]) ==
                            lower_ascii(menu.music_track)) {
                            menu.music_sel = i;
                            break;
                        }
                    }
                    menu.screen = MenuScreen::MusicPlayer;
#ifdef JILL_ANDROID
                } else if (nav == 5 && sel == kOptionsTouchRow) {
                    // Drag the on-screen pad/buttons into place; DONE saves
                    // the layout to jill.ini and returns to OPTIONS.
                    touch::edit_begin();
                    touch_layout_open = true;
                    menu.screen = MenuScreen::Closed;
                } else if (nav == 5 && sel == kOptionsTouchEnableRow) {
                    g_touch_enabled = !g_touch_enabled;
                    if (!g_touch_enabled) {
                        touch::release_all();
                        touch::publish(touch::State{});
                    }
#endif
                } else if (nav == 5 && sel == kOptionsBackRow) {
                    menu.screen = MenuScreen::Main;
                } else {
                    toggle_option(nav == 3 ? -1 : 1);
                }
                break;
            case MenuScreen::Audio:
                if (nav == 5 && sel == 7) {
                    select_noise_set(menu.noise_set);
                    menu.noise_sel = 0;
                    music_player.set_enabled(false);
                    menu.screen = MenuScreen::SoundTest;
                } else if (nav == 5 && sel == 8) {
                    menu.screen = MenuScreen::Options;
                } else if (sel == 6 && (nav == 5 || nav == 3 || nav == 4)) {
                    const int next = (music_player.music_mode() + 4 +
                                      (nav == 3 ? -1 : 1)) % 4;
                    music_player.set_music_mode(next);
                } else if (sel == 5 && (nav == 3 || nav == 4 || nav == 5)) {
                    const int count =
                        static_cast<int>(MusicPlayer::midi_devices().size());
                    if (count > 0) {
                        int next = music_player.midi_device();
                        if (nav == 3) {
                            --next;
                            if (next < -1) {
                                next = count - 1;
                            }
                        } else {
                            ++next;
                            if (next >= count) {
                                next = -1;
                            }
                        }
                        if (next != music_player.midi_device()) {
                            std::string midi_err;
                            if (!music_player.set_midi_device(next, midi_err)) {
                                std::fprintf(stderr, "midi: %s\n",
                                             midi_err.c_str());
                            }
                        }
                    }
                } else if (sel == 0 && (nav == 5 || nav == 3 || nav == 4)) {
                    menu.music_on = !menu.music_on;
                    music_player.set_enabled(menu.music_on);
                } else if (sel == 1 && (nav == 3 || nav == 4)) {
                    menu.music_volume =
                        std::max(0, std::min(100, menu.music_volume +
                                                      (nav == 3 ? -10 : 10)));
                    music_player.set_volume(menu.music_volume / 100.0f);
                } else if (sel == 2 && (nav == 5 || nav == 3 || nav == 4)) {
                    menu.sfx_on = !menu.sfx_on;
                    music_player.set_sfx_volume(
                        menu.sfx_on ? menu.sfx_volume / 100.0f : 0.0f);
                } else if (sel == 3 && (nav == 3 || nav == 4)) {
                    menu.sfx_volume =
                        std::max(0, std::min(100, menu.sfx_volume +
                                                      (nav == 3 ? -10 : 10)));
                    music_player.set_sfx_volume(
                        menu.sfx_on ? menu.sfx_volume / 100.0f : 0.0f);
                } else if (sel == 4 && (nav == 5 || nav == 3 || nav == 4)) {
                    menu.pc_speaker = !menu.pc_speaker;
                    music_player.set_pc_speaker(menu.pc_speaker);
                }
                break;
            case MenuScreen::SoundTest:
                if (nav == 5 && sel == 3) {
                    restore_game_sfx();
                    music_player.set_enabled(menu.music_on);
                    menu.screen = MenuScreen::Audio;
                    menu.audio_sel = 7;
                } else if (sel == 0 && (nav == 3 || nav == 4)) {
                    select_noise_set(menu.noise_set + (nav == 3 ? -1 : 1));
                } else if (sel == 1 && (nav == 3 || nav == 4)) {
                    menu.noise_sound =
                        (menu.noise_sound + (nav == 3 ? 49 : 1)) % 50;
                } else if (nav == 5 && (sel == 1 || sel == 2)) {
                    music_player.play_sfx_sample(6, menu.noise_sound);
                }
                break;
            case MenuScreen::MusicPlayer: {
                const int count =
                    static_cast<int>(menu.music_tracks.size());
                if ((nav == 3 || nav == 4) && count > 0) {
                    // Left/Right trims the music volume without leaving the
                    // audition screen.
                    menu.music_volume =
                        std::max(0, std::min(100, menu.music_volume +
                                                      (nav == 3 ? -10 : 10)));
                    music_player.set_volume(menu.music_volume / 100.0f);
                } else if (nav == 5 && sel >= 0 && sel < count) {
                    const std::string& name =
                        menu.music_tracks[static_cast<size_t>(sel)];
                    const bool same =
                        !menu.music_track.empty() &&
                        lower_ascii(name) == lower_ascii(menu.music_track);
                    if (same && music_player.playing()) {
                        play_music(std::string());
                    } else {
                        play_music(name);
                    }
                } else if (nav == 5) {
                    menu.screen = MenuScreen::Options;
                    menu.opt_sel = kOptionsMusicRow;
                }
                break;
            }
            case MenuScreen::Assets: {
                if (nav != 5) {
                    break;
                }
                const int packs = static_cast<int>(ext_assets.packs().size());
                if (sel == 0) {
                    apply_pack(-1);
                } else if (sel >= 1 && sel <= packs) {
                    apply_pack(sel - 1);
                } else if (sel == packs + 1) {
                    std::string e;
                    if (!ext_assets.scan(opt.external_dir, e)) {
                        std::fprintf(stderr, "%s\n", e.c_str());
                    }
                    menu.assets_sel = 0;
                } else {
                    menu.screen = MenuScreen::Options;
                }
                break;
            }
            case MenuScreen::Video:
                if (nav == 5 && sel == 13) {
                    menu.screen = MenuScreen::Options;
                } else if (sel == 4) {
                    // Interpolation percentage: Left lowers, Right/Enter raises.
                    video.interp_pct = std::max(0, std::min(100,
                        video.interp_pct + (nav == 3 ? -10 : 10)));
                    video.interpolate = video.interp_pct > 0;
                } else if (sel == 5) {
                    // Reversible: LINEAR <- SMOOTHSTEP <- EASE OUT ...
                    video.interp_mode =
                        (video.interp_mode + 3 + (nav == 3 ? -1 : 1)) % 3;
                } else if (sel == 6) {
                    // Reversible: NONE <- SMOOTH <- CRT <- CRISP <- BLURRY ...
                    video.filter = filter_step(video.filter,
                                               nav == 3 ? -1 : 1);
                } else if (sel == 7) {
                    if (nav == 3 || nav == 4 || nav == 5) {
                        video.blur = std::max(0, std::min(100,
                            video.blur + (nav == 3 ? -10 : 10)));
                    }
                } else if (sel == 8) {
                    if (nav == 5 || nav == 3 || nav == 4) {
                        video.color_mode =
                            (video.color_mode + 3 + (nav == 3 ? -1 : 1)) % 3;
                    }
                } else if (sel == 10) {
                    if (nav == 5 || nav == 3 || nav == 4) {
                        video.pixel_aspect = !video.pixel_aspect;
                        apply_video();  // window height depends on the aspect
                    }
                } else if (sel == 11) {
                    if (nav == 5 || nav == 3 || nav == 4) {
                        video.widescreen = !video.widescreen;
                        jill_paths::trace("video: widescreen=%d sel=%d nav=%d",
                                          video.widescreen ? 1 : 0, sel, nav);
                        apply_video();  // framebuffer width changes
                    }
                } else if (sel == 12) {
                    if (nav == 5 || nav == 3 || nav == 4) {
                        video.fps_counter = !video.fps_counter;
                    }
                } else if (nav == 3) {
                    video_step(-1);
                } else if (nav == 4 || nav == 5) {
                    video_step(1);
                }
                break;
            case MenuScreen::Hud:
                if (nav == 5 && sel == 12) {
                    menu.screen = MenuScreen::Options;
                } else if (sel == 11) {
                    video.perf_overlay = !video.perf_overlay;
                } else if (sel == 10) {
                    video.input_lag = !video.input_lag;
                } else if (sel == 9) {
                    engine.set_hud_hidden(!engine.hud_hidden());
                } else if (sel == 8) {
                    if (nav == 3 || nav == 4 || nav == 5) {
                        engine.set_hud_font_scale(ui_scale_step(
                            engine.hud_font_scale(), nav == 3 ? -1 : 1));
                    }
                } else if (sel == 7) {
                    if (nav == 3 || nav == 4 || nav == 5) {
                        menu.hud_layout = hud_layout_next(
                            engine.external_visuals(), menu.hud_layout,
                            nav == 3 ? -1 : 1);
                        engine.set_hud_layout(menu.hud_layout);
                    }
                } else if (sel >= 0 && sel <= 6) {
                    toggle_option(nav == 3 ? -1 : 1);
                }
                break;
            case MenuScreen::Menus:
                if (nav == 5 && sel == 6) {
                    menu.screen = MenuScreen::Options;
                } else if (sel == 0 && (nav == 3 || nav == 4)) {
                    menu.menu_frame = menu_border_next(
                        menu.menu_frame, nav == 3 ? -1 : 1,
                        static_cast<int>(games.size()),
                        external_border_count(engine));
                    apply_menu_frame(engine, games, menu.menu_frame,
                                     engine.menu_theme());
                } else if (sel == 1 && (nav == 3 || nav == 4)) {
                    engine.set_menu_theme(
                        menu_theme_next(engine.menu_theme(),
                                        nav == 3 ? -1 : 1, games,
                                        external_theme_count(engine)));
                    apply_theme_frame(engine, games, engine.menu_theme());
                    if (menu.menu_frame < 0) {
                        apply_menu_frame(engine, games, menu.menu_frame,
                                         engine.menu_theme());
                    }
                } else if (sel == 2 && (nav == 5 || nav == 3 || nav == 4)) {
                    video.splash = splash_next(video.splash,
                                               nav == 3 ? -1 : 1, games);
                } else if (sel == 3 && (nav == 3 || nav == 4)) {
                    menu.menu_font = font_name_next(
                        engine.font_name(), engine.external_visuals());
                    engine.set_font_name(menu.menu_font);
                } else if (sel == 4 && (nav == 3 || nav == 4 || nav == 5)) {
                    menu.menu_scale =
                        ui_scale_step(menu.menu_scale, nav == 3 ? -1 : 1);
                } else if (sel == 5 && (nav == 3 || nav == 4 || nav == 5)) {
                    menu.menu_font_scale = ui_scale_step(
                        menu.menu_font_scale, nav == 3 ? -1 : 1);
                }
                break;
            case MenuScreen::Controls:
                if (sel < ACT_COUNT) {
                    if (nav == 5) {
                        menu.rebind_action = sel;
                    }
                } else if (sel == ACT_COUNT) {
                    // Analog stick deadzone: left/right or confirm adjusts it.
                    if (nav == 3) {
                        menu.deadzone =
                            clamp_pad_deadzone(menu.deadzone -
                                               kPadDeadzoneStep);
                    } else if (nav == 4 || nav == 5) {
                        menu.deadzone =
                            clamp_pad_deadzone(menu.deadzone +
                                               kPadDeadzoneStep);
                    }
                } else if (sel == ACT_COUNT + 1) {
                    if (nav == 5) {
                        reset_bindings(bindings);
                        menu.deadzone = kPadDeadzoneDefault;
                    }
                } else if (nav == 5) {
                    menu.screen = MenuScreen::Options;
                }
                break;
            case MenuScreen::Cheats:
                if (nav == 3 || nav == 4) {
                    if (sel == 0) {
                        engine.set_invincible(!engine.invincible());
                    } else if (sel == 1) {
                        engine.set_debug_fly(
                            (engine.debug_fly() + 3 + (nav == 3 ? -1 : 1)) % 3);
                    } else if (sel == 2) {
                        engine.set_super_jump(
                            (engine.super_jump() + 16 +
                             (nav == 3 ? -1 : 1)) % 16);
                    }
                    break;
                }
                if (nav != 5) {
                    break;
                }
                if (sel == 0) {
                    engine.set_invincible(!engine.invincible());
                } else if (sel == 1) {
                    engine.set_debug_fly((engine.debug_fly() + 1) % 3);
                } else if (sel == 2) {
                    engine.set_super_jump((engine.super_jump() + 16 +
                                           (nav == 3 ? -1 : 1)) % 16);
                } else if (sel == 3) {
                    engine.add_item(2);  // knife
                } else if (sel == 4) {
                    engine.add_item(1);  // key
                } else if (sel == 5) {
                    engine.add_item(3);  // gem
                } else if (sel == 6) {
                    engine.add_item(8);  // spinning blade
                } else if (sel == 7) {
                    engine.debug_heal();
                } else if (sel >= 8 && sel <= 12) {
                    // 8 Jill, 9 frog, 10 bird, 11 spider, 12 fish.
                    static const int kItem[5] = {0, 4, 5, 6, 7};
                    engine.debug_morph(kItem[sel - 8]);
                } else if (sel == 13) {
                    // Same panel as F3, opened from the cheats list.
                    select.open = true;
                    select.game = 0;
                    for (size_t i = 0; i < games.size(); ++i) {
                        if (games[i].id == engine.game().id) {
                            select.game = static_cast<int>(i);
                            break;
                        }
                    }
                    select.board = 0;
                    const GameDef& cur =
                        games[static_cast<size_t>(select.game)];
                    for (int i = 0; i < cur.board_count(); ++i) {
                        if (engine.board_name() == cur.board(i)) {
                            select.board = i;
                            break;
                        }
                    }
                    menu.screen = MenuScreen::Closed;
                } else {
                    // Cheats now live under the in-game pause menu.
                    menu.screen = MenuScreen::Main;
                }
                break;
            case MenuScreen::SaveGame: {
                if (nav != 5) {
                    break;
                }
                if (sel >= engine.save_slots()) {
                    menu.screen = menu.save_return;
                    break;
                }
                std::string err;
                if (!engine.save_game(sel, err)) {
                    std::fprintf(stderr, "save: %s\n", err.c_str());
                } else {
                    menu.screen = menu.save_return;
                }
                break;
            }
            case MenuScreen::LoadGame: {
                const int count = static_cast<int>(games.size());
                if (nav == 3 || nav == 4) {
                    int idx = menu.load_game_index;
                    if (idx < 0 || idx >= count) idx = 0;
                    idx = (idx + (nav == 3 ? count - 1 : 1)) % count;
                    ensure_load_labels(menu, games, idx);
                    menu.save_sel = 0;
                    break;
                }
                if (nav != 5) {
                    break;
                }
                const int slots = static_cast<int>(menu.load_labels.size());
                if (sel == 0) {
                    break;  // episode row: use Left/Right to change it
                }
                if (sel > slots) {
                    menu.screen = menu.save_return;
                    break;
                }
                const int idx = menu.load_game_index;
                if (idx < 0 || idx >= count) {
                    break;
                }
                const int slot = sel - 1;
                if (engine.game().id != games[static_cast<size_t>(idx)].id) {
                    if (!start_game(engine, games, idx, menu.hud_frame,
                                    menu.menu_frame)) {
                        break;
                    }
                }
                std::string err;
                if (!engine.load_game(slot, err)) {
                    std::fprintf(stderr, "restore: %s\n", err.c_str());
                } else {
                    game_started = true;
                    menu.screen = MenuScreen::Closed;
                }
                break;
            }
            case MenuScreen::EditorSelect: {
                if (nav != 5) {
                    break;
                }
                if (sel >= static_cast<int>(games.size())) {
                    menu.screen = MenuScreen::Main;
                    menu.main_sel = 7;
                    break;
                }
                menu.editor_game = sel;
                menu.editor_board_sel = 0;
                menu.screen = MenuScreen::EditorBoards;
                break;
            }
            case MenuScreen::EditorBoards: {
                if (nav != 5) {
                    break;
                }
                const bool valid_game =
                    menu.editor_game >= 0 &&
                    menu.editor_game < static_cast<int>(games.size());
                const GameDef* eg = valid_game
                                        ? &games[static_cast<size_t>(menu.editor_game)]
                                        : nullptr;
                if (!eg) {
                    menu.screen = MenuScreen::EditorSelect;
                    break;
                }
                const int boards = eg->board_count();
                const std::vector<CustomLevelEntry> custom =
                    custom_levels(games, menu.editor_game);
                const int custom_first =
                    boards + 3;  // NEW LEVEL + two NEW MAP rows
                const int dialog_row = custom_first +
                                       static_cast<int>(custom.size());
                const int back_row = dialog_row + 1;
                if (sel > back_row) {
                    break;
                }
                if (sel == back_row) {  // BACK
                    menu.screen = MenuScreen::EditorSelect;
                    break;
                }
                const bool dialog_editor_row = sel == dialog_row;
                const bool custom_row = sel >= custom_first &&
                                        !dialog_editor_row;
                const bool making_new = sel == boards;
                const bool making_board_map = sel == boards + 1;
                const bool making_overworld = sel == boards + 2;
                const bool making_map = making_board_map || making_overworld;
                const LevelEditor::MapStyle style =
                    making_overworld ? LevelEditor::MapStyle::Overworld
                    : making_board_map ? LevelEditor::MapStyle::Board
                                       : LevelEditor::MapStyle::None;
                std::string template_board;
                if (making_new || making_map || custom_row ||
                    dialog_editor_row) {
                    if (boards > 0) {
                        template_board = eg->board(0);
                    }
                    if (template_board.empty()) {
                        template_board = eg->first_board;
                    }
                } else if (sel >= 0 && sel < boards) {
                    template_board = eg->board(sel);
                }
                if (template_board.empty()) {
                    break;
                }
                std::string err;
                if (!start_game(engine, games, menu.editor_game, menu.hud_frame,
                                menu.menu_frame, template_board)) {
                    break;
                }
                bool opened = false;
                if (custom_row) {
                    const CustomLevelEntry& c =
                        custom[static_cast<size_t>(sel - custom_first)];
                    opened = editor.open_path(engine, c.path, c.stem, err);
                } else {
                    opened = editor.open(engine, engine.board_name(), err);
                }
                if (!opened) {
                    std::fprintf(stderr, "editor: %s\n", err.c_str());
                    menu.screen = MenuScreen::EditorBoards;
                    break;
                }
                if ((making_new || making_map) &&
                    !editor.new_level(engine, err, style)) {
                    std::fprintf(stderr, "editor: new level: %s\n", err.c_str());
                    editor.close();
                    menu.screen = MenuScreen::EditorBoards;
                    break;
                }
                if (dialog_editor_row) {
                    editor.open_dialog_editor();
                }
#if defined(JILL_PS4) || defined(JILL_XBOX) || defined(JILL_PSP)
                // Pad-only consoles have no pointer; keep the board full-size.
                editor.set_touch_controls(false);
#else
                // Vita/Android touchscreens and desktop mouse users both get
                // the on-screen toolbar, unless the pad-only option is on.
                editor.set_touch_controls(g_touch_enabled);
#endif
                set_editor_viewport(true);
                SDL_ShowCursor(SDL_ENABLE);
                SDL_CaptureMouse(SDL_FALSE);
                game_started = false;
                menu.screen = MenuScreen::Closed;
                break;
            }
            case MenuScreen::HighScores: {
                const int count = static_cast<int>(games.size());
                if (nav == 3 || nav == 4) {
                    int idx = menu.hi_game;
                    if (idx < 0 || idx >= count) idx = 0;
                    idx = (idx + (nav == 3 ? count - 1 : 1)) % count;
                    ensure_hiscores(menu, games, idx);
                    menu.hi_sel = 0;
                    break;
                }
                if (nav == 5 &&
                    sel >= static_cast<int>(items.size()) - 1) {
                    menu.screen = MenuScreen::Main;
                }
                break;
            }
            case MenuScreen::Enhancements:
                if (nav == 5 && sel >= static_cast<int>(items.size()) - 1) {
                    menu.screen = MenuScreen::Options;
                } else {
                    toggle_option(nav == 3 ? -1 : 1);
                }
                break;
            default:
                break;
        }
    };

    jill_paths::trace("startup: entering main loop");
    PerfStats perf;
    uint64_t perf_last_frame = SDL_GetPerformanceCounter();
    uint64_t perf_log_at = perf_last_frame;
#if defined(JILL_XBOX) || defined(JILL_PSP) || defined(JILL_VITA)
    // Consoles always collect: the periodic perf line in jill.log is the only
    // feedback when someone reports "it is slow" from a device.
    const bool perf_timing_always = true;
#else
    const bool perf_timing_always = false;
#endif
    bool perf_timing = perf_timing_always || opt.debug;
#ifdef JILL_XBOX
    // Absolute presentation deadline (see the pacer at the end of the loop).
    double next_present = 0.0;
#endif
    while (running) {
        const uint64_t frame_start = SDL_GetPerformanceCounter();
        // HUD > PERF / --perf-overlay works on every build, not just consoles.
        perf_timing = perf_timing_always || opt.debug || video.perf_overlay;
        if (video.fps_counter) {
            const double dt = static_cast<double>(frame_start - fps_last) / freq;
            if (dt > 0.0001) {
                const double inst = 1.0 / dt;
                fps_display = fps_display <= 0.0 ? inst
                                                 : fps_display * 0.9 +
                                                       inst * 0.1;
            }
        }
        fps_last = frame_start;
        if (perf_timing) {
            const double dt =
                static_cast<double>(frame_start - perf_last_frame) / freq;
            if (dt > 0.0001) {
                perf.fps = perf_ema(perf.fps, 1.0 / dt);
                perf.frame_ms = perf_ema(perf.frame_ms, dt * 1000.0);
            }
            perf_last_frame = frame_start;
        }
#ifdef JILL_PS4
        {
            Ps4PadState pad_now;
            ps4_pad_poll(pad_now);
            ps4_pad_emit(g_ps4_pad, pad_now);
            g_ps4_pad = pad_now;
        }
#endif
#ifdef JILL_PSP
        {
            const PspPadState pad_prev = g_psp_pad;
            psp_pad_poll(g_psp_pad);
            if (g_psp_pad.home && !pad_prev.home) {
                // Let the PSP system show its "do you want to quit" dialog.
                jill_paths::trace("psp: HOME pressed, exiting to XMB");
                sceKernelExitGame();
            }
            psp_pad_emit(pad_prev, g_psp_pad);
            psp_pad_repeat(pad_prev, editor.active() && !editor.playtest());
            if (editor.active() && !editor.playtest()) {
                // The editor has no analogue event path; feed the stick as
                // repeated cursor steps (D-pad uses the event switch above).
                static Uint32 last_analog = 0;
                const Uint32 now_tick = SDL_GetTicks();
                if (now_tick - last_analog >= 70 &&
                    !g_psp_pad.up && !g_psp_pad.down && !g_psp_pad.left &&
                    !g_psp_pad.right) {
                    last_analog = now_tick;
                    constexpr float kStickDeadzone = 0.4f;
                    if (g_psp_pad.stick_y < -kStickDeadzone) {
                        editor.handle_key(LevelEditor::Key::Up, engine);
                    } else if (g_psp_pad.stick_y > kStickDeadzone) {
                        editor.handle_key(LevelEditor::Key::Down, engine);
                    }
                    if (g_psp_pad.stick_x < -kStickDeadzone) {
                        editor.handle_key(LevelEditor::Key::Left, engine);
                    } else if (g_psp_pad.stick_x > kStickDeadzone) {
                        editor.handle_key(LevelEditor::Key::Right, engine);
                    }
                }
            }
            // Drive menu navigation directly from the raw pad.  SDL's injected
            // controller events remain for the editor / text entry / pages.
            if (!editor.active() && !score_entry.active &&
                !engine.text_page_open() &&
                menu.screen != MenuScreen::Noisemaker) {
                auto nav_edge = [&](bool now, bool prev, int nav) {
                    if (now && !prev) {
                        menu_nav(nav);
                    }
                };
                nav_edge(g_psp_pad.up, pad_prev.up, 1);
                nav_edge(g_psp_pad.down, pad_prev.down, 2);
                nav_edge(g_psp_pad.left, pad_prev.left, 3);
                nav_edge(g_psp_pad.right, pad_prev.right, 4);
                nav_edge(g_psp_pad.cross, pad_prev.cross, 5);
                nav_edge(g_psp_pad.circle, pad_prev.circle, 6);
                if (g_psp_pad.start && !pad_prev.start) {
                    if (select.open) {
                        menu_nav(6);
                    } else if (!menu_open(menu)) {
                        menu.screen = MenuScreen::Main;
                        menu.main_sel = 0;
                    } else if (game_started) {
                        menu_nav(6);  // resume
                    }
                }
                if (g_psp_pad.select && !pad_prev.select && game_started &&
                    !menu_open(menu) && !select.open && !ending.active) {
                    engine.set_minimap(!engine.minimap());
                }
            }
        }
#endif
        auto leave_editor = [&]() {
            set_editor_viewport(false);
            SDL_CaptureMouse(SDL_FALSE);
            SDL_ShowCursor(SDL_ENABLE);
            if (screen) {
                screen->set_mouse_grab(false);
            }
            editor_mouse_grabbed = false;
            menu.screen = MenuScreen::Main;
            menu.main_sel = 7;
            game_started = false;
            front_end_music();
        };
        if (score_entry.active != hiscore_text_active) {
            hiscore_text_active = score_entry.active;
            if (hiscore_text_active) {
                if (textkey::controller_only()) {
                    score_keyboard.open(&score_entry.name, 9);
                } else {
#ifdef JILL_VITA
                    // SDL video is off on Vita; the IME is only a fallback.
                    vita_ime::start("");
#else
                    // Native text entry: Android soft keyboard / desktop text
                    // input arrives as SDL_TEXTINPUT.
                    SDL_StartTextInput();
                    reset_held_keys();
#endif
                }
            } else {
                score_keyboard.close();
                if (!textkey::controller_only()) {
#ifdef JILL_VITA
                    vita_ime::close();
#else
                    SDL_StopTextInput();
                    reset_held_keys();
#endif
                }
            }
        }
        {
            const bool want_editor_text =
                editor.active() && !editor.playtest() &&
                editor.text_input_active();
            if (want_editor_text != editor_text_active) {
                editor_text_active = want_editor_text;
                if (editor_text_active) {
                    if (textkey::controller_only()) {
                        // The editor prompt draws its own D-pad keyboard.
                    } else {
#ifdef JILL_VITA
                        vita_ime::start("");
#else
                        SDL_StartTextInput();
                        reset_held_keys();
#endif
                    }
                } else {
                    if (!textkey::controller_only()) {
#ifdef JILL_VITA
                        vita_ime::close();
#else
                        SDL_StopTextInput();
                        reset_held_keys();
#endif
                    }
                }
            }
        }
#ifdef JILL_VITA
        if (score_entry.active || editor.text_input_active()) {
            std::string ime_text;
            int ime_result = 0;
            if (vita_ime::poll(ime_text, ime_result)) {
                if (ime_result == 1) {
                    if (!ime_text.empty()) {
                        SDL_Event text_event{};
                        text_event.type = SDL_TEXTINPUT;
                        std::snprintf(text_event.text.text,
                                      sizeof(text_event.text.text), "%s",
                                      ime_text.c_str());
                        SDL_PushEvent(&text_event);
                    }
                    SDL_Event key_event{};
                    key_event.type = SDL_KEYDOWN;
                    key_event.key.keysym.scancode = SDL_SCANCODE_RETURN;
                    key_event.key.keysym.sym = SDLK_RETURN;
                    SDL_PushEvent(&key_event);
                } else {
                    SDL_Event key_event{};
                    key_event.type = SDL_KEYDOWN;
                    key_event.key.keysym.scancode = SDL_SCANCODE_ESCAPE;
                    key_event.key.keysym.sym = SDLK_ESCAPE;
                    SDL_PushEvent(&key_event);
                }
            }
        }
#endif
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_KEYDOWN || ev.type == SDL_CONTROLLERBUTTONDOWN ||
                ev.type == SDL_FINGERDOWN || ev.type == SDL_MOUSEBUTTONDOWN) {
                last_input_at = SDL_GetPerformanceCounter();
                lag_pending = true;
            }
            if (editor.active() && !editor.playtest() &&
                editor.touch_controls() &&
                (ev.type == SDL_FINGERDOWN ||
                 ev.type == SDL_FINGERMOTION || ev.type == SDL_FINGERUP)) {
#ifdef JILL_ANDROID
                // The editor takes these events, but the gameplay tracker still
                // has to see the ups: otherwise the finger that opened the
                // editor stays "held" and the pad comes back stuck (the D-pad
                // down arrow scrolling the editor / kneeling in a playtest).
                touch::handle_event(ev);
#endif
                int tx = 0;
                int ty = 0;
                if (screen && screen->touch_to_frame(ev.tfinger.x, ev.tfinger.y,
                                                     tx, ty)) {
                    if (ev.type == SDL_FINGERDOWN) {
                        editor.touch_down(tx, ty, engine);
                    } else if (ev.type == SDL_FINGERMOTION) {
                        editor.touch_move(tx, ty, engine);
                    } else {
                        editor.touch_up(engine);
                    }
                } else if (ev.type == SDL_FINGERUP) {
                    editor.touch_up(engine);
                }
                if (!editor.active()) {
                    leave_editor();
                }
                continue;
            }
#ifdef JILL_ANDROID
            if (g_touch_enabled &&
                (ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERMOTION ||
                 ev.type == SDL_FINGERUP)) {
                touch::handle_event(ev);
                continue;
            }
#endif
#ifdef JILL_ANDROID
            if (touch_layout_open && ev.type != SDL_QUIT) {
                // The layout editor is modal: fingers move the buttons and
                // Esc/Enter/pad A/B leaves and saves.
                if (ev.type == SDL_KEYDOWN &&
                    (ev.key.keysym.scancode == SDL_SCANCODE_ESCAPE ||
                     ev.key.keysym.scancode == SDL_SCANCODE_AC_BACK ||
                     ev.key.keysym.scancode == SDL_SCANCODE_RETURN ||
                     ev.key.keysym.scancode == SDL_SCANCODE_KP_ENTER)) {
                    finish_touch_layout();
                } else if (ev.type == SDL_CONTROLLERBUTTONDOWN &&
                           (ev.cbutton.button == SDL_CONTROLLER_BUTTON_A ||
                            ev.cbutton.button == SDL_CONTROLLER_BUTTON_B ||
                            ev.cbutton.button ==
                                SDL_CONTROLLER_BUTTON_START)) {
                    finish_touch_layout();
                }
                continue;
            }
#endif
            if (ev.type == SDL_QUIT) {
                running = false;
            } else if (ev.type == SDL_APP_WILLENTERBACKGROUND ||
                       ev.type == SDL_APP_DIDENTERBACKGROUND ||
                       ev.type == SDL_APP_WILLENTERFOREGROUND ||
                       ev.type == SDL_APP_DIDENTERFOREGROUND ||
                       ev.type == SDL_APP_TERMINATING) {
                // The OS may stop delivering key/touch ups while the app is
                // away; forget the latched state so the pad is not stuck when
                // it returns.
                reset_held_keys();
#ifdef JILL_ANDROID
                touch_release_pending = true;
#endif
            } else if (editor.active() && !editor.playtest()) {
                if (editor.text_input_active()) {
                    if (ev.type == SDL_TEXTINPUT) {
                        editor.text_input_text(ev.text.text);
                    } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                        const SDL_Scancode sc = ev.key.keysym.scancode;
                        if (sc == SDL_SCANCODE_ESCAPE) {
                            editor.text_input_cancel();
                        } else if (sc == SDL_SCANCODE_RETURN ||
                                   sc == SDL_SCANCODE_KP_ENTER) {
                            editor.text_input_commit(engine);
                        } else if (sc == SDL_SCANCODE_BACKSPACE ||
                                   sc == SDL_SCANCODE_DELETE) {
                            editor.text_input_backspace();
                        }
                    }
                    if (ev.type == SDL_TEXTINPUT || ev.type == SDL_KEYDOWN ||
                        ev.type == SDL_KEYUP) {
                        continue;
                    }
                }
                bool consumed = true;
                const SDL_Scancode edit_sc =
                    ev.type == SDL_KEYDOWN ? ev.key.keysym.scancode
                                           : SDL_SCANCODE_UNKNOWN;
                const bool edit_arrow =
                    edit_sc == SDL_SCANCODE_UP ||
                    edit_sc == SDL_SCANCODE_DOWN ||
                    edit_sc == SDL_SCANCODE_LEFT ||
                    edit_sc == SDL_SCANCODE_RIGHT;
                if (ev.type == SDL_KEYDOWN &&
                    (!ev.key.repeat || edit_arrow)) {
                    LevelEditor::Key key = LevelEditor::Key::None;
                    switch (ev.key.keysym.scancode) {
                        case SDL_SCANCODE_ESCAPE:
                            key = LevelEditor::Key::Escape;
                            break;
                        case SDL_SCANCODE_UP:
                            key = LevelEditor::Key::Up;
                            break;
                        case SDL_SCANCODE_DOWN:
                            key = LevelEditor::Key::Down;
                            break;
                        case SDL_SCANCODE_LEFT:
                            key = LevelEditor::Key::Left;
                            break;
                        case SDL_SCANCODE_RIGHT:
                            key = LevelEditor::Key::Right;
                            break;
                        case SDL_SCANCODE_1:
                        case SDL_SCANCODE_KP_1:
                            key = LevelEditor::Key::ModeTile;
                            break;
                        case SDL_SCANCODE_2:
                        case SDL_SCANCODE_KP_2:
                            key = LevelEditor::Key::ModeObject;
                            break;
                        case SDL_SCANCODE_3:
                        case SDL_SCANCODE_KP_3:
                            key = LevelEditor::Key::ModeSelect;
                            break;
                        case SDL_SCANCODE_4:
                        case SDL_SCANCODE_KP_4:
                            key = LevelEditor::Key::ModeRegion;
                            break;
                        case SDL_SCANCODE_T:
                            key = LevelEditor::Key::TilePalette;
                            break;
                        case SDL_SCANCODE_E:
                        case SDL_SCANCODE_TAB:
                            key = LevelEditor::Key::ObjectPalette;
                            break;
                        case SDL_SCANCODE_H:
                        case SDL_SCANCODE_F1:
                            key = LevelEditor::Key::Help;
                            break;
                        case SDL_SCANCODE_G:
                            key = (ev.key.keysym.mod & KMOD_SHIFT) != 0
                                      ? LevelEditor::Key::Grid
                                      : LevelEditor::Key::GridSize;
                            break;
                        case SDL_SCANCODE_B:
                            key = LevelEditor::Key::GridSize;
                            break;
                        case SDL_SCANCODE_F7:
                            key = LevelEditor::Key::ResizeMode;
                            break;
                        case SDL_SCANCODE_N:
                            key = LevelEditor::Key::Minimap;
                            break;
                        case SDL_SCANCODE_M:
                            key = LevelEditor::Key::PaintMode;
                            break;
                        case SDL_SCANCODE_F6:
                            key = LevelEditor::Key::PaintMode;
                            break;
                        case SDL_SCANCODE_Z:
                            key = LevelEditor::Key::Undo;
                            break;
                        case SDL_SCANCODE_Y:
                            key = LevelEditor::Key::Redo;
                            break;
                        case SDL_SCANCODE_C:
                            key = LevelEditor::Key::Copy;
                            break;
                        case SDL_SCANCODE_V:
                            key = LevelEditor::Key::Paste;
                            break;
                        case SDL_SCANCODE_F10:
                            key = LevelEditor::Key::ExportRegion;
                            break;
                        case SDL_SCANCODE_F11:
                            key = LevelEditor::Key::ImportRegion;
                            break;
                        case SDL_SCANCODE_O:
                            key = LevelEditor::Key::ObjectProps;
                            break;
                        case SDL_SCANCODE_R:
                            key = LevelEditor::Key::Presets;
                            break;
                        case SDL_SCANCODE_F2:
                            key = LevelEditor::Key::Save;
                            break;
                        case SDL_SCANCODE_F3:
                            key = LevelEditor::Key::SaveAs;
                            break;
                        case SDL_SCANCODE_F4:
                            key = LevelEditor::Key::LoadPick;
                            break;
                        case SDL_SCANCODE_F5:
                            key = LevelEditor::Key::Playtest;
                            break;
                        case SDL_SCANCODE_F9:
                            key = LevelEditor::Key::LoadSaved;
                            break;
                        case SDL_SCANCODE_I:
                            key = LevelEditor::Key::Info;
                            break;
                        case SDL_SCANCODE_PAGEUP:
                        case SDL_SCANCODE_LEFTBRACKET:
                            key = LevelEditor::Key::PageUp;
                            break;
                        case SDL_SCANCODE_PAGEDOWN:
                        case SDL_SCANCODE_RIGHTBRACKET:
                            key = LevelEditor::Key::PageDown;
                            break;
                        case SDL_SCANCODE_RETURN:
                        case SDL_SCANCODE_KP_ENTER:
                        case SDL_SCANCODE_SPACE:
                        case SDL_SCANCODE_KP_5:
                            key = LevelEditor::Key::Confirm;
                            break;
                        case SDL_SCANCODE_BACKSPACE:
                        case SDL_SCANCODE_DELETE:
                            key = LevelEditor::Key::Erase;
                            break;
                        case SDL_SCANCODE_P:
                            key = LevelEditor::Key::Pick;
                            break;
                        default:
                            break;
                    }
                    if (key != LevelEditor::Key::None &&
                        editor.handle_key(key, engine)) {
                        leave_editor();
                    }
                    if (key == LevelEditor::Key::Playtest &&
                        editor.playtest()) {
                        playtest_hold_at = SDL_GetTicks();
                        playtest_hold_armed = true;
                    }
                } else if (ev.type == SDL_MOUSEMOTION) {
                    int fx = 0;
                    int fy = 0;
                    if (screen && screen->window_to_frame(
                                      ev.motion.x, ev.motion.y, fx, fy)) {
                        editor.set_mouse(fx, fy, engine);
                    }
                } else if (ev.type == SDL_MOUSEBUTTONDOWN ||
                           ev.type == SDL_MOUSEBUTTONUP) {
                    int fx = 0;
                    int fy = 0;
                    const bool inside =
                        screen &&
                        screen->window_to_frame(ev.button.x, ev.button.y, fx,
                                                fy);
                    const bool down = ev.type == SDL_MOUSEBUTTONDOWN;
                    if (down) {
                        if (inside) {
                            SDL_CaptureMouse(SDL_TRUE);
                        }
                    } else {
                        SDL_CaptureMouse(SDL_FALSE);
                    }
                    if (inside) {
                        const bool bar_press =
                            down && ev.button.button == 1 &&
                            editor.touch_controls() &&
                            fy >= editor.touch_bar_top();
                        if (bar_press) {
                            // Desktop mouse users get the same toolbar taps as
                            // the Vita/Android touchscreen.
                            editor.touch_down(fx, fy, engine);
                            editor_bar_press = true;
                        } else if (!down && editor_bar_press) {
                            editor.touch_up(engine);
                            editor_bar_press = false;
                        } else {
                            const Uint16 mod = SDL_GetModState();
                            editor.mouse_button(
                                ev.button.button, down, fx, fy,
                                (mod & KMOD_SHIFT) != 0,
                                (mod & KMOD_CTRL) != 0,
                                (mod & (KMOD_ALT | KMOD_GUI)) != 0, engine);
                            if (down) {
                                editor_bar_press = false;
                            }
                        }
                        if (!editor.active()) {
                            leave_editor();
                        }
                    } else if (!down) {
                        // The button was released outside the visible frame:
                        // stop dragging/painting without painting at (0,0).
                        if (editor_bar_press) {
                            editor.touch_up(engine);
                            editor_bar_press = false;
                        }
                        editor.release_mouse();
                    }
                } else if (ev.type == SDL_WINDOWEVENT) {
                    if (ev.window.event == SDL_WINDOWEVENT_LEAVE ||
                        ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                        editor.release_mouse();
                        SDL_CaptureMouse(SDL_FALSE);
                    }
                    if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                        if (screen) {
                            screen->set_mouse_grab(false);
                        }
                        editor_mouse_grabbed = false;
                    }
                    // Focus/hide transitions are where a key-up gets lost; the
                    // latched key would otherwise keep the D-pad direction
                    // held (kneel in game, auto-repeat pan in the editor).
                    if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                        ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                        ev.window.event == SDL_WINDOWEVENT_LEAVE ||
                        ev.window.event == SDL_WINDOWEVENT_HIDDEN ||
                        ev.window.event == SDL_WINDOWEVENT_MINIMIZED ||
                        ev.window.event == SDL_WINDOWEVENT_RESTORED) {
                        reset_held_keys();
                    }
#ifdef JILL_ANDROID
                    // Hiding/minimising or losing focus can drop the pending
                    // SDL_FINGERUP events, which used to leave the on-screen
                    // pad held down after returning to the game.
                    if (ev.window.event == SDL_WINDOWEVENT_LEAVE ||
                        ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                        ev.window.event == SDL_WINDOWEVENT_HIDDEN ||
                        ev.window.event == SDL_WINDOWEVENT_MINIMIZED ||
                        ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                        touch_release_pending = true;
                    }
#endif
                } else if (ev.type == SDL_MOUSEWHEEL) {
                    editor.wheel(ev.wheel.y,
                                 (SDL_GetModState() & KMOD_SHIFT) != 0);
                } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                    const int b = ev.cbutton.button;
                    // Text entry is a grid driven by the D-pad; A presses the
                    // highlighted key and B cancels the prompt.
                    if (editor.text_input_active()) {
                        LevelEditor::Key key = LevelEditor::Key::None;
                        switch (b) {
                            case SDL_CONTROLLER_BUTTON_DPAD_UP:
                                key = LevelEditor::Key::Up;
                                break;
                            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                                key = LevelEditor::Key::Down;
                                break;
                            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                                key = LevelEditor::Key::Left;
                                break;
                            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                                key = LevelEditor::Key::Right;
                                break;
                            case SDL_CONTROLLER_BUTTON_A:
                                key = LevelEditor::Key::Confirm;
                                break;
                            case SDL_CONTROLLER_BUTTON_B:
                                key = LevelEditor::Key::Escape;
                                break;
                            case SDL_CONTROLLER_BUTTON_Y:
                                editor.text_input_backspace();
                                continue;
                            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
                                editor.text_input_cursor(-1);
                                continue;
                            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                                editor.text_input_cursor(1);
                                continue;
                            default:
                                break;
                        }
                        if (key != LevelEditor::Key::None) {
                            editor.handle_key(key, engine);
                        }
                        continue;
                    }
                    // The polled pad path below drives D-pad/stick editor
                    // navigation (with key repeat) through editor.navigate()
                    // whenever this build has live pad state to poll: an SDL
                    // GameController, or the PS4 native pad.  Feeding the
                    // same press through handle_key as well stepped twice
                    // per press, so menu rows were skipped on a 360 pad.
                    // The PSP build has no polled D-pad, so its synthetic
                    // controller events still drive the editor directly.
                    bool poll_drives_dirs = false;
#if defined(JILL_PS4)
                    poll_drives_dirs = true;
#elif !defined(JILL_PSP)
                    poll_drives_dirs = controller != nullptr;
#endif
                    LevelEditor::Key key = LevelEditor::Key::None;
                    switch (b) {
                        case SDL_CONTROLLER_BUTTON_DPAD_UP:
                            key = poll_drives_dirs ? LevelEditor::Key::None
                                                   : LevelEditor::Key::Up;
                            break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                            key = poll_drives_dirs ? LevelEditor::Key::None
                                                   : LevelEditor::Key::Down;
                            break;
                        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                            key = poll_drives_dirs ? LevelEditor::Key::None
                                                   : LevelEditor::Key::Left;
                            break;
                        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                            key = poll_drives_dirs ? LevelEditor::Key::None
                                                   : LevelEditor::Key::Right;
                            break;
                        case SDL_CONTROLLER_BUTTON_A:
                            key = LevelEditor::Key::Confirm;
                            break;
                        case SDL_CONTROLLER_BUTTON_X:
                            key = LevelEditor::Key::Erase;
                            break;
                        case SDL_CONTROLLER_BUTTON_Y:
                            key = LevelEditor::Key::Palette;
                            break;
                        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
                            key = LevelEditor::Key::ModePrev;
                            break;
                        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                            key = LevelEditor::Key::ModeNext;
                            break;
                        case SDL_CONTROLLER_BUTTON_LEFTSTICK:
                            key = LevelEditor::Key::Pick;
                            break;
                        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
                            key = LevelEditor::Key::PaintMode;
                            break;
                        case SDL_CONTROLLER_BUTTON_BACK:
                            key = LevelEditor::Key::Playtest;
                            break;
                        case SDL_CONTROLLER_BUTTON_START:
                            key = LevelEditor::Key::Menu;
                            break;
                        case SDL_CONTROLLER_BUTTON_B:
                            // L1+B cycles the cursor grid on gamepads (B on PC).
                            // B alone still opens properties or closes a panel.
#ifdef JILL_PSP
                            if (g_psp_pad.l1) {
                                key = LevelEditor::Key::GridSize;
#else
                            if (controller && SDL_GameControllerGetButton(
                                                   controller,
                                                   SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) {
                                key = LevelEditor::Key::GridSize;
#endif
                            } else {
                                key = editor.overlay_open()
                                          ? LevelEditor::Key::Escape
                                          : LevelEditor::Key::ObjectProps;
                            }
                            break;
                        default:
                            break;
                    }
                    if (key != LevelEditor::Key::None &&
                        editor.handle_key(key, engine)) {
                        leave_editor();
                    }
                    if (key == LevelEditor::Key::Playtest &&
                        editor.playtest()) {
                        playtest_hold_at = SDL_GetTicks();
                        playtest_hold_armed = true;
                    }
                } else if (ev.type == SDL_JOYBUTTONDOWN && !controller &&
                           joystick) {
                    // Raw-joystick fallback (a pad SDL has no GameController
                    // mapping for): the polled path already drives D-pad/hat
                    // and stick navigation, but buttons only arrive here.
                    // Standard layout: 0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB,
                    // 6 Back, 7 Start, 8 L3, 9 R3.
                    LevelEditor::Key key = LevelEditor::Key::None;
                    if (editor.text_input_active()) {
                        if (ev.jbutton.button == 0) {
                            key = LevelEditor::Key::Confirm;
                        } else if (ev.jbutton.button == 1) {
                            key = LevelEditor::Key::Escape;
                        }
                    } else {
                        switch (ev.jbutton.button) {
                            case 0:
                                key = LevelEditor::Key::Confirm;
                                break;
                            case 1:
                                key = SDL_JoystickGetButton(joystick, 4)
                                          ? LevelEditor::Key::GridSize
                                          : (editor.overlay_open()
                                                 ? LevelEditor::Key::Escape
                                                 : LevelEditor::Key::ObjectProps);
                                break;
                            case 2:
                                key = LevelEditor::Key::Erase;
                                break;
                            case 3:
                                key = LevelEditor::Key::Palette;
                                break;
                            case 4:
                                key = LevelEditor::Key::ModePrev;
                                break;
                            case 5:
                                key = LevelEditor::Key::ModeNext;
                                break;
                            case 6:
                                key = LevelEditor::Key::Playtest;
                                break;
                            case 7:
                                key = LevelEditor::Key::Menu;
                                break;
                            case 8:
                                key = LevelEditor::Key::Pick;
                                break;
                            case 9:
                                key = LevelEditor::Key::PaintMode;
                                break;
                            default:
                                break;
                        }
                    }
                    if (key != LevelEditor::Key::None &&
                        editor.handle_key(key, engine)) {
                        leave_editor();
                    }
                    if (key == LevelEditor::Key::Playtest &&
                        editor.playtest()) {
                        playtest_hold_at = SDL_GetTicks();
                        playtest_hold_armed = true;
                    }
                } else if (ev.type == SDL_CONTROLLERDEVICEADDED ||
                           ev.type == SDL_CONTROLLERDEVICEREMOVED ||
                           ev.type == SDL_JOYDEVICEADDED ||
                           ev.type == SDL_JOYDEVICEREMOVED) {
                    consumed = false;
                }
                if (consumed) {
                    continue;
                }
            } else if (editor.active() && editor.playtest()) {
                bool consumed = false;
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                    const SDL_Scancode sc = ev.key.keysym.scancode;
                    if (sc == SDL_SCANCODE_F5) {
                        editor.handle_key(LevelEditor::Key::Playtest, engine);
                        consumed = true;
                    } else if (sc == SDL_SCANCODE_ESCAPE) {
                        editor.handle_key(LevelEditor::Key::Escape, engine);
                        consumed = true;
                    }
                } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                    const int b = ev.cbutton.button;
                    if (b == SDL_CONTROLLER_BUTTON_B ||
                        b == SDL_CONTROLLER_BUTTON_BACK ||
                        b == SDL_CONTROLLER_BUTTON_START) {
                        editor.handle_key(LevelEditor::Key::Escape, engine);
                        consumed = true;
                    }
                }
                if (consumed) {
                    continue;
                }
            } else if (score_entry.active &&
                       (ev.type == SDL_KEYDOWN || ev.type == SDL_TEXTINPUT ||
                        ev.type == SDL_CONTROLLERBUTTONDOWN)) {
                bool commit = false;
                bool use_default = false;
                bool cancel = false;
                auto append_name = [&](const char* text) {
                    for (const char* p = text; p != nullptr && *p != '\0';
                         ++p) {
                        if (score_entry.name.size() >= 9) {
                            break;
                        }
                        const unsigned char uc =
                            static_cast<unsigned char>(*p);
                        if (uc >= 32 && uc < 127) {
                            char c = static_cast<char>(uc);
                            if (c >= 'a' && c <= 'z') {
                                c = static_cast<char>(c - 'a' + 'A');
                            }
                            score_entry.name.push_back(c);
                        }
                    }
                };
                if (ev.type == SDL_TEXTINPUT) {
                    // Native text entry (Android soft keyboard, Vita IME,
                    // desktop text input).
                    append_name(ev.text.text);
                } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                    const SDL_Scancode sc = ev.key.keysym.scancode;
                    if (sc == SDL_SCANCODE_RETURN ||
                        sc == SDL_SCANCODE_KP_ENTER) {
                        commit = true;
                    } else if (sc == SDL_SCANCODE_ESCAPE) {
                        // Esc cancels the entry entirely: no score is written.
                        cancel = true;
                    } else if (sc == SDL_SCANCODE_BACKSPACE) {
                        if (!score_entry.name.empty()) {
                            score_entry.name.pop_back();
                        }
                    } else {
                        const SDL_Keycode k = ev.key.keysym.sym;
#ifdef JILL_VITA
                        // Vita physical keyboards report key events without a
                        // text event; the IME reports SDL_TEXTINPUT.
                        if (k >= 32 && k < 127) {
                            const char tmp[2] = {static_cast<char>(k), 0};
                            append_name(tmp);
                        }
#else
                        // Text-input platforms (desktop/Android) deliver the
                        // character through SDL_TEXTINPUT.
                        if (!SDL_IsTextInputActive() && k >= 32 && k < 127) {
                            const char tmp[2] = {static_cast<char>(k), 0};
                            append_name(tmp);
                        }
#endif
                    }
                } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                    const int b = ev.cbutton.button;
                    if (score_keyboard.active()) {
                        switch (b) {
                            case SDL_CONTROLLER_BUTTON_DPAD_UP:
                                score_keyboard.move(0, -1);
                                break;
                            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                                score_keyboard.move(0, 1);
                                break;
                            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                                score_keyboard.move(-1, 0);
                                break;
                            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                                score_keyboard.move(1, 0);
                                break;
                            case SDL_CONTROLLER_BUTTON_A:
                                if (score_keyboard.press()) {
                                    if (score_keyboard.cancelled()) {
                                        use_default = true;
                                    } else {
                                        commit = true;
                                    }
                                }
                                break;
                            case SDL_CONTROLLER_BUTTON_Y:
                                score_keyboard.backspace();
                                break;
                            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
                                score_keyboard.cursor_left();
                                break;
                            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                                score_keyboard.cursor_right();
                                break;
                            case SDL_CONTROLLER_BUTTON_START:
                                commit = true;
                                break;
                            case SDL_CONTROLLER_BUTTON_B:
                            case SDL_CONTROLLER_BUTTON_BACK:
                                cancel = true;  // pad cancel = keyboard Esc
                                break;
                            default:
                                break;
                        }
                    } else if (b == SDL_CONTROLLER_BUTTON_A ||
                               b == SDL_CONTROLLER_BUTTON_START) {
                        commit = true;
                    } else if (b == SDL_CONTROLLER_BUTTON_B ||
                               b == SDL_CONTROLLER_BUTTON_BACK) {
                        cancel = true;
                    }
                }
                if (commit || use_default || cancel) {
                    score_keyboard.close();
                    if (use_default) {
                        score_entry.name.clear();
                    }
                    const bool to_menu = score_entry.to_menu;
                    if (cancel) {
                        score_entry.active = false;
                    } else {
                        commit_hiscore_entry(score_entry, menu.hi_scores);
                    }
                    if (to_menu) {
                        menu.screen = MenuScreen::Main;
                        menu.main_sel = 0;
                        game_started = false;
                        front_end_music();
                    }
                }
                continue;
            } else if (ending.active &&
                       (ev.type == SDL_KEYDOWN ||
                        ev.type == SDL_MOUSEBUTTONDOWN ||
                        ev.type == SDL_CONTROLLERBUTTONDOWN)) {
                bool skip = false;
                if (ev.type == SDL_KEYDOWN) {
                    skip = ev.key.keysym.scancode == SDL_SCANCODE_ESCAPE;
                } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                    const int b = ev.cbutton.button;
                    skip = b == SDL_CONTROLLER_BUTTON_B ||
                           b == SDL_CONTROLLER_BUTTON_BACK;
                }
                const bool done = skip || advance_ending_viewer(ending);
                if (done) {
                    finish_ending();
                }
                continue;
            } else if (splash_active &&
                       (ev.type == SDL_KEYDOWN ||
                        ev.type == SDL_MOUSEBUTTONDOWN ||
                        ev.type == SDL_CONTROLLERBUTTONDOWN)) {
                splash_active = false;  // any input skips the publisher screen
            } else if (ev.type == SDL_CONTROLLERDEVICEADDED ||
                       ev.type == SDL_CONTROLLERDEVICEREMOVED ||
                       ev.type == SDL_JOYDEVICEADDED ||
                       ev.type == SDL_JOYDEVICEREMOVED) {
                // Re-scan so an XInput pad takes precedence over a raw pad and
                // unplugged devices are released.
                close_pads();
                open_pads();
            } else if (ev.type == SDL_CONTROLLERAXISMOTION &&
                       engine.text_page_open()) {
                const int dir = ev.caxis.value > 16000
                                    ? 1
                                    : (ev.caxis.value < -16000 ? -1 : 0);
                if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
                    if (dir != page_axis_y) {
                        page_axis_y = dir;
                        if (dir != 0) {
                            engine.scroll_text_page(dir * 2);
                        }
                    }
                }
            } else if (ev.type == SDL_JOYHATMOTION &&
                       engine.text_page_open()) {
                const Uint8 h = ev.jhat.value;
                if (h & SDL_HAT_UP) {
                    engine.scroll_text_page(-1);
                } else if (h & SDL_HAT_DOWN) {
                    engine.scroll_text_page(1);
                }
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                const int b = ev.cbutton.button;
                if (demo_active) {
                    // Any of the usual back/pause buttons leaves the demo;
                    // everything else belongs to the recorded script.
                    if (b == SDL_CONTROLLER_BUTTON_B ||
                        b == SDL_CONTROLLER_BUTTON_BACK ||
                        b == SDL_CONTROLLER_BUTTON_START) {
                        finish_demo();
                    }
                    continue;
                }
                if (menu.screen == MenuScreen::Noisemaker) {
                    if (b == SDL_CONTROLLER_BUTTON_B ||
                        b == SDL_CONTROLLER_BUTTON_BACK ||
                        b == SDL_CONTROLLER_BUTTON_START) {
                        restore_game_sfx();
                        noisemaker_engine.reset();
                        menu.screen = MenuScreen::Main;
                        menu.main_sel = 6;
                    } else if (b == SDL_CONTROLLER_BUTTON_A) {
                        const char ch = noisemaker_keyboard.selected_char();
                        const int slot =
                            ch != '\0' ? noisemaker_slot_char(ch) : 0;
                        if (slot > 0) {
                            music_player.play_sfx_sample(6, slot);
                        } else if (noisemaker_keyboard.selected_action() ==
                                   TextKeyboard::Action::Cancel) {
                            restore_game_sfx();
                            noisemaker_engine.reset();
                            menu.screen = MenuScreen::Main;
                            menu.main_sel = 6;
                        }
                    } else if (b == SDL_CONTROLLER_BUTTON_DPAD_UP) {
                        noisemaker_keyboard.move(0, -1);
                    } else if (b == SDL_CONTROLLER_BUTTON_DPAD_DOWN) {
                        noisemaker_keyboard.move(0, 1);
                    } else if (b == SDL_CONTROLLER_BUTTON_DPAD_LEFT) {
                        noisemaker_keyboard.move(-1, 0);
                    } else if (b == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
                        noisemaker_keyboard.move(1, 0);
                    }
                    continue;
                }
                if (engine.text_page_open()) {
                    switch (b) {
                        case SDL_CONTROLLER_BUTTON_DPAD_UP:
                            engine.scroll_text_page(-1);
                            break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                            engine.scroll_text_page(1);
                            break;
                        case SDL_CONTROLLER_BUTTON_A:
                        case SDL_CONTROLLER_BUTTON_B:
                        case SDL_CONTROLLER_BUTTON_START:
                        case SDL_CONTROLLER_BUTTON_BACK:
                            engine.close_text_page();
                            break;
                        default:
                            break;
                    }
                    continue;
                }
#ifdef JILL_PSP
                // Menu navigation is driven straight from sceCtrl edges in the
                // main loop (see psp_pad block); do not apply it a second time.
                if (!editor.active() && !score_entry.active &&
                    !engine.text_page_open() &&
                    menu.screen != MenuScreen::Noisemaker) {
                    continue;
                }
#endif
                if (menu_open(menu) && menu.rebind_action >= 0) {
                    bindings.pad[menu.rebind_action] = b;
                    menu.rebind_action = -1;
                } else {
                    int nav = 0;
                    switch (b) {
                        case SDL_CONTROLLER_BUTTON_DPAD_UP: nav = 1; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: nav = 2; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: nav = 3; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: nav = 4; break;
                        case SDL_CONTROLLER_BUTTON_A: nav = 5; break;
                        case SDL_CONTROLLER_BUTTON_B: nav = 6; break;
                        case SDL_CONTROLLER_BUTTON_START:
                            if (select.open) {
                                nav = 6;
                            } else if (!menu_open(menu)) {
                                // Start pauses into the main menu.
                                menu.screen = MenuScreen::Main;
                                menu.main_sel = 0;
                            } else if (game_started) {
                                nav = 6;  // resume
                            }
                            break;
                        case SDL_CONTROLLER_BUTTON_BACK:
                            // Select / touch pad: toggle the minimap in game.
                            if (game_started && !menu_open(menu) &&
                                !select.open && !ending.active) {
                                engine.set_minimap(!engine.minimap());
                            }
                            break;
                        default:
                            break;
                    }
                    if (nav != 0) {
                        menu_nav(nav);
                    }
                }
            } else if (ev.type == SDL_KEYDOWN) {
                const SDL_Scancode sc = ev.key.keysym.scancode;
                const bool repeating = ev.key.repeat;
                if (engine.text_page_open()) {
                    switch (sc) {
                        case SDL_SCANCODE_UP: engine.scroll_text_page(-1); break;
                        case SDL_SCANCODE_DOWN: engine.scroll_text_page(1); break;
                        case SDL_SCANCODE_PAGEUP:
                            engine.scroll_text_page(-8);
                            break;
                        case SDL_SCANCODE_PAGEDOWN:
                            engine.scroll_text_page(8);
                            break;
                        case SDL_SCANCODE_ESCAPE:
                        case SDL_SCANCODE_RETURN:
                        case SDL_SCANCODE_KP_ENTER:
                        case SDL_SCANCODE_F1:
                            if (!repeating) {
                                engine.close_text_page();
                            }
                            break;
                        default: break;
                    }
                    continue;
                }
                if (demo_active) {
                    if (repeating) {
                        continue;
                    }
                    // Esc/Enter leaves the demo; other keys are ignored so the
                    // recorded macro remains in charge of the inputs.
                    if (sc == SDL_SCANCODE_ESCAPE ||
                        sc == SDL_SCANCODE_RETURN ||
                        sc == SDL_SCANCODE_KP_ENTER) {
                        finish_demo();
                    }
                    continue;
                }
                if (menu.screen == MenuScreen::Noisemaker) {
                    if (repeating) {
                        continue;
                    }
                    if (sc == SDL_SCANCODE_ESCAPE) {
                        restore_game_sfx();
                        noisemaker_engine.reset();
                        menu.screen = MenuScreen::Main;
                        menu.main_sel = 6;
                    } else {
                        const int slot = noisemaker_slot(sc);
                        if (slot > 0) {
                            music_player.play_sfx_sample(6, slot);
                        }
                    }
                    continue;
                }
                if (menu_open(menu) && menu.rebind_action >= 0) {
                    if (repeating) {
                        continue;
                    }
                    if (sc == SDL_SCANCODE_ESCAPE) {
                        menu.rebind_action = -1;
                    } else {
                        bindings.key1[menu.rebind_action] = sc;
                        bindings.key2[menu.rebind_action] =
                            SDL_SCANCODE_UNKNOWN;
                        menu.rebind_action = -1;
                    }
                    continue;
                }
                int nav = 0;
                switch (sc) {
                    case SDL_SCANCODE_UP: nav = 1; break;
                    case SDL_SCANCODE_DOWN: nav = 2; break;
                    case SDL_SCANCODE_LEFT: nav = 3; break;
                    case SDL_SCANCODE_RIGHT: nav = 4; break;
                    case SDL_SCANCODE_RETURN:
                    case SDL_SCANCODE_KP_ENTER: nav = 5; break;
                    case SDL_SCANCODE_ESCAPE: nav = 6; break;
                    default: break;
                }
                if (nav != 0) {
                    // Arrow keys repeat for navigation; confirm/escape stay
                    // edge-triggered so one press does one action.
                    if (repeating && (nav == 5 || nav == 6)) {
                        continue;
                    }
                    if (nav == 6 && !menu_open(menu) && !select.open) {
                        menu.screen = MenuScreen::Main;  // Esc pauses
                        menu.main_sel = 0;
                    } else {
                        menu_nav(nav);
                    }
                    continue;
                }
                if (menu_open(menu)) {
                    continue;  // other keys do nothing while a menu is up
                }
                if (select.open) {
                    if (sc == SDL_SCANCODE_F3) {
                        select.open = false;
                    }
                    continue;
                }
                switch (sc) {
                    case SDL_SCANCODE_TAB:
                        engine.set_minimap(!engine.minimap());
                        std::printf("minimap: %s\n",
                                    engine.minimap() ? "on" : "off");
                        break;
                    case SDL_SCANCODE_F11:
                        video.mode = (video.mode == 0) ? 1 : 0;
                        apply_video();
                        break;
                    case SDL_SCANCODE_R:
                        // Original in-game RESTORE key (22AB jump table: R).
                        if ((ev.key.keysym.mod & KMOD_CTRL) != 0) {
                            std::string err;
                            if (!engine.load_board(engine.board_name(), err)) {
                                std::fprintf(stderr, "reload: %s\n", err.c_str());
                            }
                        } else if (game_started) {
                            int idx = game_index_for_id(games, engine.game().id);
                            if (idx < 0) idx = 0;
                            menu.save_return = MenuScreen::Closed;
                            menu.screen = MenuScreen::LoadGame;
                            menu.save_sel = 0;
                            menu.load_labels.clear();
                            ensure_load_labels(menu, games, idx);
                        }
                        break;
                    case SDL_SCANCODE_S:
                        // Original in-game SAVE key (22AB jump table: S).
                        if (game_started) {
                            menu.save_return = MenuScreen::Closed;
                            menu.screen = MenuScreen::SaveGame;
                            menu.save_sel = 0;
                        }
                        break;
                    case SDL_SCANCODE_F1:
                        // F1 help: the sampled-sound bank's page 1 is "How the
                        // Heck to Play" (the original's PRESS F1 FOR HELP).
                        if (engine.text_pages_available()) {
                            engine.show_text_page(1);
                        } else {
                            // Original JUNGLE.C puts the reminder in the
                            // bottom message bar, not in a popup card.
                            engine.put_bottom_msg("PRESS F1 FOR HELP!", 4);
                        }
                        break;
                    case SDL_SCANCODE_F2:
                        engine.set_hud_classic(!engine.hud_classic());
                        std::printf("HUD: %s\n",
                                    engine.hud_classic() ? "classic" : "minimal");
                        break;
                    case SDL_SCANCODE_F3: {
                        if (games.empty()) {
                            break;
                        }
                        select.open = true;
                        select.game = 0;
                        select.board = 0;
                        for (size_t i = 0; i < games.size(); ++i) {
                            if (games[i].id == engine.game().id) {
                                select.game = static_cast<int>(i);
                                break;
                            }
                        }
                        const GameDef& cur = games[static_cast<size_t>(select.game)];
                        for (int i = 0; i < cur.board_count(); ++i) {
                            if (engine.board_name() == cur.board(i)) {
                                select.board = i;
                                break;
                            }
                        }
                        break;
                    }
                    case SDL_SCANCODE_F4:
                        engine.set_debug_fly((engine.debug_fly() + 1) % 3);
                        std::printf("debug fly: %s\n",
                                    Engine::debug_fly_label(engine.debug_fly()));
                        break;
                    case SDL_SCANCODE_F5:
                        engine.set_invincible(!engine.invincible());
                        std::printf("invincible: %s\n",
                                    engine.invincible() ? "on" : "off");
                        break;
                    case SDL_SCANCODE_F8:
                        std::printf("%s\n", engine.status().c_str());
                        break;
                    default:
                        break;
                }
            }
        }

        // The maker's EPISODE / BOARD row asks to reopen the front-end
        // selector.  Do it here, after all events, so keyboard and pointer
        // activations both land on the same screen.
        if (editor.select_requested()) {
            editor.clear_select_request();
            editor.close();
            leave_editor();
            const int current = game_index_for_id(games, engine.game().id);
            menu.editor_sel = current < 0 ? 0 : current;
            menu.editor_game = -1;
            menu.screen = MenuScreen::EditorSelect;
        }

#ifdef JILL_ANDROID
        if (g_touch_enabled) {
            if (touch_release_pending) {
                // Drop any finger whose FINGERUP was lost with the focus, then
                // let the emit below push the matching button-up events.
                touch_release_pending = false;
                touch::release_all();
            }
            touch::State touch_now;
            if (touch_layout_open) {
                // Drag mode: the fingers position the overlay; no synthetic
                // pad events (DONE/RESET are handled inside edit_update).
                if (!touch::edit_update(*screen)) {
                    finish_touch_layout();
                }
            } else if (editor.active() && !editor.playtest()) {
                // The editor draws its own toolbar and consumes its finger
                // events, so hide/release the gameplay pad.
                touch_now = touch::State{};
            } else {
                touch::update(*screen, touch_now);
            }
            touch::emit(touch_prev, touch_now);
            touch::publish(touch_now);
            touch_prev = touch_now;
        }
#endif

        const uint8_t* keys = SDL_GetKeyboardState(nullptr);
        static const uint8_t kNoKeys[SDL_NUM_SCANCODES] = {};
        if (!keys) {
            keys = kNoKeys;  // PS4 has no keyboard subsystem
        }
        if (playtest_hold_armed) {
            if (!editor.active() || !editor.playtest()) {
                playtest_hold_armed = false;
            } else {
                bool held = keys[SDL_SCANCODE_F5] != 0;
                if (!held && controller) {
                    held = SDL_GameControllerGetButton(
                               controller, SDL_CONTROLLER_BUTTON_BACK) != 0;
                }
#ifdef JILL_PS4
                if (!held) {
                    held = g_ps4_pad.touch;
                }
#endif
                if (!held) {
                    playtest_hold_armed = false;
                } else if (SDL_GetTicks() - playtest_hold_at >= 600) {
                    // Keep holding: restart the playtest from the board spawn.
                    editor.stop_playtest(engine);
                    editor.start_playtest(engine);
                    playtest_hold_armed = false;
                }
            }
        }
        if (!engine.text_page_open()) {
            page_axis_y = 0;
        }
        {
            // Hold the pointer inside the window while the editor is being
            // used; playtest gives the mouse back.
            const bool want_grab = editor.active() && !editor.playtest();
            if (want_grab != editor_mouse_grabbed) {
                if (screen) {
                    screen->set_mouse_grab(want_grab);
                }
                if (!want_grab) {
                    SDL_CaptureMouse(SDL_FALSE);
                }
                editor_mouse_grabbed = want_grab;
            }
            if (want_grab && screen) {
                screen->refresh_mouse_rect();
            }
        }
        if (editor.active() && !editor.playtest() && editor.touch_controls() &&
            screen) {
            int tx = 0;
            int ty = 0;
            bool down = false;
            if (screen->poll_touch(tx, ty, down)) {
                if (down && !native_touch_down) {
                    editor.touch_down(tx, ty, engine);
                } else if (down && native_touch_down &&
                           (tx != native_touch_x || ty != native_touch_y)) {
                    editor.touch_move(tx, ty, engine);
                } else if (!down && native_touch_down) {
                    editor.touch_up(engine);
                }
                native_touch_down = down;
                native_touch_x = tx;
                native_touch_y = ty;
            }
        }
        if (editor.active() && !editor.playtest()) {
            // WASD pans the board; arrows drive the cell cursor (see the key
            // event handler above).
            const int dx = keys[SDL_SCANCODE_A] ? -1
                           : (keys[SDL_SCANCODE_D] ? 1 : 0);
            const int dy = keys[SDL_SCANCODE_W] ? -1
                           : (keys[SDL_SCANCODE_S] ? 1 : 0);
            if (dx != 0 || dy != 0) {
                editor.pan(dx * 4, dy * 4);
            }

            // Gamepad: left stick/D-pad navigates the cursor or an open panel,
            // right stick pans the board.  The repeat timer gives D-pad-style
            // stepping while a direction is held.
            int cdx = 0;
            int cdy = 0;
            int pdx = 0;
            int pdy = 0;
            const int pad_dz = menu.deadzone * 32767 / 100;
            if (controller) {
                const int ax = SDL_GameControllerGetAxis(
                    controller, SDL_CONTROLLER_AXIS_LEFTX);
                const int ay = SDL_GameControllerGetAxis(
                    controller, SDL_CONTROLLER_AXIS_LEFTY);
                const int rx = SDL_GameControllerGetAxis(
                    controller, SDL_CONTROLLER_AXIS_RIGHTX);
                const int ry = SDL_GameControllerGetAxis(
                    controller, SDL_CONTROLLER_AXIS_RIGHTY);
                if (ax < -pad_dz) --cdx;
                else if (ax > pad_dz) ++cdx;
                if (ay < -pad_dz) --cdy;
                else if (ay > pad_dz) ++cdy;
                if (SDL_GameControllerGetButton(
                        controller, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) --cdx;
                if (SDL_GameControllerGetButton(
                        controller, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) ++cdx;
                if (SDL_GameControllerGetButton(
                        controller, SDL_CONTROLLER_BUTTON_DPAD_UP)) --cdy;
                if (SDL_GameControllerGetButton(
                        controller, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) ++cdy;
                if (!editor.overlay_open()) {
                    if (rx < -pad_dz) --pdx;
                    else if (rx > pad_dz) ++pdx;
                    if (ry < -pad_dz) --pdy;
                    else if (ry > pad_dz) ++pdy;
                }
            } else if (joystick) {
                const int ax = SDL_JoystickGetAxis(joystick, 0);
                const int ay = SDL_JoystickGetAxis(joystick, 1);
                if (ax < -pad_dz) --cdx;
                else if (ax > pad_dz) ++cdx;
                if (ay < -pad_dz) --cdy;
                else if (ay > pad_dz) ++cdy;
                const Uint8 hat = SDL_JoystickGetHat(joystick, 0);
                if (hat & SDL_HAT_LEFT) --cdx;
                if (hat & SDL_HAT_RIGHT) ++cdx;
                if (hat & SDL_HAT_UP) --cdy;
                if (hat & SDL_HAT_DOWN) ++cdy;
                if (!editor.overlay_open() && SDL_JoystickNumAxes(joystick) >= 4) {
                    const int rx = SDL_JoystickGetAxis(joystick, 2);
                    const int ry = SDL_JoystickGetAxis(joystick, 3);
                    if (rx < -pad_dz) --pdx;
                    else if (rx > pad_dz) ++pdx;
                    if (ry < -pad_dz) --pdy;
                    else if (ry > pad_dz) ++pdy;
                }
            }
#ifdef JILL_PS4
            {
                const float dzf =
                    static_cast<float>(menu.deadzone) / 100.0f;
                if (g_ps4_pad.left || g_ps4_pad.stick_x < -dzf) --cdx;
                if (g_ps4_pad.right || g_ps4_pad.stick_x > dzf) ++cdx;
                if (g_ps4_pad.up || g_ps4_pad.stick_y < -dzf) --cdy;
                if (g_ps4_pad.down || g_ps4_pad.stick_y > dzf) ++cdy;
                if (!editor.overlay_open()) {
                    if (g_ps4_pad.right_stick_x < -dzf) --pdx;
                    else if (g_ps4_pad.right_stick_x > dzf) ++pdx;
                    if (g_ps4_pad.right_stick_y < -dzf) --pdy;
                    else if (g_ps4_pad.right_stick_y > dzf) ++pdy;
                }
            }
#endif
            if (pdx != 0 || pdy != 0) {
                editor.pan(pdx * 8, pdy * 8);
            }
            cdx = cdx < -1 ? -1 : (cdx > 1 ? 1 : cdx);
            cdy = cdy < -1 ? -1 : (cdy > 1 ? 1 : cdy);
            const uint32_t pad_now = SDL_GetTicks();
            if (cdx != 0 || cdy != 0) {
                if (cdx != editor_pad_dx || cdy != editor_pad_dy) {
                    editor.navigate(cdx, cdy, engine);
                    editor_pad_dx = cdx;
                    editor_pad_dy = cdy;
                    editor_pad_next = pad_now + 220;
                } else if (pad_now >= editor_pad_next) {
                    editor.navigate(cdx, cdy, engine);
                    editor_pad_next = pad_now + 90;
                }
            } else {
                editor_pad_dx = 0;
                editor_pad_dy = 0;
            }
        }
        bool paused = splash_active || select.open || menu_open(menu) ||
                      engine.text_page_open() || ending.active ||
                      score_entry.active ||
                      (editor.active() && !editor.playtest()) ||
                      editor.overlay_open();
#ifdef JILL_ANDROID
        paused = paused || touch_layout_open;
#endif
        // Every modal transition is a chance for a key-up to be swallowed by
        // the other surface (a menu page, the editor, the IME), which leaves a
        // direction latched: Jill keeps kneeling and the editor pans by itself.
        // Drop the latched keys on each transition; a key that is really still
        // held re-registers on its next event.
        {
            static bool last_paused = false;
            if (paused != last_paused) {
                reset_held_keys();
                last_paused = paused;
            }
        }
#ifdef JILL_VITA
        {
            static bool last_paused = false;
            if (paused != last_paused) {
                jill_paths::trace(
                    "loop: paused=%d (splash=%d select=%d menu=%d page=%d "
                    "ending=%d score=%d)",
                    paused ? 1 : 0, splash_active ? 1 : 0, select.open ? 1 : 0,
                    menu_open(menu) ? 1 : 0, engine.text_page_open() ? 1 : 0,
                    ending.active ? 1 : 0, score_entry.active ? 1 : 0);
                last_paused = paused;
            }
        }
#endif
        if (paused) {
            engine.set_input(0, 0, false, false);
        } else {
            poll_input(keys, bindings, controller, joystick, engine,
                       menu.deadzone);
        }

        uint64_t now = SDL_GetPerformanceCounter();
        double dt = static_cast<double>(now - last) / freq;
        last = now;
        if (dt > 0.25) {
            dt = 0.25;
        }
        accumulator += dt;
        if (paused) {
            accumulator = 0.0;  // pause the world while a menu is up
        }
        const uint64_t perf_tick_start = SDL_GetPerformanceCounter();
#ifndef JILL_PSP
        // Pad / touch menu repeat.  SDL delivers one BUTTONDOWN per press and
        // the touch pad emits synthetic button events, so neither repeats on
        // its own.  PSP already repeats from the polled sceCtrl state.
        bool touch_modal = false;
#ifdef JILL_ANDROID
        touch_modal = touch_layout_open;
#endif
        if (menu_open(menu) && !editor.active() && !score_entry.active &&
            !engine.text_page_open() &&
            menu.screen != MenuScreen::Noisemaker && menu.rebind_action < 0 &&
            !touch_modal) {
            int held = 0;
            if (controller) {
                if (SDL_GameControllerGetButton(
                        controller, SDL_CONTROLLER_BUTTON_DPAD_UP)) {
                    held = 1;
                } else if (SDL_GameControllerGetButton(
                               controller, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) {
                    held = 2;
                } else if (SDL_GameControllerGetButton(
                               controller, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) {
                    held = 3;
                } else if (SDL_GameControllerGetButton(
                               controller, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) {
                    held = 4;
                }
            }
#ifdef JILL_ANDROID
            if (g_touch_enabled && held == 0) {
                const touch::State& t = touch::current();
                if (t.up) {
                    held = 1;
                } else if (t.down) {
                    held = 2;
                } else if (t.left) {
                    held = 3;
                } else if (t.right) {
                    held = 4;
                }
            }
#endif
            const Uint32 now_nav = SDL_GetTicks();
            if (held != menu_nav_held) {
                menu_nav_held = held;
                menu_nav_held_at = now_nav;
                menu_nav_last_at = now_nav;
            } else if (held != 0 && now_nav - menu_nav_held_at >= 280 &&
                       now_nav - menu_nav_last_at >= 90) {
                menu_nav(held);
                menu_nav_last_at = now_nav;
            }
        } else {
            menu_nav_held = 0;
        }
#endif
        // The original's `designflag` is set by its built-in level editor.
        // Our maker is the equivalent: MAPDEMO pinning and the DOOR keyhole
        // marker follow it, not the hub/map flag.
        engine.set_design_mode(editor.active() && !editor.playtest());
        while (accumulator >= step) {
            engine.tick();
            accumulator -= step;
        }
        if (perf_timing) {
            perf.tick_ms = perf_ema(
                perf.tick_ms,
                static_cast<double>(SDL_GetPerformanceCounter() -
                                    perf_tick_start) /
                    freq * 1000.0);
        }
        if (ending.active) {
            // Cards advance automatically; Enter/click/A skips ahead and Esc/B
            // leaves the ending immediately.
            if (SDL_GetTicks() - ending.started >= 7000 &&
                advance_ending_viewer(ending)) {
                finish_ending();
            }
        }
        if (demo_active) {
            // A demo ends when its recorded script runs out (the original
            // macros finish with the keys that select the next attract demo)
            // or when the recorded route reaches an ending marker.
            const bool ended = engine.take_ending();
            if (ended || !engine.macro_active()) {
                finish_demo();
            }
        }
        if (!demo_active && !ending.active && engine.take_ending()) {
            // The state-3 CHECKPT is the in-map ending event.  Show the
            // board's text cards, then return to the front end.
            if (!start_ending_viewer(engine, ending)) {
                menu.screen = MenuScreen::Main;
                menu.main_sel = 0;
                game_started = false;
                front_end_music();
            }
        }

        // Per-game bindings: stash edits when the episode changes, then load
        // the new game's override set.
        if (engine.game().id != bindings_game) {
            game_bindings[bindings_game] = bindings;
            bindings_game = engine.game().id;
            const auto it = game_bindings.find(bindings_game);
            bindings = (it != game_bindings.end()) ? it->second : base_bindings;
        }

        // Music: a `*name.ddt` CHECKPT starts that track; switching episode
        // in the menu falls back to the new game's title theme.
        if (engine.game().id != music_game) {
            music_game = engine.game().id;
            music_player.stop();
            // The sampled bank belongs to the episode, not to the executable.
            load_game_sfx(engine.game());
            menu.noise_loaded = false;
            for (size_t i = 0; i < games.size(); ++i) {
                if (games[i].id == engine.game().id) {
                    menu.noise_set = static_cast<int>(i);
                    break;
                }
            }
            if (!engine.game().title_music.empty()) {
                play_music(engine.game().title_music);
            }
        }
        if (engine.game().id != ext_game) {
            ext_game = engine.game().id;
            // A fresh Engine was built for the new episode, so rebuild the
            // pack's visual overrides against its shape bank and tile table.
            refresh_external_visuals();
        }
        const std::string music_request = engine.take_music_request();
        if (!music_request.empty()) {
            play_music(music_request);
        }
        for (uint16_t s : engine.take_sound_requests()) {
            music_player.play_sfx(s >> 8, s & 0xFF);
        }

        // Keep the live framebuffer/window geometry in sync with VIDEO >
        // WIDESCREEN.  A toggle made while a menu overlay is open must not
        // leave the next game frame at the old 320-px width.
        {
            const int want_w = video.widescreen ? widescreen_width() : 320;
            if (!editor.active() &&
                (Framebuffer::W != want_w || fb.w != want_w ||
                 static_cast<int>(argb.size()) / Framebuffer::H != want_w)) {
                apply_video();
            }
        }

        const uint64_t perf_draw_start = SDL_GetPerformanceCounter();
        if (splash_active) {
            const std::vector<uint8_t>& page = splash_image.pages[splash_page];
            if (page.size() == fb.px.size()) {
                fb.px = page;
            } else {
                fb.fill_rect(0, 0, Framebuffer::W, Framebuffer::H, 0);
            }
            // Legal notice: the application icon and menu artwork are derived
            // from Epic's game.  Shown on every splash page.
            fb.fill_rect(0, Framebuffer::H - 20, Framebuffer::W, 20, 0);
            engine.draw_text(fb, 4, Framebuffer::H - 19, 15,
                             "UNOFFICIAL FAN PORT");
            engine.draw_text(fb, 4, Framebuffer::H - 10, 7,
                             "JILL IS A TRADEMARK OF EPIC GAMES");
            if (SDL_GetTicks() - splash_page_start >= 2500) {
                ++splash_page;
                if (splash_page >= splash_image.pages.size()) {
                    splash_active = false;
                } else {
                    splash_page_start = SDL_GetTicks();
                }
            }
        } else if (ending.active) {
            draw_ending_viewer(fb, engine, ending);
        } else {
            // Interpolate from the previous logic tick (alpha 0) towards the
            // current one (alpha ~1).  Starting at 0 is what makes the frame
            // continuous across a tick boundary; offsetting alpha produced a
            // visible backwards jump on every tick.
            // Xargon-EX style: percentage (0 snap .. 100 full) and a curve
            // (linear, smoothstep, ease-out) shape the blend between the
            // previous and current logic ticks.
            const float raw = static_cast<float>(accumulator / step);
            float t = raw;
            if (video.interp_mode == 1) {
                t = raw * raw * (3.0f - 2.0f * raw);
            } else if (video.interp_mode == 2) {
                t = 1.0f - (1.0f - raw) * (1.0f - raw);
            }
            const float alpha =
                (!paused && video.interpolate && video.high_fps > 0)
                    ? (1.0f - (1.0f - t) * (video.interp_pct / 100.0f))
                    : 1.0f;
            frame_alpha = alpha;
            if (editor.active()) {
                editor.render(fb, engine, alpha);
                if (menu_open(menu)) {
                    draw_menu_centered(fb, engine, menu, game_started, video,
                                       bindings,
                              theme_backdrop, games, music_player, ext_assets);
                }
            } else {
            // Menus, the level-select panel and the save-name prompt are 2D
            // overlays; render them on the normal frame instead of splitting
            // them across the eyes.
            const bool stereo_view =
                kStereoEnabled && video.stereo != 0 && !menu_open(menu) &&
                !select.open && !score_entry.active;
            if (stereo_view) {
                const int shift = std::max(1, video.stereo_depth);
                engine.set_stereo_convergence(video.stereo_convergence);
                engine.set_stereo_shift(shift);
                engine.render(stereo_left, true, alpha);
                engine.set_stereo_shift(-shift);
                engine.render(stereo_right, true, alpha);
                engine.set_stereo_shift(0);
                engine.set_stereo_convergence(0);
                compose_stereo(fb, stereo_left, stereo_right, video.stereo);
            } else {
                engine.set_stereo_shift(0);
                engine.set_stereo_convergence(0);
                engine.render(fb, true, alpha);
            }
            // Temporary debug indicators sit just below the HUD: under the
            // modern top bar, or under the classic side panel.
            const int overlay_y = engine.hud_classic() ? 86 : 14;
            if (engine.debug_fly() != 0 && !paused) {
                engine.draw_text(fb, Framebuffer::W - 26, overlay_y, 7, "FLY");
            }
            if (engine.invincible() && !paused) {
                engine.draw_text(fb, Framebuffer::W - 46, overlay_y, 7, "INV");
            }
            if (select.open) {
                draw_select(fb, engine, games, select);
            }
            if (menu.screen == MenuScreen::Story) {
                ensure_story_pages(story, menu.story_game, games);
                menu.story_pages = static_cast<int>(story.pages.size());
                if (menu.story_page >= menu.story_pages) {
                    menu.story_page = 0;
                }
                draw_story_page(fb, story, menu.story_page);
            } else if (menu.screen == MenuScreen::Noisemaker && noisemaker_engine) {
                noisemaker_engine->render_at(fb, noisemaker_cam_x,
                                             noisemaker_cam_y, false);
                // Controller grid over the page's keyboard art: D-pad picks a
                // key, A plays its raw sample (same slot order as the PC keys).
                if (textkey::pad_noisemaker() && noisemaker_keyboard.active()) {
                    fb.fill_rect(8, 100, 304, 98, 0);
                    fb.fill_rect(8, 100, 304, 1, 8);
                    fb.fill_rect(8, 197, 304, 1, 8);
                    engine.draw_text(fb, 12, 102, 15,
                                     "NOISE KEYBOARD  A PLAY  B BACK");
                    noisemaker_keyboard.draw(fb, engine, 16, 114);
                }
            } else if (menu_open(menu)) {
                draw_menu_centered(fb, engine, menu, game_started, video,
                                   bindings,
                          theme_backdrop, games, music_player, ext_assets);
            }
            }
        }
#ifdef JILL_ANDROID
        if (touch_layout_open) {
            draw_touch_layout_bar(fb, engine);
        }
#endif
        if (score_entry.active) {
            draw_hiscore_entry(fb, engine, score_entry,
                               &score_keyboard);
        }
        if (video.fps_counter) {
            draw_fps_counter(fb, engine, fps_display);
        }
        if (video.input_lag) {
            const uint64_t lag_now = SDL_GetPerformanceCounter();
            const double tick_ms = step * 1000.0;
            // Only re-read the stats on the first frame after an input; hold
            // the latched values otherwise so they are easy to read.
            if (lag_pending) {
                latched_interp_ms = static_cast<double>(frame_alpha) * tick_ms;
                latched_response_ms =
                    last_input_at != 0 && lag_now > last_input_at
                        ? static_cast<double>(lag_now - last_input_at) / freq *
                              1000.0
                        : 0.0;
                lag_pending = false;
            }
            draw_input_lag_overlay(fb, engine, latched_interp_ms,
                                   latched_response_ms, tick_ms);
        }
        if (opt.debug || video.perf_overlay) {
            draw_debug_overlay(fb, engine, perf, music_player.mix_ms(),
                               music_player.mix_budget_ms());
        }
        const uint64_t perf_after_draw = SDL_GetPerformanceCounter();
        const uint8_t* out_pal = palette;
        if (menu.screen == MenuScreen::Story && story.palette_ready) {
            out_pal = story.palette;
        } else if (splash_active && splash_image.palette_ready) {
            out_pal = splash_image.palette;
        }
        uint8_t mode_palette[768];
        if (video.color_mode != 0) {
            convert_palette_mode(out_pal, mode_palette, video.color_mode);
            out_pal = mode_palette;
        }
        const uint64_t perf_present_start = SDL_GetPerformanceCounter();
#ifdef JILL_PSP
        // The PSP presenter scales the indexed frame straight into an RGB565
        // LUT: no 32-bit ARGB expansion pass and no per-pixel channel maths.
        if (screen) {
            screen->present_indexed(fb.px.data(), Framebuffer::W,
                                    Framebuffer::H, out_pal);
        }
#else
        expand_palette(out_pal, fb.px, argb, screen->native_frame_order_bgr());
        if (video.filter == 1) {
            filter_smooth(argb, Framebuffer::W, Framebuffer::H, video.blur);
        } else if (video.filter >= 2 && video.filter <= 4) {
            filter_crt(argb, Framebuffer::W, Framebuffer::H,
                       video.blur, video.filter);
        }
#endif
#if defined(JILL_ANDROID)
        // On-screen controls are an overlay on the presented frame, so they
        // scale with the game and line up with the touch hit-testing.  Hidden
        // when the player uses a physical pad (OPTIONS > ON-SCREEN PAD).
        if (!g_touch_enabled) {
            // nothing drawn
        } else if (touch_layout_open) {
            // Calibration: every button gets a highlight and can be dragged.
            touch::draw_editor(argb.data(), Framebuffer::W, Framebuffer::H);
        } else if (!(editor.active() && !editor.playtest())) {
            touch::draw(argb.data(), Framebuffer::W, Framebuffer::H,
                        touch::current());
        }
#endif
#ifdef JILL_PS4
        // First-frame diagnostic: prove whether the game frame itself is black
        // and leave an image on disk for inspection.
        {
            static bool dumped_first = false;
            if (!dumped_first) {
                dumped_first = true;
                uint64_t sum = 0;
                int nonzero = 0;
                for (uint32_t c : argb) {
                    const uint32_t v = c & 0x00FFFFFFu;
                    sum += v;
                    if (v != 0) {
                        ++nonzero;
                    }
                }
                jill_paths::trace("frame: first argb sum=%llu nonzero=%d",
                                  static_cast<unsigned long long>(sum),
                                  nonzero);
                const std::string ppm =
                    jill_paths::resolve("first_frame.ppm");
                if (std::FILE* f = std::fopen(ppm.c_str(), "wb")) {
                    std::fprintf(f, "P6\n%d %d\n255\n", Framebuffer::W,
                                 Framebuffer::H);
                    for (uint32_t c : argb) {
                        std::fputc(static_cast<int>((c >> 16) & 0xFF), f);
                        std::fputc(static_cast<int>((c >> 8) & 0xFF), f);
                        std::fputc(static_cast<int>(c & 0xFF), f);
                    }
                    std::fclose(f);
                    jill_paths::trace("frame: wrote %s", ppm.c_str());
                }
            }
        }
#endif
        if (perf_timing) {
            perf.draw_ms = perf_ema(
                perf.draw_ms,
                static_cast<double>(SDL_GetPerformanceCounter() -
                                    perf_draw_start) /
                    freq * 1000.0);
        }
#ifndef JILL_PSP
        screen->present(argb.data(), Framebuffer::W, Framebuffer::H);
#endif
        if (perf_timing) {
            const uint64_t perf_now = SDL_GetPerformanceCounter();
            perf.present_ms = perf_ema(
                perf.present_ms,
                static_cast<double>(perf_now - perf_present_start) / freq *
                    1000.0);
            perf.render_ms = perf_ema(
                perf.render_ms,
                static_cast<double>(perf_after_draw - perf_draw_start) / freq *
                    1000.0);
            perf.conv_ms = perf_ema(
                perf.conv_ms,
                static_cast<double>(perf_present_start - perf_after_draw) /
                    freq * 1000.0);
            if (static_cast<double>(perf_now - perf_log_at) / freq >= 5.0) {
                perf_log_at = perf_now;
                // pdclib's printf has no floating-point support, so the
                // numbers are logged as whole milliseconds.
                jill_paths::trace(
                    "perf: fps=%u frame=%u tick=%u draw=%u render=%u conv=%u "
                    "present=%u audio=%u/%u ms",
                    static_cast<unsigned>(perf.fps + 0.5),
                    static_cast<unsigned>(perf.frame_ms + 0.5),
                    static_cast<unsigned>(perf.tick_ms + 0.5),
                    static_cast<unsigned>(perf.draw_ms + 0.5),
                    static_cast<unsigned>(perf.render_ms + 0.5),
                    static_cast<unsigned>(perf.conv_ms + 0.5),
                    static_cast<unsigned>(perf.present_ms + 0.5),
                    static_cast<unsigned>(music_player.mix_ms() + 0.5f),
                    static_cast<unsigned>(music_player.mix_budget_ms() + 0.5f));
            }
        }

        if (SDL_GetTicks() - title_timer >= 500) {
            title_timer = SDL_GetTicks();
            char title[240];
            // Recorded playback shows its tick in the title so a demo frame
            // can be matched against a headless `--macro` run.
            if (engine.macro_active()) {
                std::snprintf(
                    title, sizeof(title),
                    "Jill  %s  %s  hp=%d  M=%d/%d  %.1f fps",
                    engine.game().id.c_str(), engine.board_name().c_str(),
                    engine.health(), engine.macro_tick(),
                    engine.macro_duration(), 1.0 / step);
            } else {
                std::snprintf(title, sizeof(title),
                              "Jill  %s  %s  hp=%d  %.1f fps",
                              engine.game().id.c_str(),
                              engine.board_name().c_str(), engine.health(),
                              1.0 / step);
            }
            screen->set_title(title);
        }
        // Presentation pacing.  The world still advances at `step` (18.2065 Hz);
        // HIGH FRAMERATE presents the current frame at up to 144 Hz.
        const double present_hz =
            video.high_fps > 0 ? static_cast<double>(video.high_fps) : 1.0 / step;
        const double present_time = 1.0 / present_hz;
#if defined(JILL_XBOX)
        // Absolute-deadline pacing.  Sleep() on the Xbox overshoots its request
        // by several milliseconds; sleeping "the remainder" every frame lets
        // that error accumulate and capped the rate at ~47 Hz.  Sleeping to a
        // fixed schedule with a short spin absorbs the overshoot instead.
        double target = next_present;
        if (target <= 0.0) {
            target = static_cast<double>(frame_start) / freq;
        }
        target += present_time;
        next_present = target;
        {
            const double now_s =
                static_cast<double>(SDL_GetPerformanceCounter()) / freq;
            const double remain = target - now_s;
            if (remain > 0.002) {
                SDL_Delay(static_cast<Uint32>((remain - 0.001) * 1000.0));
            }
            while (static_cast<double>(SDL_GetPerformanceCounter()) / freq <
                   target) {
            }
            // A long frame (board load, heavy scene) must not be "caught up"
            // by running several frames back to back.
            const double after =
                static_cast<double>(SDL_GetPerformanceCounter()) / freq;
            if (after > target + present_time * 3.0) {
                next_present = after;
            }
        }
#else
        // Vita: present() blocks on the panel's vblank (presents_synced), so
        // its cadence already matches the display.  Sleeping here as well
        // would let the software timer drift against the panel and produce
        // the occasional dropped/duplicated frame.  The low-rate "HIGH
        // FRAMERATE OFF" mode still uses the timer to save power.
        if (!screen->presents_synced() || present_hz < 55.0) {
            const double spent =
                static_cast<double>(SDL_GetPerformanceCounter() - frame_start) /
                freq;
            const double remain = present_time - spent;
            if (remain >= 0.001) {
                const double remain_ms = remain * 1000.0;
                if (remain_ms > 1.0) {
                    SDL_Delay(static_cast<Uint32>(remain_ms - 0.5));
                }
                // Coarse sleep, then a short spin so SDL_Delay's millisecond
                // quantisation does not drag the rate below the chosen value.
                while (static_cast<double>(
                           SDL_GetPerformanceCounter() - frame_start) /
                           freq < present_time) {
                }
            }
        }
#endif
    }

#ifdef JILL_PS4
    if (opt.ps4_quit_raw) {
        // Diagnostic only ([debug] quit_raw = 1 in jill.ini): stop right after
        // the loop, with every device still open.  If the console still reports
        // CE-34878-0 the fault is not in our teardown.
        jill_paths::trace("startup: raw exit (diagnostic, no teardown)");
        ps4_request_quit();
        return 0;
    }
#endif

    if (opt.save_slot >= 0) {
        std::string save_err;
        if (!engine.save_game(opt.save_slot, save_err)) {
            std::fprintf(stderr, "save slot %d: %s\n", opt.save_slot,
                         save_err.c_str());
        }
    }
    if (game_started) {
        add_hiscore(menu.hi_scores, engine.game().id,
                    static_cast<uint32_t>(engine.score()), "JILL");
    }

    {
        IniFile ini;
        ini.set("paths", "games",
                opt.games_dir.empty() ? "games" : opt.games_dir);
        ini.set("paths", "profiles",
                opt.profiles_dir.empty() ? "profiles" : opt.profiles_dir);
        for (const GameDef& g : games) {
            ini.set("paths", g.id,
                    g.id == engine.game().id ? engine.game().data_dir
                                             : g.data_dir);
        }
        ini.set("game", "id", engine.game().id);
        ini.set_int("video", "window_mode", video.mode);
        ini.set_int("video", "scale", video.scale);
        ini.set_int("video", "resolution", video.resolution);
        ini.set_int("video", "high_fps", video.high_fps);
        ini.set_int("video", "splash", video.splash);
        ini.set_int("video", "interpolation_pct", video.interp_pct);
        ini.set_int("video", "interp_mode", video.interp_mode);
        ini.set_bool("video", "fps_counter", video.fps_counter);
        ini.set_bool("video", "input_lag", video.input_lag);
        ini.set_bool("video", "perf_overlay", video.perf_overlay);
        ini.set_int("video", "filter", video.filter);
        ini.set_int("video", "blur", video.blur);
        ini.set_int("video", "ant_mode", video.playfield_zoom);
        ini.set_int("video", "ant_sharpness", video.ant_sharpness);
        ini.set("video", "color_mode", color_mode_name(video.color_mode));
        ini.set_int("video", "scaler", video.scaler);
        ini.set_int("video", "pixel_aspect", video.pixel_aspect);
        ini.set_bool("video", "widescreen", video.widescreen);
        ini.set_bool("audio", "music", menu.music_on);
        ini.set_int("audio", "volume", menu.music_volume);
        ini.set_bool("audio", "sfx", menu.sfx_on);
        ini.set_int("audio", "sfx_volume", menu.sfx_volume);
        ini.set_bool("audio", "pc_speaker", menu.pc_speaker);
        ini.set_int("audio", "midi_device", music_player.midi_device());
        ini.set("audio", "music_mode",
                MusicPlayer::music_mode_name(music_player.music_mode()));
        ini.set_bool("hud", "classic", engine.hud_classic());
        ini.set_bool("hud", "hidden", engine.hud_hidden());
        ini.set_bool("hud", "portrait", engine.hud_portrait());
        ini.set_int("hud", "frame", menu.hud_frame);
        ini.set("hud", "panel", engine.hud_panel());
        ini.set("hud", "layout", engine.hud_layout());
        std::string bg_name;
        if (engine.hud_bg() == -2) {
            bg_name = "suit";
        } else if (engine.hud_bg() == -3) {
            bg_name = "vibrant";
        } else {
            bg_name = std::to_string(engine.hud_bg());
        }
        ini.set("hud", "background", bg_name);
        ini.set_int("hud", "text", engine.hud_text());
        if (engine.hud_health() < 0) {
            ini.set("hud", "health", "original");
        } else {
            ini.set_int("hud", "health", engine.hud_health());
        }
        ini.set_bool("gameplay", "fire_crouched",
                     engine.fire_while_crouched());
        ini.set_int("gameplay", "max_knives", engine.max_knives());
        ini.set_bool("gameplay", "retain_items", engine.retain_items());
        ini.set_bool("gameplay", "fast_dialogs", engine.fast_dialogs());
        ini.set_bool("gameplay", "air_jump_buffer", engine.air_jump_buffer());
        ini.set_bool("gameplay", "minimap", engine.minimap());
        ini.set_bool("editor", "pad_text", textkey::pad_keyboard_enabled());
        ini.set_bool("gameplay", "animated_water", engine.animated_water());
        ini.set_bool("gameplay", "center_fish_shot", engine.center_fish_shot());
        ini.set_int("gameplay", "respawn_mode", engine.respawn_mode());
        ini.set_bool("gameplay", "phoenix_water_death",
                     engine.phoenix_water_death());
        ini.set_bool("gameplay", "throw_from_vines", engine.throw_from_vines());
        ini.set_bool("gameplay", "hud_flash", engine.hud_damage_flash());
        ini.set_bool("gameplay", "jill_flash", engine.jill_damage_flash());
        ini.set_bool("gameplay", "turtle", engine.turtle());
        ini.set_int("gameplay", "player_look", engine.player_look());
        ini.set_int("gameplay", "player_suit", engine.player_suit());
        ini.set_int("gameplay", "menu_theme", engine.menu_theme());
        ini.set_int("menus", "frame", menu.menu_frame);
        ini.set("menus", "font", engine.font_name());
        ini.set_int("menus", "scale", menu.menu_scale);
        ini.set_int("menus", "font_scale", menu.menu_font_scale);
#ifdef JILL_ANDROID
        ini.set_bool("touch", "enabled", g_touch_enabled);
        touch::save_ini(ini);
#endif
        ini.set_int("hud", "font_scale", engine.hud_font_scale());
        game_bindings[bindings_game] = bindings;
        ini.set_int("controls", "deadzone", menu.deadzone);
        save_bindings_ini(ini, base_bindings);
        for (const auto& kv : game_bindings) {
            const std::string sec = "controls." + kv.first;
            if (bindings_equal(kv.second, base_bindings)) {
                ini.remove_section(sec);
            } else {
                save_bindings_ini(ini, kv.second, sec);
            }
        }
        ini.save(jill_paths::resolve("jill.ini"));
    }

    // PS4: stop the audio device before the display is handed back to the
    // system.  The mixer thread's buffers must not be live while the videoout
    // port is being torn down.
#ifdef JILL_PS4
    music_player.close();
    jill_paths::trace("shutdown: audio closed");
#endif
    close_pads();
#ifdef JILL_PS4
    ps4_pad_shutdown();
#endif
    jill_paths::trace("shutdown: closing display");
    screen->shutdown();
#ifdef JILL_PS4
    // Quit SDL explicitly while the display/audio objects still exist.  The
    // atexit(SDL_Quit) handler then runs on a clean, already-shut-down SDL.
    SDL_Quit();
    jill_paths::trace("shutdown: SDL quit");
#endif
    jill_paths::trace("startup: main loop exited");
    return 0;
}

#endif  // JILL_HAVE_SDL

}  // namespace

int run_app(const Options& opt) {
    std::string err;
    const std::string profiles_dir =
        opt.profiles_dir.empty() ? std::string("profiles") : opt.profiles_dir;
    jill_paths::trace("startup: profiles from %s", profiles_dir.c_str());
    const int profile_files = load_profile_dir(profiles_dir, err);
    if (!err.empty()) {
        std::fprintf(stderr, "%s\n", err.c_str());
        err.clear();
    }
    if (profile_files > 0) {
        std::printf("loaded %d runtime profile(s) from %s\n", profile_files,
                    profiles_dir.c_str());
    }
    std::vector<GameDef> games = load_game_list(opt.games_dir, err);
    jill_paths::trace("startup: games=%d dir=%s",
                      static_cast<int>(games.size()), opt.games_dir.c_str());
    if (!err.empty()) {
        std::fprintf(stderr, "%s\n", err.c_str());
    }
    if (opt.list_midi) {
        const std::vector<std::string> devices = MusicPlayer::midi_devices();
        if (devices.empty()) {
            std::printf("no MIDI output devices\n");
        } else {
            for (size_t i = 0; i < devices.size(); ++i) {
                std::printf("%2d  %s\n", static_cast<int>(i),
                            devices[i].c_str());
            }
        }
        return 0;
    }
    if (games.empty()) {
        const std::string msg =
            "No supported game files were found.\n\n"
            "Put your extracted Jill 1/2/3 data in:\n  " +
            jill_paths::resolve("jillt") +
            "\n\nand your extracted Onesimus data in:\n  " +
            jill_paths::resolve("ONESIM") +
            "\n\nJill-EX does not include the original game data. "
            "Run jill_extractor.py on your own copies of the games, "
            "then start Jill-EX again.\n\nThe application will now close.";
        std::fprintf(stderr, "%s\n", msg.c_str());
#if defined(JILL_HAVE_SDL) && !defined(JILL_PSP) && !defined(JILL_VITA) && \
    !defined(JILL_ANDROID)
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) == 0) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                     "Jill-EX: no game data", msg.c_str(),
                                     nullptr);
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
        }
#endif
        return 2;
    }
    // jill.ini [paths] overrides the manifest's local default directory.  The
    // keys are game ids (jill1, jill2, jill3, onesimus), so deleting the local
    // copies only needs one line per game in jill.ini.
    for (GameDef& g : games) {
        // PS4 has no usable process working directory (shadPS4 stubs chdir),
        // so make every asset directory absolute before it reaches the engine.
        g.data_dir = jill_paths::resolve(g.data_dir);
        g.palette = jill_paths::resolve(g.palette);
        const auto it = opt.data_paths.find(g.id);
        if (it != opt.data_paths.end() && !it->second.empty() &&
            it->first != "games" && it->first != "profiles") {
            g.data_dir = jill_paths::resolve(it->second);
        }
    }

    if (opt.list_games) {
        for (const GameDef& g : games) {
            std::printf("%-12s %-28s profile=%s data=%s boards=%d\n",
                        g.id.c_str(), g.title.c_str(), g.profile_id.c_str(),
                        g.data_dir.c_str(), g.board_count());
        }
        return 0;
    }

    if (opt.list_packs) {
        ExternalAssets assets;
        std::string ext_err;
        if (!assets.scan(opt.external_dir, ext_err)) {
            std::fprintf(stderr, "%s\n", ext_err.c_str());
            return 2;
        }
        std::printf("%s: %d pack(s)\n", opt.external_dir.c_str(),
                    static_cast<int>(assets.packs().size()));
        if (assets.autoload()) {
            std::printf("%-24s %-8s %s\n", "autoload", "folder",
                        assets.autoload_root().c_str());
        }
        for (const PackInfo& p : assets.packs()) {
            std::printf("%-24s %-8s %s\n", p.id.c_str(),
                        p.is_zip ? "zip" : "folder", p.path.c_str());
        }
        return 0;
    }

    if (!opt.dump_splash.empty()) {
#ifdef JILL_HAVE_SDL
        int dump_index = opt.splash;
        if (dump_index < 0) {
            if (!opt.game.empty()) {
                dump_index = game_index_for_id(games, opt.game) + 1;
            } else if (opt.episode > 0) {
                dump_index = opt.episode;
            }
        }
        if (dump_index <= 0) {
            dump_index = 1;
        }
        dump_splash_pages(games, dump_index, opt.dump_splash);
        return 0;
#else
        std::fprintf(stderr, "--dump-splash needs an SDL build\n");
        return 2;
#endif
    }

    const GameDef* chosen = nullptr;
    if (!opt.game.empty()) {
        chosen = game_by_id(games, opt.game);
        if (!chosen) {
            std::fprintf(stderr, "unknown game '%s' (--list-games shows the ids)\n",
                         opt.game.c_str());
            return 2;
        }
    } else if (opt.episode >= 1 && opt.episode <= static_cast<int>(games.size())) {
        chosen = &games[static_cast<size_t>(opt.episode - 1)];
    } else if (opt.episode > 0) {
        std::fprintf(stderr, "unknown episode %d (%d installed); use --game ID\n",
                     opt.episode, static_cast<int>(games.size()));
        return 2;
    } else {
        chosen = &games.front();
    }

    GameDef game = *chosen;
    Options run_opt = opt;
    if (opt.data_dir.empty()) {
        // jill.ini can relocate each installed game individually; a bare
        // [paths] data key is the fallback for manifests without one.
        IniFile ini;
        std::string ini_err;
        if (ini.load(jill_paths::resolve("jill.ini"), ini_err)) {
            std::string data = ini.get("paths", game.id);
            if (data.empty()) {
                data = ini.get("paths", "data");
            }
            if (!data.empty()) {
                game.data_dir = jill_paths::resolve(data);
            }
        }
    }
    if (!opt.data_dir.empty()) {
        game.data_dir = jill_paths::resolve(opt.data_dir);
    }
    if (!opt.palette.empty()) {
        game.palette = jill_paths::resolve(opt.palette);
    }
    game.data_dir = jill_paths::resolve(game.data_dir);
    game.palette = jill_paths::resolve(game.palette);
    run_opt.data_dir = game.data_dir;
    run_opt.palette = game.palette;
    run_opt.menu_theme = std::min(opt.menu_theme, static_cast<int>(games.size()));
    run_opt.hud_frame =
        std::min(opt.hud_frame, static_cast<int>(games.size()));
    // External borders are addressed after the installed games, so the upper
    // bound is deliberately generous; apply_menu_frame ignores stale indices.
    run_opt.menu_frame =
        std::max(-1, std::min(opt.menu_frame, static_cast<int>(games.size()) + 63));
    if (opt.resolution_w > 0) {
        run_opt.resolution = match_resolution(opt.resolution_w, opt.resolution_h);
    }

    // Engine is ~71 KiB and the console builds run on a small main-thread
    // stack (the Vita default is well below a megabyte), so keep it on the
    // heap and merely alias it here.
    std::unique_ptr<Engine> engine_storage(new Engine());
    Engine& engine = *engine_storage;
    jill_paths::trace("startup: engine init game=%s data=%s palette=%s",
                      game.id.c_str(), game.data_dir.c_str(),
                      game.palette.c_str());
    if (!engine.init(game, err)) {
        jill_paths::trace("startup: engine init failed: %s", err.c_str());
        return 2;
    }
    jill_paths::trace("startup: engine ready");
    // Display/dialog options first: load_board derives the caption timing from
    // the dialog speed.
    engine.set_hud_classic(opt.hud_classic);
    engine.set_hud_hidden(opt.hud_hidden);
    engine.set_hud_portrait(opt.hud_portrait);
    engine.set_invincible(opt.invincible);
    engine.set_super_jump(opt.super_jump);
    engine.set_menu_theme(run_opt.menu_theme);
    engine.set_fire_while_crouched(opt.fire_crouched);
    engine.set_max_knives(opt.max_knives);
    engine.set_retain_items(opt.retain_items);
    engine.set_fast_dialogs(opt.fast_dialogs);
    engine.set_air_jump_buffer(opt.air_jump_buffer);
    engine.set_minimap(opt.minimap);
    engine.set_classic_camera(opt.classic_camera);
    engine.set_animated_water(opt.animated_water);
    engine.set_center_fish_shot(opt.center_fish_shot);
    engine.set_respawn_mode(opt.respawn_mode);
    engine.set_phoenix_water_death(opt.phoenix_water_death);
    engine.set_throw_from_vines(opt.throw_from_vines);
    apply_player_look(engine, games, opt.player_look, opt.player_suit);
    engine.set_hud_bg(opt.hud_bg);
    engine.set_hud_text(opt.hud_text);
    engine.set_hud_font_scale(clamp_ui_scale(opt.hud_font_scale));
    engine.set_hud_health(opt.hud_health);
    apply_hud_frame(engine, games, run_opt.hud_frame);
    apply_theme_frame(engine, games, run_opt.menu_theme);
    engine.set_hud_panel(run_opt.hud_panel);
    engine.set_hud_layout(run_opt.hud_layout);
    engine.set_font_name(run_opt.menu_font);
    engine.set_turtle(run_opt.turtle);
    engine.set_hud_damage_flash(opt.hud_damage_flash);
    engine.set_jill_damage_flash(opt.jill_damage_flash);
    jill_paths::trace("startup: options applied");
    // External art (pack + autoload) must be mounted before the menu border
    // selection is resolved; headless --dump then uses the same overrides.
    jill_paths::trace("startup: external scan");
    ExternalAssets headless_assets;
    {
        std::string ext_err;
        if (headless_assets.scan(opt.external_dir, ext_err)) {
            if (!opt.pack.empty()) {
                const int index = headless_assets.find(opt.pack);
                if (index < 0) {
                    std::fprintf(stderr, "external: pack '%s' not found\n",
                                 opt.pack.c_str());
                } else if (!headless_assets.mount(index, ext_err)) {
                    std::fprintf(stderr, "external: %s\n", ext_err.c_str());
                }
            }
            if (headless_assets.mounted()) {
                uint8_t ext_palette[768];
                load_palette(game.palette, ext_palette);
                if (engine.apply_external(headless_assets, ext_palette)) {
                    std::printf("external: mounted %s\n",
                                headless_assets.active()
                                    ? headless_assets.active()->name.c_str()
                                    : "autoload");
                }
            }
        } else {
            std::fprintf(stderr, "%s\n", ext_err.c_str());
        }
    }
    apply_menu_frame(engine, games, run_opt.menu_frame, run_opt.menu_theme);
    jill_paths::trace("startup: external done");
    std::string board = opt.board.empty() ? game.first_board : opt.board;
    jill_paths::trace("startup: load board %s", board.c_str());
    if (!engine.load_board(board, err, opt.level)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        std::fprintf(stderr, "data dir: %s (use --data to point at the game files)\n",
                     game.data_dir.c_str());
        return 2;
    }
    // Start playback before the entry spawn so the camera/culling use the
    // original simulation view during macro runs (see start_game).
    if (!opt.macro_file.empty()) {
        engine.start_macro(opt.macro_file);
    }
    if (opt.level >= 0) {
        engine.spawn_at_checkpoint(opt.level);
    }
    jill_paths::trace("startup: board ready");
    for (int i = 0; i < opt.items; ++i) {
        engine.add_item(2);  // debug: knives
    }
    for (int i = 0; i < opt.gems; ++i) {
        engine.add_item(3);  // debug: gems
    }
    if (opt.blade && opt.ticks == 0) {
        engine.debug_spawn_blade();
    }
    if (opt.morph >= 0 && opt.ticks == 0) {
        engine.debug_morph(opt.morph);
    }
    if (opt.face != 0 && opt.ticks == 0) {
        engine.debug_face(opt.face);
    }
    if (opt.load_slot >= 0) {
        std::string load_err;
        if (!engine.load_game(opt.load_slot, load_err)) {
            std::fprintf(stderr, "restore slot %d: %s\n", opt.load_slot,
                         load_err.c_str());
        }
    }

    if (opt.ticks > 0) {
        return run_headless(engine, run_opt);
    }

    if (!opt.dump_music.empty()) {
        std::string track =
            opt.music_file.empty() ? game.title_music : opt.music_file;
        if (track.empty()) {
            std::fprintf(stderr,
                         "%s has no title_music; use --music-file NAME\n",
                         game.id.c_str());
            return 2;
        }
        CmfSong song;
        std::string merr;
        if (!cmf_load(track_path(game, track), song, merr)) {
            std::fprintf(stderr, "%s\n", merr.c_str());
            return 2;
        }
        const float vol =
            std::max(0, std::min(100, opt.music_volume)) / 100.0f;
        int wav_core = 0;
        int wav_player = 1;
        int wav_patch = 0;
        switch (opt.music_mode) {
            case 1: wav_core = 1; break;
            case 2: wav_patch = 1; break;
            case 3: wav_core = 1; wav_player = 0; wav_patch = 2; break;
            default: break;
        }
        if (!MusicPlayer::render_wav(song, opt.dump_music, opt.music_seconds,
                                     48000, vol, wav_core, merr,
                                     wav_player, wav_patch)) {
            std::fprintf(stderr, "%s\n", merr.c_str());
            return 2;
        }
        std::printf("wrote %s (%s, %.1fs)\n", opt.dump_music.c_str(),
                    track.c_str(), opt.music_seconds);
        return 0;
    }

#ifdef JILL_HAVE_SDL
    return run_sdl(run_opt, engine, games);
#else
    std::fprintf(stderr,
                 "built without SDL2; rebuild with SDL2 available, or use --ticks N\n");
    return 3;
#endif
}

