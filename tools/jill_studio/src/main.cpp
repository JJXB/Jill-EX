#include <SDL.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "studio.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    const std::string cfg =
        jill_studio::config_directory(argc > 0 ? argv[0] : nullptr);
    if (!cfg.empty()) {
        std::error_code ec;
        fs::current_path(cfg, ec);
    }

    StudioOptions opt;
    auto value = [&](int& i, const char* what) -> const char* {
        if (i + 1 >= argc) {
            std::fprintf(stderr, "%s needs a value\n", what);
            std::exit(2);
        }
        return argv[++i];
    };
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--game") {
            opt.game = value(i, "--game");
        } else if (a == "--board") {
            opt.board = value(i, "--board");
        } else if (a == "--data") {
            opt.data_dir = value(i, "--data");
        } else if (a == "--games") {
            opt.games_dir = value(i, "--games");
        } else if (a == "--profiles") {
            opt.profiles_dir = value(i, "--profiles");
        } else if (a == "--out") {
            opt.out_dir = value(i, "--out");
        } else if (a == "--jill-exe") {
            opt.jill_exe = value(i, "--jill-exe");
        } else if (a == "--scale") {
            opt.window_scale = std::atoi(value(i, "--scale"));
        } else if (a == "--widescreen") {
            opt.widescreen = true;
        } else if (a == "--music-seconds") {
            opt.music_seconds = std::atof(value(i, "--music-seconds"));
        } else if (a == "--selftest") {
            opt.selftest = true;
        } else if (a == "--help" || a == "-h") {
            jill_studio::usage();
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
            jill_studio::usage();
            return 2;
        }
    }
    if (opt.window_scale < 1) {
        opt.window_scale = 1;
    }

    std::string err;
    int rc = 0;
    {
        Studio studio;
        if (!studio.init(opt, err)) {
            std::fprintf(stderr, "jill_studio: %s\n", err.c_str());
#ifdef _WIN32
            // A GUI runner closes its console immediately on exit; show the
            // reason instead of appearing to open and quit for no reason.
            MessageBoxA(nullptr, err.c_str(), "Jill Studio - startup failed",
                        MB_OK | MB_ICONERROR);
#endif
            rc = 2;
        } else {
            rc = studio.run();
        }
    }
    SDL_Quit();
    return rc;
}
