#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Minimal PNG I/O shared by the Jill Studio asset import/export commands.
// Decoding uses the engine's bundled stb_image; encoding is a small RGBA8
// writer on top of the bundled miniz zlib (no extra dependency).
bool png_load(const std::string& path, std::vector<uint8_t>& rgba,
              int& width, int& height, std::string& err);
bool png_save(const std::string& path, const uint8_t* rgba, int width,
              int height, std::string& err);
