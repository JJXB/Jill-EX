#include "png.h"

// external.cpp (linked from the engine core) already provides the stb_image
// implementation, so this translation unit only uses its declarations.
#include "third_party/stb_image.h"

#include "third_party/miniz.h"

#include <cstdio>
#include <cstring>

bool png_load(const std::string& path, std::vector<uint8_t>& rgba,
              int& width, int& height, std::string& err) {
    int w = 0;
    int h = 0;
    int comp = 0;
    stbi_uc* data = stbi_load(path.c_str(), &w, &h, &comp, 4);
    if (!data) {
        err = "cannot load PNG " + path + ": " + stbi_failure_reason();
        return false;
    }
    rgba.assign(data, data + static_cast<size_t>(w) * h * 4);
    stbi_image_free(data);
    width = w;
    height = h;
    return true;
}

namespace {

void put_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void put_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

void png_chunk(std::vector<uint8_t>& out, const char type[4],
               const uint8_t* data, size_t len) {
    put_be32(out, static_cast<uint32_t>(len));
    const size_t type_at = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data, data + len);
    uint32_t crc = mz_crc32(0, out.data() + type_at, 4);
    if (len) {
        crc = mz_crc32(crc, data, static_cast<mz_ulong>(len));
    }
    put_be32(out, crc);
}

}  // namespace

bool png_save(const std::string& path, const uint8_t* rgba, int width,
              int height, std::string& err) {
    if (width <= 0 || height <= 0 || !rgba) {
        err = "empty image";
        return false;
    }
    const size_t raw_size = static_cast<size_t>(height) *
                            (1 + static_cast<size_t>(width) * 4);
    std::vector<uint8_t> raw(raw_size);
    for (int y = 0; y < height; ++y) {
        uint8_t* row = raw.data() + static_cast<size_t>(y) *
                                        (1 + static_cast<size_t>(width) * 4);
        row[0] = 0;  // filter: none
        std::memcpy(row + 1,
                    rgba + static_cast<size_t>(y) * width * 4,
                    static_cast<size_t>(width) * 4);
    }

    mz_ulong compressed_len = mz_compressBound(
        static_cast<mz_ulong>(raw_size));
    std::vector<uint8_t> compressed(compressed_len);
    const int zr = mz_compress2(compressed.data(), &compressed_len,
                                raw.data(), static_cast<mz_ulong>(raw_size),
                                Z_DEFAULT_COMPRESSION);
    if (zr != MZ_OK) {
        err = "zlib compression failed";
        return false;
    }
    compressed.resize(compressed_len);

    std::vector<uint8_t> file;
    const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    file.insert(file.end(), sig, sig + 8);
    uint8_t ihdr[13];
    put_be32(ihdr, static_cast<uint32_t>(width));
    put_be32(ihdr + 4, static_cast<uint32_t>(height));
    ihdr[8] = 8;   // bit depth
    ihdr[9] = 6;   // colour type: RGBA
    ihdr[10] = 0;  // compression
    ihdr[11] = 0;  // filter
    ihdr[12] = 0;  // interlace
    png_chunk(file, "IHDR", ihdr, sizeof(ihdr));
    png_chunk(file, "IDAT", compressed.data(), compressed.size());
    png_chunk(file, "IEND", nullptr, 0);

    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        err = "cannot write " + path;
        return false;
    }
    const size_t written = std::fwrite(file.data(), 1, file.size(), f);
    std::fclose(f);
    if (written != file.size()) {
        err = "short write on " + path;
        return false;
    }
    return true;
}
