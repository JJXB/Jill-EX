#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

#include "app.h"
#include "config.h"
#include "platform_except.h"
#include "platform_fs.h"
#include "platform_paths.h"
#include "textkey.h"

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef JILL_ANDROID
#include <android/log.h>

#include <csignal>
#include <cstdio>
#endif

#ifdef JILL_PS4
#include <fcntl.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>

#include "../ps4/ps4_pad.h"
#endif

#ifdef JILL_PSP
#include <psppower.h>
#endif

#ifdef JILL_VITA
// vita-elf-create scans the ELF for these two symbols and writes the values
// into the module info.  The default main-thread stack is 256 KiB, which the
// engine's ~71 KiB objects plus SDL and the dialog code blow through; the
// module then dies silently before any of its own tracing can run.
extern "C" unsigned int sceUserMainThreadStackSize = 1024 * 1024;
extern "C" unsigned int sceLibcHeapSize = 32 * 1024 * 1024;
#endif

#ifdef JILL_ANDROID
// SDLActivity resolves "SDL_main" from libmain.so.  This header renames main
// to SDL_main and declares it with C linkage, which is what dlsym() needs.
#include <SDL_main.h>
#include <SDL_system.h>
#include <jni.h>
#endif

#ifdef JILL_ANDROID
namespace {

// A native crash otherwise only reaches logcat as a "Fatal signal" line from
// debuggerd, which some Fire OS builds suppress.  Record the signal under the
// JillEX tag before re-raising it.
void android_fatal_signal(int sig) {
    char line[128];
    std::snprintf(line, sizeof(line),
                  "fatal: native signal %d (crash before/inside SDL_main)", sig);
    __android_log_write(ANDROID_LOG_FATAL, "JillEX", line);
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

void install_signal_handlers() {
    std::signal(SIGSEGV, android_fatal_signal);
    std::signal(SIGBUS, android_fatal_signal);
    std::signal(SIGILL, android_fatal_signal);
    std::signal(SIGFPE, android_fatal_signal);
    std::signal(SIGABRT, android_fatal_signal);
}

// Startup failures return from SDL_main, which makes SDLActivity finish() the
// activity (looks like a failed launch).  Hand the failure to the Java error
// screen instead, which stays up and shows the tail of jill.log.
void android_show_startup_error(int rc) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (env == nullptr) {
        return;
    }
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (activity == nullptr) {
        return;
    }
    jclass cls = env->GetObjectClass(activity);
    if (cls == nullptr) {
        return;
    }
    const jmethodID mid = env->GetStaticMethodID(
        cls, "showStartupError", "(Ljava/lang/String;)V");
    if (mid != nullptr) {
        char text[128];
        std::snprintf(text, sizeof(text),
                      "SDL_main returned rc=%d.", rc);
        jstring message = env->NewStringUTF(text);
        env->CallStaticVoidMethod(cls, mid, message);
        if (message != nullptr) {
            env->DeleteLocalRef(message);
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
    }
    env->DeleteLocalRef(cls);
}

}  // namespace
#endif

namespace {

#ifdef JILL_PS4
// A fault after "startup: exiting" otherwise only reaches the console as
// CE-34878-0 with no detail.  The handlers append the signal, fault address and
// instruction/stack pointers to fatal.log through a raw descriptor, so the
// crash can be attributed even though jill.log's FILE* may be mid-teardown.
int g_fault_log_fd = -1;

void ps4_fault_handler(int sig, siginfo_t* info, void* context) {
    unsigned long long rip = 0;
    unsigned long long rsp = 0;
    ucontext_t* uc = static_cast<ucontext_t*>(context);
    if (uc != nullptr) {
        // x86_64: gregs[15] = rsp, gregs[16] = rip.
        rip = static_cast<unsigned long long>(uc->uc_mcontext.gregs[16]);
        rsp = static_cast<unsigned long long>(uc->uc_mcontext.gregs[15]);
    }
    char line[256];
    const int len = std::snprintf(
        line, sizeof(line), "fatal: signal %d addr=%p rip=0x%llx rsp=0x%llx\n",
        sig, info != nullptr ? info->si_addr : nullptr, rip, rsp);
    if (len > 0 && g_fault_log_fd >= 0) {
        const ssize_t ignored =
            ::write(g_fault_log_fd, line, static_cast<size_t>(len));
        (void)ignored;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void install_ps4_fault_handlers() {
    if (g_fault_log_fd < 0) {
        const std::string path = jill_paths::resolve("fatal.log");
        g_fault_log_fd =
            ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    }
    struct sigaction sa {};
    sa.__sa_handler.__sa_sigaction = ps4_fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT,
                           SIGSYS, SIGTRAP};
    for (int sig : signals) {
        sigaction(sig, &sa, nullptr);
    }
}
#endif

#if !defined(JILL_XBOX) && !defined(JILL_PSP)
// Directory holding jill.ini (and therefore the relative games/, profiles/ and
// asset folders).  Search the working directory first, then the executable's
// directory and up to four parents, so launching port\build\Release\jill.exe
// directly still finds the repository configuration.
std::string config_directory(const char* argv0) {
    namespace fs = jill_fs;
#if defined(JILL_PS4) || defined(JILL_VITA) || defined(JILL_ANDROID) || \
    defined(JILL_XBOX) || defined(JILL_PSP)
    // Console: jill.ini, games/, profiles/ and the game data all live in one
    // writable folder.  main() chdir()s there before any file is opened.
    (void)argv0;
    return jill_paths::data_root();
#else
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
        const fs::path p = fs::absolute(argv0, ec);
        if (!ec) {
            exe_dir = p.parent_path();
        }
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
#endif
}
#endif  // !JILL_XBOX && !JILL_PSP

#if defined(JILL_XBOX)
// The XBE may be launched from a read-only volume (an XISO mapped as D:), so
// the diagnostic log falls back to a writable folder.  The same lines always
// go to the debug channel as well.
void open_xbox_log() {
    if (jill_paths::log_open(jill_paths::resolve("jill.log"))) {
        return;
    }
    static const char* const kFallbacks[] = {"E:\\JillEX\\", "E:\\", "C:\\"};
    for (const char* dir : kFallbacks) {
        std::error_code ec;
        jill_fs::create_directories(jill_fs::path(dir), ec);
        if (jill_paths::log_open(std::string(dir) + "jill.log")) {
            return;
        }
    }
}
#endif

// pdclib declares atof()/strtod() but does not implement them, so the one
// fractional command-line option (--music-seconds) is parsed here: "12" and
// "12.5" are accepted.
double parse_seconds(const char* text) {
    double whole = 0.0;
    double fraction = 0.0;
    double divisor = 1.0;
    bool after_point = false;
    for (const char* p = text; p != nullptr && *p != '\0'; ++p) {
        if (*p == '.') {
            if (after_point) {
                break;
            }
            after_point = true;
            continue;
        }
        if (*p < '0' || *p > '9') {
            break;
        }
        if (after_point) {
            divisor *= 10.0;
            fraction += static_cast<double>(*p - '0') / divisor;
        } else {
            whole = whole * 10.0 + static_cast<double>(*p - '0');
        }
    }
    return whole + fraction;
}

void usage() {
    std::printf(
        "jill - Jill of the Jungle port skeleton\n"
        "\n"
        "  --game ID      game manifest id, e.g. jill1 (see --list-games)\n"
        "  --games DIR    directory of *.game manifests (default games)\n"
        "  --profiles DIR directory of *.profile engine data (default profiles)\n"
        "  --list-games   print the installed games and exit\n"
        "  --external DIR external asset directory (default external)\n"
        "  --pack ID      mount an external pack folder or .zip at start-up\n"
        "  --list-packs   print the external packs and exit\n"
        "  --episode N    N-th installed game, 1-based (default: the first)\n"
        "  --data DIR     override the manifest's asset directory\n"
        "  --board NAME   board name without extension (default: episode start)\n"
        "  --palette FILE optional 768-byte VGA palette\n"
        "  --ticks N      headless: run N updates and print state\n"
        "  --dump FILE    with --ticks: write the final frame as binary PPM\n"
        "  --dump-splash P  write the selected splash pages as P1.ppm, P2.ppm\n"
        "  --dump-objects FILE  with --ticks: write the object table as text\n"
        "  --dump-map FILE  with --ticks: write the live 128x64 tile map as text\n"
        "  --classic-camera  original edge-triggered scrolling camera (default)\n"
        "  --no-classic-camera  centred follow camera\n"
        "  --camera X,Y   with --dump: force the camera used for the PPM\n"
        "  --start X,Y    with --ticks: put the player at X,Y (debug)\n"
        "  --level N      with --ticks: set the board header level id (debug)\n"
        "  --macro NAME   replay a recorded .mac input script (debug/demos)\n"
        "  --scale N      windowed integer scale, 1..6 (default 3)\n"
        "  --scaler M     presentation scaler: 0 integer, 1 fractional,\n"
        "                 2 vertical bilinear, 3 full bilinear, 4 fill (4:3)\n"
        "  --pixel-aspect M  1 DOS 4:3 (default), 0 square pixels\n"
        "  --widescreen   wider game view (432px, more tiles visible)\n"
        "  --high-fps N   presentation rate: 0 (18.2 Hz), 60, 90, 120 or 144\n"
        "  --no-interpolate  alias for --interpolation 0\n"
        "  --interpolation N  smoothing 0..100 (0 snap, 100 full; default 100)\n"
        "  --interp-mode M  0 linear, 1 smoothstep, 2 ease-out (default 0)\n"
        "  --input-lag    show interpolation/response lag overlay (HUD menu)\n"
        "  --perf-overlay show per-stage performance timings (HUD menu)\n"
        "  --no-touch     hide the Android on-screen controls (physical pad)\n"
        "  --touch        show the Android on-screen controls (default)\n"
        "  --filter N     display filter: 0 none, 1 smooth, 2 CRT,\n"
        "                 3 CRT crisp, 4 CRT blurry\n"
        "  --blur N       smooth/CRT blur amount 0..100 (default 35)\n"
        "  --color-mode M 0 VGA (default), 1 EGA, 2 CGA\n"
        "  --ant-mode N    Ant Mode zoom 75..100 percent or off (default off;\n"
        "                 --playfield-zoom is a legacy alias)\n"
        "  --ant-sharpness N  bilinear sharpness 0..100 (default 0)\n"
        "  --renderer B   PS4 display backend: auto, videoout, gl or sdl\n"
#ifdef JILL_PS4
        "  --debug        console: show the FPS/profiler overlay\n"
#endif
        "  --fullscreen   start in exclusive fullscreen\n"
        "  --windowed     start windowed (default)\n"
        "  --borderless   start in borderless fullscreen\n"
        "  --resolution WxH  window/display size, or 'desktop' (default)\n"
        "  --hud          draw the original HUD panel art (default; F2 toggles)\n"
        "  --no-classic-hud  use the minimal HUD instead\n"
        "  --no-portrait  hide the character portrait beside level-title dialogs\n"
        "  --invincible   debug: the player takes no damage (F5 toggles)\n"
        "  --super-jump N cheat: treat N feathers (item 9) as carried, 0..15\n"
        "  --menu-theme N front-end theme: 0 port, N = N-th game's intro board\n"
        "  --hud-frame N  classic HUD art: 0 current, N = N-th game's shapes\n"
        "  --hud-panel NAME  select an external HUD panel (empty = default)\n"
        "  --hud-layout NAME select a .hudlayout from a pack/autoload\n"
        "  --menu-frame N menu border: -1 theme, 0 current, N = N-th game\n"
        "                 N beyond the game list = external border\n"
        "  --menu-font NAME  select an external font set\n"
        "  --splash N     start-up splash: -1 auto, 0 off, N = game N\n"
        "  --no-splash    disable the start-up splash sequence\n"
        "  --save N       debug: write save slot N after the run / on exit\n"
        "  --load N       debug: restore save slot N before the run\n"
        "  --fire-crouched  enhancement default: fire while crouched\n"
        "  --retain-items   enhancement default: keep keys/weapons between levels\n"
        "  --fast-dialogs   enhancement default: 4 chars/tick for captions/pages\n"
        "  --air-jump-buffer keep the original hold-jump-through-a-fall buffer\n"
        "                  (default; --no-air-jump-buffer disables it)\n"
        "  --minimap      draw a small board overview in the lower-right corner\n"
        "  --no-animated-water  freeze the 4-frame water tiles\n"
        "  --center-fish-shot  centre the fish form's shot vertically\n"
        "  --respawn N     death reset: 0 CHECKPT state (default), 1 level start, 2 none\n"
        "  --no-phoenix-water-death  let the phoenix pass waterfalls (splash only)\n"
        "  --throw-from-vines  allow throwing weapons while climbing vines\n"
        "  --turtle       Jill 3 TURTLE mode: run the game at half speed\n"
        "  --jill-look N   player look: 0 default, N = game N, -1 = external pack\n"
        "  --jill-colour N 0 = look's colours, 1..8 = custom suit presets\n"
        "  --items N      debug: start with N knives in the inventory\n"
        "  --gems N       debug: start with N gems in the inventory\n"
        "  --blade        debug: spawn one spinning blade in front of the player\n"
        "  --morph N      debug: transform (0 = normal, 4 frog, 5 bird, 6 spider, 7 fish)\n"
        "  --face N       debug: force facing -1 (left) or 1 (right)\n"
        "  --fire         debug: press throw once at the start\n"
        "  --text-page N  debug: open .vcl text page N (1 = How to Play)\n"
        "  --watch-tile N debug: print tile N's live record every tick (headless)\n"
        "  --max-knives N enhancement default: knife cap 3 or 5\n"
        "  --hud-bg N     HUD background palette index, 'suit' or 'vibrant'\n"
        "  --hud-text N   HUD label colour palette index (default 7)\n"
        "  --hud-health N HUD health colour 0-15, or 'original' (default)\n"
        "  --no-music     disable the OPL2/CMF music player\n"
        "  --music-volume N  music volume 0-100 (default 80)\n"
        "  --no-sfx       disable sampled sound effects\n"
        "  --sfx-volume N  effect volume 0-100 (default 80)\n"
        "  --pc-speaker   play effects as 1-bit PC-speaker square waves\n"
        "  --midi N       play music through system MIDI device N (-1 = OPL2)\n"
        "  --music-mode M combined music preset (default: nuked):\n"
        "                 nuked   - Nuked OPL3, song patches, full velocity\n"
        "                 fmopl   - fmopl core, song patches, full velocity\n"
        "                 worx    - Nuked OPL3, WORX patches, full velocity\n"
        "                 fmdrv   - fmopl, Creative patches, velocity/fades\n"
        "  --opl-core / --cmf-player / --patch-set  legacy aliases\n"
        "  --list-midi    print the system MIDI output devices and exit\n"
        "  --music-file NAME track for --dump-music (default: the game title track)\n"
        "  --music-seconds N seconds to render with --dump-music (default 10)\n"
        "  --dump-music FILE  render the current title track to a WAV and exit\n"
        "  --audio-check  open the audio device, play 1.5 s and report levels\n"
        "  --help\n");
}

}  // namespace

int main(int argc, char** argv) {
#ifdef JILL_ANDROID
    install_signal_handlers();
    jill_paths::trace("startup: native main entered");
#endif
#if defined(JILL_XBOX)
    // The Xbox has no console, and pdclib's stdout/stderr are pseudo streams
    // whose handle is INVALID_HANDLE_VALUE, so freopen() cannot redirect them.
    // Diagnostics go to the debug channel (xemu/Cxbx/XBDM) and to jill.log;
    // open_xbox_log() falls back to a writable folder if the XBE sits on a
    // read-only disc.
    open_xbox_log();
    jill_paths::trace("startup: log ready");
    jill_paths::trace("startup: data root %s", jill_paths::data_root().c_str());
    {
        std::string root_err;
        if (!jill_paths::ensure_data_root(root_err)) {
            jill_paths::trace("startup: %s", root_err.c_str());
            return 1;
        }
    }
#elif defined(JILL_PS4) || defined(JILL_VITA) || defined(JILL_ANDROID) || \
    defined(JILL_PSP)
    // The console filesystem root is read-only; create the writable game
    // folder and run from it before touching jill.ini or any asset path.
    {
        std::string root_err;
        if (!jill_paths::ensure_data_root(root_err)) {
            std::fprintf(stderr, "%s\n", root_err.c_str());
            return 1;
        }
    }
    jill_paths::trace("startup: data root %s", jill_paths::data_root().c_str());
#ifdef JILL_PSP
    // PSP homebrew often starts under-clocked.  Ask for full speed; some
    // firmware/loader combinations refuse 333 MHz on battery, so fall back.
    {
        const int rc333 = scePowerSetClockFrequency(333, 333, 180);
        const int rc = rc333 >= 0 ? rc333
                                  : scePowerSetClockFrequency(222, 222, 111);
        jill_paths::trace("startup: PSP clock rc333=%d rc=%d", rc333, rc);
    }
#endif
#endif
    // Make relative `games/`, `profiles/`, asset and save paths work when the
    // executable is launched from Explorer or another working directory.
    // The Xbox build has no chdir: every console path is resolved against the
    // data root instead.
#if defined(JILL_XBOX) || defined(JILL_PSP)
    // The PSP libc has no reliable chdir: every path is resolved against the
    // data root below, so do not depend on the process working directory.
    const std::string cfg_dir = jill_paths::data_root();
#else
    const std::string cfg_dir = config_directory(argc > 0 ? argv[0] : nullptr);
    if (!cfg_dir.empty()) {
        std::error_code ec;
        jill_fs::current_path(cfg_dir, ec);
    }
#endif
#if defined(JILL_PS4) || defined(JILL_VITA) || defined(JILL_ANDROID) || \
    defined(JILL_PSP)
    // There is no console on the console: keep a diagnostic log next to the
    // data so failures can be inspected over FTP.  Use the absolute path:
    // shadPS4 (among others) does not implement chdir, so the process working
    // directory cannot be trusted.
    const std::string log_path = jill_paths::resolve("jill.log");
    jill_paths::log_open(log_path);
    std::freopen(log_path.c_str(), "w", stdout);
    std::freopen(log_path.c_str(), "a", stderr);
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    jill_paths::trace("startup: log ready");
#if defined(JILL_PS4)
    // Turns a post-exit CE-34878-0 into a fatal.log line with the fault PC.
    install_ps4_fault_handlers();
    jill_paths::trace("startup: quit diag 4 (system blank before exit)");
#endif
    // std::set_terminate lives in NXDK's libxboxrt EH support, which pulls in
    // the MSVC exception machinery the Xbox build does not link (-fno-exceptions).
    std::set_terminate([] {
        jill_paths::trace("fatal: std::terminate (uncaught exception or abort)");
        std::abort();
    });
#endif
    Options opt;
    // jill.ini supplies the defaults; command-line arguments override it.
    IniFile ini;
    std::string ini_err;
    if (ini.load(jill_paths::resolve("jill.ini"), ini_err)) {
        opt.games_dir = ini.get("paths", "games", opt.games_dir);
        opt.profiles_dir = ini.get("paths", "profiles", opt.profiles_dir);
        opt.game = ini.get("game", "id", opt.game);
        opt.external_dir = ini.get("external", "dir", opt.external_dir);
        opt.pack = ini.get("external", "pack", opt.pack);
        opt.window_mode = ini.get_int("video", "window_mode", opt.window_mode);
        opt.scale = ini.get_int("video", "scale", opt.scale);
        opt.renderer = ini.get("video", "renderer", opt.renderer);
#if defined(JILL_PS4) || defined(JILL_XBOX) || defined(JILL_PSP)
        opt.debug = ini.get_bool("debug", "overlay", opt.debug);
        opt.ps4_quit_raw = ini.get_bool("debug", "quit_raw", opt.ps4_quit_raw);
#endif
        opt.resolution = ini.get_int("video", "resolution", opt.resolution);
        opt.high_fps = ini.get_int("video", "high_fps", opt.high_fps);
        opt.interpolate = ini.get_bool("video", "interpolate", opt.interpolate);
        opt.interp_pct = ini.get_int("video", "interpolation_pct",
                                     opt.interp_pct);
        if (opt.interp_pct < 0) opt.interp_pct = 0;
        if (opt.interp_pct > 100) opt.interp_pct = 100;
        opt.interp_mode = ini.get_int("video", "interp_mode", opt.interp_mode);
        if (opt.interp_mode < 0 || opt.interp_mode > 2) opt.interp_mode = 0;
        opt.interpolate = opt.interp_pct > 0;
        opt.classic_camera =
            ini.get_bool("video", "classic_camera", opt.classic_camera);
        opt.fps_counter = ini.get_bool("video", "fps_counter", opt.fps_counter);
        opt.input_lag = ini.get_bool("video", "input_lag", opt.input_lag);
        opt.perf_overlay =
            ini.get_bool("video", "perf_overlay", opt.perf_overlay);
        opt.splash = ini.get_int("video", "splash", opt.splash);
        const std::string filter = ini.get("video", "filter");
        if (!filter.empty()) {
            const std::string lf = ini_lower(filter);
            if (lf == "smooth") {
                opt.filter = 1;
            } else if (lf == "crt") {
                opt.filter = 2;
            } else if (lf == "crt crisp" || lf == "crt-crisp") {
                opt.filter = 3;
            } else if (lf == "crt blurry" || lf == "crt-blurry") {
                opt.filter = 4;
            } else {
                opt.filter = std::atoi(filter.c_str());
            }
            if (opt.filter < 0 || opt.filter > 4) {
                opt.filter = 0;
            }
        }
        opt.blur = ini.get_int("video", "blur", opt.blur);
        if (opt.blur < 0) opt.blur = 0;
        if (opt.blur > 100) opt.blur = 100;
        const std::string color = ini.get("video", "color_mode");
        if (!color.empty()) {
            const std::string lc = ini_lower(color);
            if (lc == "ega") {
                opt.color_mode = 1;
            } else if (lc == "cga") {
                opt.color_mode = 2;
            } else {
                opt.color_mode = std::atoi(color.c_str());
            }
            if (opt.color_mode < 0 || opt.color_mode > 2) {
                opt.color_mode = 0;
            }
        }
        // "Ant Mode" keeps the old key as a fallback for existing inis.
        const std::string ant_mode = ini.get(
            "video", "ant_mode",
            ini.get("video", "playfield_zoom", ""));
        if (!ant_mode.empty()) {
            const std::string la = ini_lower(ant_mode);
            opt.playfield_zoom = la == "off" ? 100 : std::atoi(ant_mode.c_str());
        }
        if (opt.playfield_zoom < 75) opt.playfield_zoom = 75;
        if (opt.playfield_zoom > 100) opt.playfield_zoom = 100;
        opt.ant_sharpness = ini.get_int("video", "ant_sharpness",
                                        opt.ant_sharpness);
        if (opt.ant_sharpness < 0) opt.ant_sharpness = 0;
        if (opt.ant_sharpness > 100) opt.ant_sharpness = 100;
        const std::string scaler = ini.get("video", "scaler");
        if (!scaler.empty()) {
            const std::string ls = ini_lower(scaler);
            if (ls == "integer") {
                opt.scaler = 0;
            } else if (ls == "fractional" || ls == "fractional nearest") {
                opt.scaler = 1;
            } else if (ls == "vertical" || ls == "vertical bilinear") {
                opt.scaler = 2;
            } else if (ls == "bilinear" || ls == "full bilinear") {
                opt.scaler = 3;
            } else if (ls == "fill" || ls == "4:3" || ls == "stretch") {
                opt.scaler = 4;
            } else {
                opt.scaler = std::atoi(scaler.c_str());
            }
            if (opt.scaler < 0 || opt.scaler > 4) {
                opt.scaler = 0;
            }
        }
        opt.pixel_aspect =
            ini.get_bool("video", "pixel_aspect", opt.pixel_aspect != 0) ? 1 : 0;
        const std::string aspect = ini_lower(ini.get("video", "pixel_aspect"));
        if (!aspect.empty()) {
            if (aspect == "square" || aspect == "0") {
                opt.pixel_aspect = 0;
            } else if (aspect == "dos" || aspect == "4:3" || aspect == "1") {
                opt.pixel_aspect = 1;
            }
        }
        opt.widescreen = ini.get_bool("video", "widescreen", opt.widescreen);
        opt.hud_classic = ini.get_bool("hud", "classic", opt.hud_classic);
        opt.hud_hidden = ini.get_bool("hud", "hidden", opt.hud_hidden);
        opt.hud_portrait = ini.get_bool("hud", "portrait", opt.hud_portrait);
        opt.hud_frame = ini.get_int("hud", "frame", opt.hud_frame);
        opt.hud_panel = ini.get("hud", "panel", opt.hud_panel);
        opt.hud_layout = ini.get("hud", "layout", opt.hud_layout);
        opt.menu_frame = ini.get_int("menus", "frame", opt.menu_frame);
        opt.menu_font = ini.get("menus", "font", opt.menu_font);
        const std::string bg = ini.get("hud", "background");
        if (!bg.empty()) {
            const std::string lb = ini_lower(bg);
            if (lb == "suit") {
                opt.hud_bg = -2;
            } else if (lb == "vibrant") {
                opt.hud_bg = -3;
            } else {
                opt.hud_bg = std::atoi(bg.c_str());
            }
        }
        opt.hud_text = ini.get_int("hud", "text", opt.hud_text) & 0xFF;
        opt.hud_font_scale = ini.get_int("hud", "font_scale", opt.hud_font_scale);
        const std::string health = ini.get("hud", "health");
        if (!health.empty()) {
            if (ini_lower(health) == "original") {
                opt.hud_health = -1;
            } else {
                opt.hud_health = std::atoi(health.c_str()) & 0x0F;
            }
        }
        opt.music = ini.get_bool("audio", "music", opt.music);
        opt.music_volume = ini.get_int("audio", "volume", opt.music_volume);
        opt.sfx = ini.get_bool("audio", "sfx", opt.sfx);
        opt.sfx_volume = ini.get_int("audio", "sfx_volume", opt.sfx_volume);
        opt.pc_speaker = ini.get_bool("audio", "pc_speaker", opt.pc_speaker);
        opt.midi_device =
            ini.get_int("audio", "midi_device", opt.midi_device);
        const std::string music_mode = ini.get("audio", "music_mode");
        if (!music_mode.empty()) {
            const std::string mm = ini_lower(music_mode);
            if (mm == "fmopl" || mm == "1") {
                opt.music_mode = 1;
            } else if (mm == "worx" || mm == "2") {
                opt.music_mode = 2;
            } else if (mm == "fmdrv" || mm == "3") {
                opt.music_mode = 3;
            } else {
                opt.music_mode = 0;
            }
        } else {
            // Legacy three-key configuration, folded into one preset.
            const int old_core = ini.get_int("audio", "opl_core", 0);
            const std::string cmf_player = ini.get("audio", "cmf_player");
            const std::string patch_set = ini.get("audio", "patch_set");
            const bool old_fmdrv = ini_lower(cmf_player) == "fmdrv";
            const bool old_worx_patches = ini_lower(patch_set) == "worx";
            const bool old_creative = ini_lower(patch_set) == "creative";
            if (old_fmdrv && old_creative) {
                opt.music_mode = 3;
            } else if (old_worx_patches) {
                opt.music_mode = 2;
            } else if (old_core == 1) {
                opt.music_mode = 1;
            }
        }
        opt.fire_crouched = ini.get_bool("gameplay", "fire_crouched",
                                         opt.fire_crouched);
        opt.max_knives = ini.get_int("gameplay", "max_knives", opt.max_knives);
        opt.retain_items = ini.get_bool("gameplay", "retain_items",
                                        opt.retain_items);
        opt.fast_dialogs = ini.get_bool("gameplay", "fast_dialogs",
                                        opt.fast_dialogs);
        opt.air_jump_buffer = ini.get_bool("gameplay", "air_jump_buffer",
                                           opt.air_jump_buffer);
        opt.minimap = ini.get_bool("gameplay", "minimap", opt.minimap);
        // Editor: D-pad text entry (PC option, always on for consoles).
        textkey::set_pad_keyboard_enabled(
            ini.get_bool("editor", "pad_text", textkey::pad_keyboard_enabled()));
        opt.touch = ini.get_bool("touch", "enabled", opt.touch);
        opt.animated_water = ini.get_bool("gameplay", "animated_water",
                                          opt.animated_water);
        opt.center_fish_shot = ini.get_bool("gameplay", "center_fish_shot",
                                            opt.center_fish_shot);
        opt.respawn_mode =
            ini.get_int("gameplay", "respawn_mode", opt.respawn_mode);
        opt.phoenix_water_death = ini.get_bool(
            "gameplay", "phoenix_water_death", opt.phoenix_water_death);
        opt.throw_from_vines = ini.get_bool("gameplay", "throw_from_vines",
                                            opt.throw_from_vines);
        opt.turtle = ini.get_bool("gameplay", "turtle", opt.turtle);
        opt.hud_damage_flash = ini.get_bool("gameplay", "hud_flash",
                                            opt.hud_damage_flash);
        opt.jill_damage_flash = ini.get_bool("gameplay", "jill_flash",
                                             opt.jill_damage_flash);
        opt.player_look = ini.get_int("gameplay", "player_look", opt.player_look);
        opt.player_suit = ini.get_int("gameplay", "player_suit", opt.player_suit);
        opt.data_paths = ini.section("paths");
        opt.menu_theme = ini.get_int("gameplay", "menu_theme", opt.menu_theme);
    }
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto value = [&](const char* what) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--game") {
            opt.game = value("--game");
        } else if (a == "--games") {
            opt.games_dir = value("--games");
        } else if (a == "--profiles") {
            opt.profiles_dir = value("--profiles");
        } else if (a == "--list-games") {
            opt.list_games = true;
        } else if (a == "--external") {
            opt.external_dir = value("--external");
        } else if (a == "--pack") {
            opt.pack = value("--pack");
        } else if (a == "--list-packs") {
            opt.list_packs = true;
        } else if (a == "--episode") {
            opt.episode = std::atoi(value("--episode"));
            opt.game.clear();  // explicit episode overrides jill.ini's game id
        } else if (a == "--data") {
            opt.data_dir = value("--data");
        } else if (a == "--board") {
            opt.board = value("--board");
        } else if (a == "--palette") {
            opt.palette = value("--palette");
        } else if (a == "--ticks") {
            opt.ticks = std::atoi(value("--ticks"));
        } else if (a == "--dump") {
            opt.dump = value("--dump");
        } else if (a == "--dump-splash") {
            opt.dump_splash = value("--dump-splash");
        } else if (a == "--dump-objects") {
            opt.dump_objects = value("--dump-objects");
        } else if (a == "--dump-map") {
            opt.dump_map = value("--dump-map");
        } else if (a == "--classic-camera") {
            opt.classic_camera = true;
        } else if (a == "--no-classic-camera") {
            opt.classic_camera = false;
        } else if (a == "--camera") {
            const char* v = value("--camera");
            opt.camera_x = std::atoi(v);
            const char* comma = std::strchr(v, ',');
            opt.camera_y = comma ? std::atoi(comma + 1) : -1;
        } else if (a == "--start") {
            const char* v = value("--start");
            opt.start_x = std::atoi(v);
            const char* comma = std::strchr(v, ',');
            opt.start_y = comma ? std::atoi(comma + 1) : -1;
            if (opt.start_x < 0 || opt.start_y < 0) {
                std::fprintf(stderr, "--start needs X,Y\n");
                return 2;
            }
        } else if (a == "--level") {
            opt.level = std::atoi(value("--level"));
            if (opt.level < 0) {
                opt.level = 0;
            }
        } else if (a == "--macro") {
            opt.macro_file = value("--macro");
        } else if (a == "--input-lag") {
            opt.input_lag = true;
        } else if (a == "--perf-overlay") {
            opt.perf_overlay = true;
        } else if (a == "--scale") {
            opt.scale = std::atoi(value("--scale"));
        } else if (a == "--scaler") {
            const char* v = value("--scaler");
            if (std::strcmp(v, "integer") == 0) {
                opt.scaler = 0;
            } else if (std::strcmp(v, "fractional") == 0) {
                opt.scaler = 1;
            } else if (std::strcmp(v, "vertical") == 0) {
                opt.scaler = 2;
            } else if (std::strcmp(v, "bilinear") == 0) {
                opt.scaler = 3;
            } else if (std::strcmp(v, "fill") == 0 ||
                       std::strcmp(v, "4:3") == 0) {
                opt.scaler = 4;
            } else {
                opt.scaler = std::atoi(v);
            }
            if (opt.scaler < 0 || opt.scaler > 4) {
                opt.scaler = 0;
            }
        } else if (a == "--pixel-aspect") {
            const char* v = value("--pixel-aspect");
            if (std::strcmp(v, "square") == 0) {
                opt.pixel_aspect = 0;
            } else if (std::strcmp(v, "dos") == 0 ||
                       std::strcmp(v, "4:3") == 0) {
                opt.pixel_aspect = 1;
            } else {
                opt.pixel_aspect = std::atoi(v) ? 1 : 0;
            }
        } else if (a == "--widescreen") {
            opt.widescreen = true;
        } else if (a == "--high-fps") {
            opt.high_fps = std::atoi(value("--high-fps"));
        } else if (a == "--interpolation") {
            opt.interp_pct = std::atoi(value("--interpolation"));
            if (opt.interp_pct < 0) opt.interp_pct = 0;
            if (opt.interp_pct > 100) opt.interp_pct = 100;
            opt.interpolate = opt.interp_pct > 0;
        } else if (a == "--interp-mode") {
            opt.interp_mode = std::atoi(value("--interp-mode"));
            if (opt.interp_mode < 0 || opt.interp_mode > 2) opt.interp_mode = 0;
        } else if (a == "--no-interpolate") {
            opt.interp_pct = 0;
            opt.interpolate = false;
        } else if (a == "--no-touch") {
            opt.touch = false;
        } else if (a == "--touch") {
            opt.touch = true;
        } else if (a == "--filter") {
            const char* v = value("--filter");
            if (std::strcmp(v, "smooth") == 0) {
                opt.filter = 1;
            } else if (std::strcmp(v, "crt") == 0) {
                opt.filter = 2;
            } else if (std::strcmp(v, "crt-crisp") == 0 ||
                       std::strcmp(v, "crisptv") == 0) {
                opt.filter = 3;
            } else if (std::strcmp(v, "crt-blurry") == 0 ||
                       std::strcmp(v, "blurrycrt") == 0) {
                opt.filter = 4;
            } else {
                opt.filter = std::atoi(v);
            }
            if (opt.filter < 0 || opt.filter > 4) {
                opt.filter = 0;
            }
        } else if (a == "--blur") {
            opt.blur = std::atoi(value("--blur"));
            if (opt.blur < 0) opt.blur = 0;
            if (opt.blur > 100) opt.blur = 100;
        } else if (a == "--color-mode") {
            const char* v = value("--color-mode");
            if (std::strcmp(v, "ega") == 0) {
                opt.color_mode = 1;
            } else if (std::strcmp(v, "cga") == 0) {
                opt.color_mode = 2;
            } else {
                opt.color_mode = std::atoi(v);
            }
            if (opt.color_mode < 0 || opt.color_mode > 2) {
                opt.color_mode = 0;
            }
        } else if (a == "--ant-mode" || a == "--playfield-zoom") {
            const char* name = a == "--ant-mode" ? "--ant-mode"
                                                 : "--playfield-zoom";
            const char* z = value(name);
            opt.playfield_zoom = std::strcmp(z, "off") == 0
                                     ? 100
                                     : std::atoi(z);
            if (opt.playfield_zoom < 75) opt.playfield_zoom = 75;
            if (opt.playfield_zoom > 100) opt.playfield_zoom = 100;
        } else if (a == "--ant-sharpness") {
            opt.ant_sharpness = std::atoi(value("--ant-sharpness"));
            if (opt.ant_sharpness < 0 || opt.ant_sharpness > 100) {
                opt.ant_sharpness = 0;
            }
        } else if (a == "--renderer") {
            opt.renderer = value("--renderer");
#if defined(JILL_PS4) || defined(JILL_XBOX) || defined(JILL_PSP)
        } else if (a == "--debug") {
            opt.debug = true;
#endif
        } else if (a == "--fullscreen") {
            opt.fullscreen = true;
            opt.window_mode = 1;
        } else if (a == "--windowed") {
            opt.window_mode = 0;
        } else if (a == "--borderless") {
            opt.window_mode = 2;
        } else if (a == "--resolution") {
            const char* v = value("--resolution");
            if (std::strcmp(v, "desktop") != 0) {
                int w = 0;
                int h = 0;
                if (std::sscanf(v, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) {
                    std::fprintf(stderr, "--resolution needs WxH or 'desktop'\n");
                    return 2;
                }
                opt.resolution_w = w;
                opt.resolution_h = h;
            }
        } else if (a == "--hud") {
            opt.hud_classic = true;
        } else if (a == "--no-classic-hud") {
            opt.hud_classic = false;
        } else if (a == "--no-hud") {
            opt.hud_hidden = true;
        } else if (a == "--hud-visible") {
            opt.hud_hidden = false;
        } else if (a == "--hud-flash") {
            opt.hud_damage_flash = true;
        } else if (a == "--no-hud-flash") {
            opt.hud_damage_flash = false;
        } else if (a == "--jill-flash") {
            opt.jill_damage_flash = true;
        } else if (a == "--no-jill-flash") {
            opt.jill_damage_flash = false;
        } else if (a == "--no-portrait") {
            opt.hud_portrait = false;
        } else if (a == "--portrait") {
            opt.hud_portrait = true;
        } else if (a == "--invincible") {
            opt.invincible = true;
        } else if (a == "--super-jump") {
            int n = 15;  // bare flag = the strongest allowed setting
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') {
                n = std::atoi(argv[++i]);
            }
            opt.super_jump = (n < 0) ? 0 : (n > 15 ? 15 : n);
        } else if (a == "--menu-theme") {
            int n = std::atoi(value("--menu-theme"));
            opt.menu_theme = (n < 0) ? 0 : (n > 3 ? 3 : n);
        } else if (a == "--hud-frame") {
            int n = std::atoi(value("--hud-frame"));
            opt.hud_frame = (n < 0) ? 0 : (n > 16 ? 16 : n);
        } else if (a == "--hud-panel") {
            opt.hud_panel = value("--hud-panel");
        } else if (a == "--hud-layout") {
            opt.hud_layout = value("--hud-layout");
        } else if (a == "--menu-frame") {
            int n = std::atoi(value("--menu-frame"));
            opt.menu_frame = (n < -1) ? -1 : (n > 79 ? 79 : n);
        } else if (a == "--menu-font") {
            opt.menu_font = value("--menu-font");
        } else if (a == "--splash") {
            int n = std::atoi(value("--splash"));
            opt.splash = (n < -1) ? -1 : n;
        } else if (a == "--no-splash") {
            opt.splash = 0;
        } else if (a == "--save") {
            opt.save_slot = std::atoi(value("--save"));
        } else if (a == "--load") {
            opt.load_slot = std::atoi(value("--load"));
        } else if (a == "--fire-crouched") {
            opt.fire_crouched = true;
        } else if (a == "--retain-items") {
            opt.retain_items = true;
        } else if (a == "--fast-dialogs") {
            opt.fast_dialogs = true;
        } else if (a == "--air-jump-buffer") {
            opt.air_jump_buffer = true;
        } else if (a == "--no-air-jump-buffer") {
            opt.air_jump_buffer = false;
        } else if (a == "--minimap") {
            opt.minimap = true;
        } else if (a == "--no-animated-water") {
            opt.animated_water = false;
        } else if (a == "--center-fish-shot") {
            opt.center_fish_shot = true;
        } else if (a == "--respawn") {
            opt.respawn_mode = std::atoi(value("--respawn"));
        } else if (a == "--no-phoenix-water-death") {
            opt.phoenix_water_death = false;
        } else if (a == "--throw-from-vines") {
            opt.throw_from_vines = true;
        } else if (a == "--turtle") {
            opt.turtle = true;
        } else if (a == "--jill-look") {
            opt.player_look = std::atoi(value("--jill-look"));
        } else if (a == "--jill-colour") {
            opt.player_suit = std::atoi(value("--jill-colour"));
        } else if (a == "--items") {
            opt.items = std::atoi(value("--items"));
        } else if (a == "--gems") {
            opt.gems = std::atoi(value("--gems"));
        } else if (a == "--blade") {
            opt.blade = true;
        } else if (a == "--morph") {
            opt.morph = std::atoi(value("--morph"));
        } else if (a == "--face") {
            opt.face = std::atoi(value("--face"));
        } else if (a == "--fire") {
            opt.fire = true;
        } else if (a == "--text-page") {
            opt.text_page = std::atoi(value("--text-page"));
        } else if (a == "--watch-tile") {
            opt.watch_tile = std::atoi(value("--watch-tile"));
        } else if (a == "--max-knives") {
            opt.max_knives = std::atoi(value("--max-knives"));
        } else if (a == "--hud-bg") {
            const char* v = value("--hud-bg");
            if (std::strcmp(v, "suit") == 0) {
                opt.hud_bg = -2;
            } else if (std::strcmp(v, "vibrant") == 0) {
                opt.hud_bg = -3;
            } else {
                opt.hud_bg = std::atoi(v);
            }
        } else if (a == "--hud-text") {
            opt.hud_text = std::atoi(value("--hud-text")) & 0xFF;
        } else if (a == "--hud-health") {
            const char* v = value("--hud-health");
            if (std::strcmp(v, "original") == 0) {
                opt.hud_health = -1;
            } else {
                opt.hud_health = std::atoi(v) & 0x0F;
            }
        } else if (a == "--no-music") {
            opt.music = false;
        } else if (a == "--music-volume") {
            opt.music_volume = std::atoi(value("--music-volume"));
        } else if (a == "--no-sfx") {
            opt.sfx = false;
        } else if (a == "--sfx-volume") {
            opt.sfx_volume = std::atoi(value("--sfx-volume"));
        } else if (a == "--pc-speaker") {
            opt.pc_speaker = true;
        } else if (a == "--midi") {
            opt.midi_device = std::atoi(value("--midi"));
            if (opt.midi_device < -1) {
                opt.midi_device = -1;
            }
        } else if (a == "--music-mode") {
            const std::string v = value("--music-mode");
            if (v == "fmopl" || v == "1") {
                opt.music_mode = 1;
            } else if (v == "worx" || v == "2") {
                opt.music_mode = 2;
            } else if (v == "fmdrv" || v == "3") {
                opt.music_mode = 3;
            } else {
                opt.music_mode = 0;
            }
        } else if (a == "--opl-core") {
            // Legacy alias: only the core is forced, other settings stay.
            if (std::atoi(value("--opl-core")) == 1) {
                opt.music_mode = 1;
            } else {
                opt.music_mode = 0;
            }
        } else if (a == "--cmf-player" || a == "--patch-set") {
            // Legacy aliases: fold into the matching full preset.
            const std::string v = value(a.c_str());
            if (a == "--cmf-player" && (v == "fmdrv" || v == "0")) {
                opt.music_mode = 3;
            } else if (v == "worx" || v == "1") {
                opt.music_mode = 2;
            }
        } else if (a == "--list-midi") {
            opt.list_midi = true;
        } else if (a == "--music-file") {
            opt.music_file = value("--music-file");
        } else if (a == "--music-seconds") {
            opt.music_seconds = parse_seconds(value("--music-seconds"));
        } else if (a == "--dump-music") {
            opt.dump_music = value("--dump-music");
        } else if (a == "--audio-check") {
            opt.audio_check = true;
        } else if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
            usage();
            return 2;
        }
    }
#if defined(JILL_PS4) || defined(JILL_VITA) || defined(JILL_ANDROID) || \
    defined(JILL_XBOX) || defined(JILL_PSP)
    // Make every configured path absolute under the console data root.
    // shadPS4 and some loaders stub chdir, so relative paths are not
    // dependable even though we still attempt the chdir above.
    opt.games_dir = jill_paths::resolve(opt.games_dir);
    opt.profiles_dir = jill_paths::resolve(opt.profiles_dir);
    opt.external_dir = jill_paths::resolve(opt.external_dir);
    opt.data_dir = jill_paths::resolve(opt.data_dir);
    opt.palette = jill_paths::resolve(opt.palette);
    for (auto& entry : opt.data_paths) {
        entry.second = jill_paths::resolve(entry.second);
    }
    // A jill.ini copied from Windows usually carries D:/Emu/... asset paths.
    // Those never exist in the PS4 namespace, so fall back to the local folders
    // under /data/JillEX instead of failing to find any game.  Absolute POSIX
    // paths that do exist (USB storage, for example) are kept.
    auto has_drive_letter = [](const std::string& p) {
        return p.size() >= 2 && p[1] == ':' &&
               ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z'));
    };
    auto fix_asset_dir = [&](std::string& value, const std::string& fallback) {
        if (!value.empty() &&
            (has_drive_letter(value) || !jill_paths::exists(value))) {
            value = fallback;
        }
    };
    fix_asset_dir(opt.games_dir, jill_paths::resolve("games"));
    fix_asset_dir(opt.profiles_dir, jill_paths::resolve("profiles"));
    fix_asset_dir(opt.external_dir, jill_paths::resolve("external"));
    for (auto& entry : opt.data_paths) {
        if (entry.first == "games" || entry.first == "profiles") {
            continue;
        }
        if (!entry.second.empty() &&
            (has_drive_letter(entry.second) ||
             !jill_paths::exists(entry.second))) {
            entry.second.clear();  // use the manifest's local default
        }
    }
#endif
    if (opt.scale < 1 || opt.scale > 10) {
        opt.scale = 3;
    }
    if (opt.scaler < 0 || opt.scaler > 4) {
        opt.scaler = 0;
    }
    opt.pixel_aspect = opt.pixel_aspect ? 1 : 0;
    jill_paths::trace("startup: games=%s profiles=%s external=%s renderer=%s",
                      opt.games_dir.c_str(), opt.profiles_dir.c_str(),
                      opt.external_dir.c_str(), opt.renderer.c_str());
    opt.stereo = 0;  // stereo display is currently disabled
    // Console builds die silently when something throws: an uncaught exception
    // calls std::terminate, and the loader reports nothing at all.  Report it
    // in jill.log instead of vanishing.
    int rc = 0;
    JILL_TRY {
        rc = run_app(opt);
    } JILL_CATCH(const std::exception& e) {
        jill_paths::trace("fatal: exception: %s", JILL_EXC_TEXT(e));
        rc = 1;
    } JILL_CATCH(...) {
        jill_paths::trace("fatal: unknown exception");
        rc = 1;
    }
#ifdef JILL_PS4
    // The devices are already closed and saves/config flushed.  Ask the
    // system service to take the title down; if that call is unavailable,
    // returning through the CRT is the exit path retail apps use.  A raw
    // _exit() bypasses the loader's shutdown handshake and was what produced
    // CE-34878-0.
    jill_paths::trace("startup: exiting (rc=%d)", rc);
    ps4_request_quit();
    return rc;
#elif defined(JILL_ANDROID)
    jill_paths::trace("startup: SDL_main returning rc=%d", rc);
    if (rc != 0) {
        android_show_startup_error(rc);
    }
    return rc;
#else
    return rc;
#endif
}

