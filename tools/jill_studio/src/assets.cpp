#include "assets.h"

#include "png.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

#include "framebuffer.h"
#include "textpages.h"
#include "tiles.h"

namespace fs = std::filesystem;
namespace ja = jill_assets;

namespace jill_assets {
namespace {

constexpr int kShaEntries = 128;
constexpr int kVclSlots = 50;
constexpr int kVclPages = 40;
constexpr int kFontEntry = 2;
constexpr int kPortraitEntry = 24;
constexpr uint32_t kVclDataStart = 0x280;

bool read_file(const std::string& path, std::vector<uint8_t>& out,
               std::string& err) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        err = "cannot open " + path;
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n < 0) {
        std::fclose(f);
        err = "cannot size " + path;
        return false;
    }
    out.resize(static_cast<size_t>(n));
    const size_t got = out.empty() ? 0
                                   : std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    if (got != out.size()) {
        err = "short read on " + path;
        return false;
    }
    return true;
}

bool write_file(const std::string& path, const uint8_t* data, size_t len,
                std::string& err) {
    std::error_code ec;
    const fs::path p(path);
    if (p.has_parent_path() && !p.parent_path().empty()) {
        fs::create_directories(p.parent_path(), ec);
    }
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        err = "cannot write " + path;
        return false;
    }
    const size_t written = len ? std::fwrite(data, 1, len, f) : 0;
    std::fclose(f);
    if (written != len) {
        err = "short write on " + path;
        return false;
    }
    return true;
}

bool write_text(const std::string& path, const std::string& text,
                std::string& err) {
    return write_file(path, reinterpret_cast<const uint8_t*>(text.data()),
                      text.size(), err);
}

void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 24));
}
void put32_into(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    if (at + 4 > v.size()) {
        return;
    }
    v[at + 0] = static_cast<uint8_t>(x);
    v[at + 1] = static_cast<uint8_t>(x >> 8);
    v[at + 2] = static_cast<uint8_t>(x >> 16);
    v[at + 3] = static_cast<uint8_t>(x >> 24);
}
uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// --- SHA ------------------------------------------------------------------
struct ShaDoc {
    std::vector<uint8_t> file;
    uint32_t offsets[kShaEntries] = {};
    uint16_t sizes[kShaEntries] = {};
};

struct FrameInfo {
    int w = 0;
    int h = 0;
    int opcode = 0;
    size_t payload_off = 0;  // absolute offset into the SHA file
    size_t payload_len = 0;
};

struct EntryView {
    bool valid = false;
    int frame_count = 0;
    int src_bpp = 0;
    int flags = 0;
    std::vector<uint32_t> palette;
    std::vector<FrameInfo> frames;
    bool has_trailing = false;
    FrameInfo trailing;
};

bool sha_load(const std::string& path, ShaDoc& doc, std::string& err) {
    if (!read_file(path, doc.file, err)) {
        return false;
    }
    if (doc.file.size() < 0x300) {
        err = path + " is not a .sha file";
        return false;
    }
    for (int i = 0; i < kShaEntries; ++i) {
        doc.offsets[i] = rd32(doc.file.data() + i * 4);
        doc.sizes[i] = rd16(doc.file.data() + 0x200 + i * 2);
    }
    return true;
}

bool sha_save(const std::string& path, const ShaDoc& doc, std::string& err) {
    return write_file(path, doc.file.data(), doc.file.size(), err);
}

// Parse one entry's header/palette/frames from a SHA document.  Used by both
// the exporters (to read palette indices) and the importers (to replace a
// frame payload in place).
bool sha_parse_entry(const ShaDoc& doc, int index, EntryView& out) {
    if (index < 0 || index >= kShaEntries) {
        return false;
    }
    const uint32_t off = doc.offsets[index];
    const uint16_t size = doc.sizes[index];
    if (size < 11 || static_cast<size_t>(off) + size > doc.file.size()) {
        return false;
    }
    const uint8_t* d = doc.file.data() + off;
    size_t p = 0;
    out.frame_count = d[p++];
    p += 2;  // unk1
    p += 6;  // size_2bpp / size_4bpp / size_8bpp
    out.src_bpp = d[p++];
    out.flags = rd16(d + p);
    p += 2;
    out.palette.clear();
    if ((out.flags & 1) == 0 && out.src_bpp < 8 && out.src_bpp >= 0) {
        const int count = 1 << out.src_bpp;
        for (int i = 0; i < count && p + 4 <= size; ++i) {
            out.palette.push_back(rd32(d + p));
            p += 4;
        }
    }
    auto parse_frame = [&](FrameInfo& f) -> bool {
        if (p + 3 > size) {
            return false;
        }
        f.w = d[p++];
        f.h = d[p++];
        f.opcode = d[p++];
        f.payload_off = off + p;
        f.payload_len = 0;
        if (f.opcode == 0) {
            f.payload_len = static_cast<size_t>(f.w) * f.h;
        } else if (f.opcode == 1) {
            f.payload_len = (static_cast<size_t>(f.w) * f.h *
                             static_cast<size_t>(out.src_bpp) + 7) / 8;
        }
        if (f.payload_off + f.payload_len > off + size) {
            f.payload_len = 0;
        }
        p += f.payload_len;
        return true;
    };
    out.frames.clear();
    for (int i = 0; i < out.frame_count; ++i) {
        FrameInfo f;
        if (!parse_frame(f)) {
            break;
        }
        out.frames.push_back(f);
    }
    out.has_trailing = false;
    if (p + 3 <= size) {
        FrameInfo tf;
        if (parse_frame(tf)) {
            out.trailing = tf;
            out.has_trailing = true;
        }
    }
    out.valid = true;
    return true;
}

void unpack_indices(const uint8_t* src, size_t src_len, int n, int bpp,
                    std::vector<uint8_t>& out) {
    out.assign(static_cast<size_t>(n), 0);
    int bit_pos = 0;
    size_t byte = 0;
    for (int i = 0; i < n; ++i) {
        if (bpp <= 0 || bpp > 8 || byte >= src_len) {
            break;
        }
        uint32_t val = 0;
        if (bpp == 8) {
            val = src[byte++];
        } else {
            val = src[byte];
            if (bit_pos + bpp > 8 && byte + 1 < src_len) {
                val |= static_cast<uint32_t>(src[byte + 1]) << 8;
            }
            val = (val >> bit_pos) & ((1u << bpp) - 1);
            bit_pos += bpp;
            if (bit_pos >= 8) {
                bit_pos -= 8;
                ++byte;
            }
        }
        out[static_cast<size_t>(i)] = static_cast<uint8_t>(val);
    }
}

void pack_indices(const uint8_t* idx, int n, int bpp,
                  std::vector<uint8_t>& out) {
    out.clear();
    if (bpp <= 0 || bpp > 8) {
        return;
    }
    out.assign((static_cast<size_t>(n) * bpp + 7) / 8, 0);
    int bit_pos = 0;
    for (int i = 0; i < n; ++i) {
        const uint32_t val = idx[i] & ((1u << bpp) - 1);
        out[static_cast<size_t>(bit_pos >> 3)] |=
            static_cast<uint8_t>(val << (bit_pos & 7));
        bit_pos += bpp;
    }
}

// Raw palette indices for one frame (matching SHAFile.frame_indices).
bool sha_frame_indices(const ShaDoc& doc, int entry, int frame,
                       std::vector<uint8_t>& out, int& w, int& h) {
    EntryView view;
    if (!sha_parse_entry(doc, entry, view) || frame < 0 ||
        frame >= static_cast<int>(view.frames.size())) {
        return false;
    }
    const FrameInfo& f = view.frames[frame];
    if (f.w <= 0 || f.h <= 0) {
        return false;
    }
    w = f.w;
    h = f.h;
    const uint8_t* src = doc.file.data() + f.payload_off;
    if (f.opcode == 0) {
        out.assign(src, src + f.payload_len);
        out.resize(static_cast<size_t>(w) * h, 0);
    } else if (f.opcode == 1) {
        unpack_indices(src, f.payload_len, w * h, view.src_bpp, out);
    } else {
        out.assign(static_cast<size_t>(w) * h, 0);
    }
    return true;
}

// --- DMA ------------------------------------------------------------------
struct DmaRec {
    uint16_t tile_id = 0;
    uint16_t shape_id = 0;
    uint16_t attr = 0;
    std::string name;
};

bool dma_load(const std::string& path, std::vector<DmaRec>& recs,
              std::string& err) {
    std::vector<uint8_t> data;
    if (!read_file(path, data, err)) {
        return false;
    }
    size_t p = 0;
    while (p + 7 <= data.size() && recs.size() < 320) {
        DmaRec rec;
        rec.tile_id = rd16(data.data() + p);
        rec.shape_id = rd16(data.data() + p + 2);
        rec.attr = rd16(data.data() + p + 4);
        const int n = data[p + 6];
        p += 7;
        if (p + static_cast<size_t>(n) > data.size()) {
            break;
        }
        rec.name.assign(reinterpret_cast<const char*>(data.data() + p), n);
        p += static_cast<size_t>(n);
        recs.push_back(rec);
    }
    if (recs.empty()) {
        err = "no records in " + path;
        return false;
    }
    return true;
}

const DmaRec* dma_find(const std::vector<DmaRec>& recs, uint16_t tile_id) {
    for (const DmaRec& r : recs) {
        if (r.tile_id == tile_id) {
            return &r;
        }
    }
    return nullptr;
}

bool dma_save(const std::string& path, const std::vector<DmaRec>& recs,
              std::string& err) {
    std::vector<uint8_t> out;
    for (const DmaRec& r : recs) {
        put16(out, r.tile_id);
        put16(out, r.shape_id);
        put16(out, r.attr);
        out.push_back(static_cast<uint8_t>(
            std::min<size_t>(r.name.size(), 255)));
        out.insert(out.end(), r.name.begin(),
                   r.name.begin() +
                       std::min<size_t>(r.name.size(), 255));
    }
    return write_file(path, out.data(), out.size(), err);
}

// --- VCL ------------------------------------------------------------------
struct VclDoc {
    std::vector<uint8_t> file;
    uint32_t sfx_off[kVclSlots] = {};
    uint16_t sfx_size[kVclSlots] = {};
    uint16_t sfx_rate[kVclSlots] = {};
    uint32_t page_off[kVclPages] = {};
    uint16_t page_size[kVclPages] = {};
};

bool vcl_load(const std::string& path, VclDoc& doc, std::string& err) {
    if (!read_file(path, doc.file, err)) {
        return false;
    }
    if (doc.file.size() < kVclDataStart) {
        err = path + " is not a .vcl file";
        return false;
    }
    const uint8_t* d = doc.file.data();
    for (int i = 0; i < kVclSlots; ++i) {
        doc.sfx_off[i] = rd32(d + i * 4);
        doc.sfx_size[i] = rd16(d + 0xC8 + i * 2);
        doc.sfx_rate[i] = rd16(d + 0x12C + i * 2);
    }
    for (int i = 0; i < kVclPages; ++i) {
        doc.page_off[i] = rd32(d + 0x190 + i * 4);
        doc.page_size[i] = rd16(d + 0x230 + i * 2);
    }
    return true;
}

bool vcl_save(const std::string& path, const VclDoc& doc, std::string& err) {
    std::vector<uint8_t> out = doc.file;
    if (out.size() < kVclDataStart) {
        out.resize(kVclDataStart, 0);
    }
    for (int i = 0; i < kVclSlots; ++i) {
        const size_t at = static_cast<size_t>(i) * 4;
        out[at + 0] = static_cast<uint8_t>(doc.sfx_off[i]);
        out[at + 1] = static_cast<uint8_t>(doc.sfx_off[i] >> 8);
        out[at + 2] = static_cast<uint8_t>(doc.sfx_off[i] >> 16);
        out[at + 3] = static_cast<uint8_t>(doc.sfx_off[i] >> 24);
        out[0xC8 + at] = static_cast<uint8_t>(doc.sfx_size[i]);
        out[0xC8 + at + 1] = static_cast<uint8_t>(doc.sfx_size[i] >> 8);
        out[0x12C + at] = static_cast<uint8_t>(doc.sfx_rate[i]);
        out[0x12C + at + 1] = static_cast<uint8_t>(doc.sfx_rate[i] >> 8);
    }
    for (int i = 0; i < kVclPages; ++i) {
        const size_t at = 0x190 + static_cast<size_t>(i) * 4;
        out[at + 0] = static_cast<uint8_t>(doc.page_off[i]);
        out[at + 1] = static_cast<uint8_t>(doc.page_off[i] >> 8);
        out[at + 2] = static_cast<uint8_t>(doc.page_off[i] >> 16);
        out[at + 3] = static_cast<uint8_t>(doc.page_off[i] >> 24);
        out[0x230 + i * 2] = static_cast<uint8_t>(doc.page_size[i]);
        out[0x230 + i * 2 + 1] = static_cast<uint8_t>(doc.page_size[i] >> 8);
    }
    return write_file(path, out.data(), out.size(), err);
}

bool vcl_append(VclDoc& doc, const uint8_t* data, size_t len, uint32_t& off) {
    off = static_cast<uint32_t>(doc.file.size());
    doc.file.insert(doc.file.end(), data, data + len);
    return true;
}

// --- WAV ------------------------------------------------------------------
bool wav_read(const std::string& path, std::vector<uint8_t>& pcm8, int& rate,
              std::string& err) {
    std::vector<uint8_t> f;
    if (!read_file(path, f, err)) {
        return false;
    }
    if (f.size() < 44 || std::memcmp(f.data(), "RIFF", 4) != 0 ||
        std::memcmp(f.data() + 8, "WAVE", 4) != 0) {
        err = path + " is not a RIFF WAV";
        return false;
    }
    int channels = 1;
    int bits = 8;
    int byte_rate = 0;
    size_t data_at = 0;
    size_t data_len = 0;
    for (size_t p = 12; p + 8 <= f.size();) {
        const char* id = reinterpret_cast<const char*>(f.data() + p);
        const uint32_t len = rd32(f.data() + p + 4);
        const size_t body = p + 8;
        if (body + len > f.size()) {
            break;
        }
        if (std::memcmp(id, "fmt ", 4) == 0 && len >= 16) {
            const uint8_t* fmt = f.data() + body;
            channels = rd16(fmt + 2);
            byte_rate = static_cast<int>(rd32(fmt + 8));
            bits = rd16(fmt + 14);
            rate = static_cast<int>(rd32(fmt + 4));
        } else if (std::memcmp(id, "data", 4) == 0) {
            data_at = body;
            data_len = len;
        }
        p = body + len + (len & 1u);
    }
    if (!data_at || !data_len) {
        err = "no data chunk in " + path;
        return false;
    }
    if (rate <= 0) {
        rate = byte_rate / (channels > 0 ? channels : 1);
    }
    pcm8.clear();
    const uint8_t* src = f.data() + data_at;
    if (bits == 8) {
        pcm8.assign(src, src + data_len);
    } else if (bits == 16 && channels >= 1) {
        const size_t frames = data_len / static_cast<size_t>(channels * 2);
        for (size_t i = 0; i < frames; ++i) {
            int s = static_cast<int16_t>(rd16(
                src + i * static_cast<size_t>(channels) * 2));
            pcm8.push_back(static_cast<uint8_t>((s >> 8) + 128));
        }
    } else {
        err = "unsupported WAV format (need 8- or 16-bit PCM)";
        return false;
    }
    return true;
}

bool wav_write(const std::string& path, const uint8_t* pcm8, size_t len,
               int rate, std::string& err) {
    if (rate <= 0) {
        rate = 6000;
    }
    std::vector<uint8_t> out;
    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    put32(out, static_cast<uint32_t>(36 + len));
    out.insert(out.end(), {'W', 'A', 'V', 'E'});
    out.insert(out.end(), {'f', 'm', 't', ' '});
    put32(out, 16);
    put16(out, 1);  // PCM
    put16(out, 1);  // mono
    put32(out, static_cast<uint32_t>(rate));
    put32(out, static_cast<uint32_t>(rate));  // byte rate, 8-bit mono
    put16(out, 1);                            // block align
    put16(out, 8);                            // bits
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    put32(out, static_cast<uint32_t>(len));
    out.insert(out.end(), pcm8, pcm8 + len);
    return write_file(path, out.data(), out.size(), err);
}

}  // namespace

// === palette / colour helpers =============================================

void default_palette(uint8_t out[768]) { vga_default_palette(out); }

bool load_palette_file(const std::string& path, uint8_t out[768]) {
    default_palette(out);
    if (path.empty()) {
        return true;
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return false;
    }
    const size_t got = std::fread(out, 1, 768, f);
    std::fclose(f);
    return got == 768;
}

void indexed_to_rgba(const uint8_t* idx, uint8_t* rgba, int count,
                     const uint8_t pal[768]) {
    for (int i = 0; i < count; ++i) {
        const uint8_t c = idx[i] & 0xFF;
        rgba[i * 4 + 0] = pal[c * 3 + 0];
        rgba[i * 4 + 1] = pal[c * 3 + 1];
        rgba[i * 4 + 2] = pal[c * 3 + 2];
        rgba[i * 4 + 3] = 255;
    }
}

uint8_t nearest_palette_index(uint8_t r, uint8_t g, uint8_t b,
                              const uint8_t pal[768]) {
    int best = 0;
    long long best_d = (1LL << 62);
    for (int i = 0; i < 256; ++i) {
        const long long dr = r - pal[i * 3 + 0];
        const long long dg = g - pal[i * 3 + 1];
        const long long db = b - pal[i * 3 + 2];
        const long long d = dr * dr + dg * dg + db * db;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return static_cast<uint8_t>(best);
}

bool backup_file(const std::string& path, std::string& err) {
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return true;
    }
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
    const std::string dest = path + "." + stamp + ".bak";
    fs::copy_file(path, dest, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        err = "backup failed for " + path + ": " + ec.message();
        return false;
    }
    return true;
}

// === board render =========================================================

// Average RGB of a tile, skipping the transparent key colour 0.
bool tile_average_colour(const ShaDoc& sha, const std::vector<DmaRec>& recs,
                         uint16_t tile_id, const uint8_t pal[768],
                         uint8_t rgb[3]) {
    const DmaRec* rec = dma_find(recs, tile_id);
    if (!rec) {
        return false;
    }
    const int entry = (rec->shape_id >> 8) & 0x3F;
    const int frame = rec->shape_id & 0xFF;
    std::vector<uint8_t> idx;
    int w = 0;
    int h = 0;
    if (!sha_frame_indices(sha, entry, frame, idx, w, h) || idx.empty()) {
        return false;
    }
    // Match export_board_render(): transparent key 0 is painted in the
    // background colour, so include those pixels in the average.  This also
    // makes empty/near-empty tiles (including tile 0) valid round-trip targets.
    long long r = 0;
    long long g = 0;
    long long b = 0;
    const int n = static_cast<int>(idx.size());
    if (!n) {
        return false;
    }
    for (uint8_t p : idx) {
        r += pal[p * 3 + 0];
        g += pal[p * 3 + 1];
        b += pal[p * 3 + 2];
    }
    rgb[0] = static_cast<uint8_t>(r / n);
    rgb[1] = static_cast<uint8_t>(g / n);
    rgb[2] = static_cast<uint8_t>(b / n);
    return true;
}

Result export_board_render(const Board& board, const std::string& sha_path,
                           const std::string& dma_path, const uint8_t pal[768],
                           const std::string& path) {
    const int W = Board::kCols * 16;
    const int H = Board::kRows * 16;
    std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
    for (int i = 0; i < W * H; ++i) {
        rgba[i * 4 + 0] = pal[0];
        rgba[i * 4 + 1] = pal[1];
        rgba[i * 4 + 2] = pal[2];
        rgba[i * 4 + 3] = 255;
    }
    ShaDoc sha;
    std::string err;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    std::vector<DmaRec> recs;
    if (!dma_load(dma_path, recs, err)) {
        return failure(err);
    }
    int painted = 0;
    for (int c = 0; c < Board::kCols; ++c) {
        for (int r = 0; r < Board::kRows; ++r) {
            const uint16_t raw = board.map[c * Board::kRows + r];
            const uint16_t id = raw & 0x3FFF;
            const DmaRec* rec = dma_find(recs, id);
            if (!rec) {
                continue;
            }
            const int entry = (rec->shape_id >> 8) & 0x3F;
            const int frame = rec->shape_id & 0xFF;
            std::vector<uint8_t> idx;
            int tw = 0;
            int th = 0;
            if (!sha_frame_indices(sha, entry, frame, idx, tw, th)) {
                continue;
            }
            const int ox = c * 16;
            const int oy = r * 16;
            for (int y = 0; y < std::min(th, 16); ++y) {
                for (int x = 0; x < std::min(tw, 16); ++x) {
                    const uint8_t p = idx[y * tw + x];
                    if (p == 0) {
                        continue;
                    }
                    uint8_t* out = rgba.data() +
                                   ((oy + y) * W + ox + x) * 4;
                    out[0] = pal[p * 3 + 0];
                    out[1] = pal[p * 3 + 1];
                    out[2] = pal[p * 3 + 2];
                    out[3] = 255;
                }
            }
            ++painted;
        }
    }
    if (!png_save(path, rgba.data(), W, H, err)) {
        return failure(err);
    }
    return success("board render: " + std::to_string(painted) +
                   " tiles -> " + path);
}

Result import_board_render(Board& board, const std::string& sha_path,
                           const std::string& dma_path, const uint8_t pal[768],
                           const std::string& png) {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    std::string err;
    if (!png_load(png, rgba, w, h, err)) {
        return failure(err);
    }
    if (w < Board::kCols || h < Board::kRows) {
        return failure("board PNG is too small (need at least 128x64)");
    }
    std::vector<DmaRec> recs;
    if (!dma_load(dma_path, recs, err)) {
        return failure(err);
    }
    ShaDoc sha;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    // Cache the average colour of every usable tile once.
    std::vector<std::pair<uint16_t, std::array<uint8_t, 3>>> colours;
    colours.reserve(recs.size());
    for (const DmaRec& rec : recs) {
        uint8_t rgb[3];
        if (tile_average_colour(sha, recs, rec.tile_id, pal, rgb)) {
            colours.emplace_back(rec.tile_id,
                                 std::array<uint8_t, 3>{rgb[0], rgb[1], rgb[2]});
        }
    }
    if (colours.empty()) {
        return failure("no tiles could be decoded from the DMA/SHA files");
    }
    const int cw = w / Board::kCols;
    const int ch = h / Board::kRows;
    for (int c = 0; c < Board::kCols; ++c) {
        for (int r = 0; r < Board::kRows; ++r) {
            // Average the whole cell, matching how tile colours were computed
            // for the candidate table above.
            long long ar = 0;
            long long ag = 0;
            long long ab = 0;
            int samples = 0;
            const int x0 = c * cw;
            const int y0 = r * ch;
            const int x1 = (c + 1 == Board::kCols) ? w : (c + 1) * cw;
            const int y1 = (r + 1 == Board::kRows) ? h : (r + 1) * ch;
            for (int yy = y0; yy < y1; ++yy) {
                for (int xx = x0; xx < x1; ++xx) {
                    const uint8_t* p = rgba.data() +
                                       (static_cast<size_t>(yy) * w + xx) * 4;
                    ar += p[0];
                    ag += p[1];
                    ab += p[2];
                    ++samples;
                }
            }
            if (!samples) {
                continue;
            }
            const uint8_t sample[3] = {
                static_cast<uint8_t>(ar / samples),
                static_cast<uint8_t>(ag / samples),
                static_cast<uint8_t>(ab / samples)};
            long long best = (1LL << 62);
            uint16_t best_id = colours.front().first;
            for (const auto& cand : colours) {
                const long long dr = sample[0] - cand.second[0];
                const long long dg = sample[1] - cand.second[1];
                const long long db = sample[2] - cand.second[2];
                const long long d = dr * dr + dg * dg + db * db;
                if (d < best) {
                    best = d;
                    best_id = cand.first;
                }
            }
            const size_t at = static_cast<size_t>(c) * Board::kRows + r;
            board.map[at] = static_cast<uint16_t>(best_id & 0x3FFF);
        }
    }
    return success("board tiles imported from " + png);
}

namespace {

// Encode raw palette indices into a frame's on-disk payload using its own
// opcode/bpp, then write the SHA file with just that payload replaced.  The
// byte length is fixed by (w, h, bpp), so the rest of the archive keeps its
// offsets and no other entry is touched.
bool sha_encode_frame(const ShaDoc& doc, int entry, int frame,
                      const std::vector<uint8_t>& idx,
                      std::vector<uint8_t>& payload, size_t& payload_off) {
    EntryView view;
    if (!sha_parse_entry(doc, entry, view) || frame < 0 ||
        frame >= static_cast<int>(view.frames.size())) {
        return false;
    }
    const FrameInfo& f = view.frames[frame];
    if (f.opcode == 0) {
        payload = idx;
    } else if (f.opcode == 1) {
        pack_indices(idx.data(), static_cast<int>(idx.size()), view.src_bpp,
                     payload);
    } else {
        return false;
    }
    if (payload.size() != f.payload_len) {
        return false;
    }
    payload_off = f.payload_off;
    return true;
}

bool sha_write_frame(const ShaDoc& doc, size_t payload_off,
                     const std::vector<uint8_t>& payload,
                     const std::string& path, std::string& err) {
    std::vector<uint8_t> out = doc.file;
    if (payload_off + payload.size() > out.size()) {
        err = "frame payload outside .sha file";
        return false;
    }
    std::memcpy(out.data() + payload_off, payload.data(), payload.size());
    return write_file(path, out.data(), out.size(), err);
}

// Read an RGBA image and quantise it to DAC indices.  Alpha below 128 becomes
// the transparent key 0; otherwise an opaque pixel is snapped to the nearest
// palette entry (never to 0 or the font's other key colour unless requested).
std::vector<uint8_t> quantise_image(const uint8_t* rgba, int n,
                                    const uint8_t pal[768], int opaque_override,
                                    int key_index) {
    std::vector<uint8_t> out(static_cast<size_t>(n), key_index);
    for (int i = 0; i < n; ++i) {
        if (rgba[i * 4 + 3] < 128) {
            continue;
        }
        if (opaque_override >= 0) {
            out[i] = static_cast<uint8_t>(opaque_override);
        } else {
            const uint8_t idx = nearest_palette_index(
                rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2], pal);
            out[i] = idx == 0 ? 1 : idx;
        }
    }
    return out;
}

bool guess_font_foreground(const ShaDoc& doc, int frame, uint8_t& out) {
    std::vector<uint8_t> idx;
    int w = 0;
    int h = 0;
    if (!sha_frame_indices(doc, kFontEntry, frame, idx, w, h)) {
        return false;
    }
    for (uint8_t p : idx) {
        if (p != 0 && p != 3) {
            out = p;
            return true;
        }
    }
    out = 1;
    return true;
}

std::string lower_ext(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return ext;
}

bool palette_colours(const ShaDoc& doc, int entry, const uint8_t pal[768],
                     std::vector<std::array<uint8_t, 3>>& colours) {
    EntryView view;
    if (!sha_parse_entry(doc, entry, view)) {
        return false;
    }
    colours.clear();
    if (view.palette.empty()) {
        for (int i = 0; i < 256; ++i) {
            colours.push_back({pal[i * 3], pal[i * 3 + 1], pal[i * 3 + 2]});
        }
        return true;
    }
    for (uint32_t word : view.palette) {
        const int vga = (word >> 16) & 0xFF;
        colours.push_back({pal[vga * 3], pal[vga * 3 + 1], pal[vga * 3 + 2]});
    }
    return true;
}

bool palette_write_file(const std::string& path,
                        const std::vector<std::array<uint8_t, 3>>& colours) {
    std::string err;
    const std::string ext = lower_ext(path);
    if (ext == "act") {
        std::vector<uint8_t> out(772, 0);
        for (size_t i = 0; i < colours.size() && i < 256; ++i) {
            out[i * 3 + 0] = colours[i][0];
            out[i * 3 + 1] = colours[i][1];
            out[i * 3 + 2] = colours[i][2];
        }
        out[768] = static_cast<uint8_t>(std::min<size_t>(colours.size(), 256) >> 8);
        out[769] = static_cast<uint8_t>(std::min<size_t>(colours.size(), 256));
        return write_file(path, out.data(), out.size(), err);
    }
    if (ext == "bin") {
        std::vector<uint8_t> out(768, 0);
        for (size_t i = 0; i < colours.size() && i < 256; ++i) {
            out[i * 3 + 0] = colours[i][0];
            out[i * 3 + 1] = colours[i][1];
            out[i * 3 + 2] = colours[i][2];
        }
        return write_file(path, out.data(), out.size(), err);
    }
    std::ostringstream ss;
    if (ext == "gpl") {
        ss << "GIMP Palette\nName: Jill " << colours.size() << " colours\n"
           << "Columns: 16\n#\n";
        for (size_t i = 0; i < colours.size(); ++i) {
            char line[64];
            std::snprintf(line, sizeof(line), "%3d %3d %3d\tColour %03zu\n",
                          colours[i][0], colours[i][1], colours[i][2], i);
            ss << line;
        }
    } else {  // .pal (JASC) is the default
        ss << "JASC-PAL\r\n0100\r\n" << colours.size() << "\r\n";
        for (const auto& c : colours) {
            char line[64];
            std::snprintf(line, sizeof(line), "%d %d %d\r\n", c[0], c[1], c[2]);
            ss << line;
        }
    }
    const std::string text = ss.str();
    return write_file(path, reinterpret_cast<const uint8_t*>(text.data()),
                      text.size(), err);
}

bool palette_read_file(const std::string& path, const uint8_t pal[768],
                       std::vector<uint8_t>& indexes, std::string& err) {
    std::vector<uint8_t> raw;
    if (!read_file(path, raw, err)) {
        return false;
    }
    indexes.clear();
    const std::string ext = lower_ext(path);
    if (ext == "act" && raw.size() >= 768) {
        for (int i = 0; i < 256; ++i) {
            indexes.push_back(nearest_palette_index(raw[i * 3], raw[i * 3 + 1],
                                                    raw[i * 3 + 2], pal));
        }
        return true;
    }
    if (ext == "bin" && raw.size() >= 768) {
        for (int i = 0; i < 256; ++i) {
            indexes.push_back(nearest_palette_index(raw[i * 3], raw[i * 3 + 1],
                                                    raw[i * 3 + 2], pal));
        }
        return true;
    }
    std::string s(reinterpret_cast<const char*>(raw.data()), raw.size());
    std::istringstream ss(s);
    std::string line;
    // Skip headers until the first line of three numbers.
    while (std::getline(ss, line)) {
        int r, g, b;
        std::istringstream ls(line);
        if ((ls >> r >> g >> b) && line.find_first_not_of(" \t") !=
                                       std::string::npos) {
            indexes.push_back(nearest_palette_index(
                static_cast<uint8_t>(r), static_cast<uint8_t>(g),
                static_cast<uint8_t>(b), pal));
            while (std::getline(ss, line)) {
                std::istringstream more(line);
                if (more >> r >> g >> b) {
                    indexes.push_back(nearest_palette_index(
                        static_cast<uint8_t>(r), static_cast<uint8_t>(g),
                        static_cast<uint8_t>(b), pal));
                }
            }
            return !indexes.empty();
        }
    }
    err = "no RGB rows in " + path;
    return false;
}

std::string shell_quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') {
            out += "\\\"";
        } else {
            out += c;
        }
    }
    out += "\"";
    return out;
}

}  // namespace

// === tiles ================================================================

Result export_tile(int tile_id, const std::string& sha_path,
                   const std::string& dma_path, const uint8_t pal[768],
                   const std::string& path) {
    std::vector<DmaRec> recs;
    std::string err;
    if (!dma_load(dma_path, recs, err)) {
        return failure(err);
    }
    const DmaRec* rec = dma_find(recs, static_cast<uint16_t>(tile_id));
    if (!rec) {
        return failure("tile " + std::to_string(tile_id) + " not in " + dma_path);
    }
    ShaDoc sha;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    std::vector<uint8_t> idx;
    int w = 0;
    int h = 0;
    if (!sha_frame_indices(sha, (rec->shape_id >> 8) & 0x3F,
                           rec->shape_id & 0xFF, idx, w, h)) {
        return failure("tile frame could not be decoded");
    }
    for (uint8_t& p : idx) {
        if (p == 0) {
            p = 1;
        }
    }
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
    indexed_to_rgba(idx.data(), rgba.data(), w * h, pal);
    if (!png_save(path, rgba.data(), w, h, err)) {
        return failure(err);
    }
    return success("tile " + std::to_string(tile_id) + " -> " + path);
}

Result import_tile(int tile_id, const std::string& sha_path,
                   const std::string& dma_path, const uint8_t pal[768],
                   const std::string& png, const std::string& out_sha,
                   const std::string& out_dma) {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    std::string err;
    if (!png_load(png, rgba, w, h, err)) {
        return failure(err);
    }
    std::vector<DmaRec> recs;
    if (!dma_load(dma_path, recs, err)) {
        return failure(err);
    }
    DmaRec* rec = nullptr;
    for (DmaRec& r : recs) {
        if (r.tile_id == static_cast<uint16_t>(tile_id)) {
            rec = &r;
            break;
        }
    }
    if (!rec) {
        return failure("tile not in DMA");
    }
    ShaDoc sha;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    const int entry = (rec->shape_id >> 8) & 0x3F;
    const int frame = rec->shape_id & 0xFF;
    EntryView view;
    if (!sha_parse_entry(sha, entry, view) || frame >= (int)view.frames.size()) {
        return failure("shape frame not in SHA");
    }
    const FrameInfo& f = view.frames[frame];
    if (w != f.w || h != f.h) {
        return failure("image is " + std::to_string(w) + "x" +
                       std::to_string(h) + ", frame is " +
                       std::to_string(f.w) + "x" + std::to_string(f.h));
    }
    const std::vector<uint8_t> idx =
        quantise_image(rgba.data(), w * h, pal, -1, 0);
    std::vector<uint8_t> payload;
    size_t payload_off = 0;
    if (!sha_encode_frame(sha, entry, frame, idx, payload, payload_off)) {
        return failure("frame payload size mismatch");
    }
    if (!sha_write_frame(sha, payload_off, payload, out_sha, err)) {
        return failure(err);
    }
    if (!out_dma.empty() && out_dma != dma_path) {
        if (!dma_save(out_dma, recs, err)) {
            return failure(err);
        }
    } else if (!dma_save(dma_path, recs, err)) {
        return failure(err);
    }
    return success("tile " + std::to_string(tile_id) + " imported from " + png);
}

// === sprite frames ========================================================

Result export_sprite_frame(const std::string& sha_path, int entry, int frame,
                           const uint8_t pal[768], const std::string& path) {
    ShaDoc sha;
    std::string err;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    std::vector<uint8_t> idx;
    int w = 0;
    int h = 0;
    if (!sha_frame_indices(sha, entry, frame, idx, w, h)) {
        return failure("frame not available");
    }
    const bool transparent = entry != kFontEntry;
    if (transparent) {
        for (uint8_t& p : idx) {
            if (p == 0) {
                p = 1;
            }
        }
    }
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
    indexed_to_rgba(idx.data(), rgba.data(), w * h, pal);
    if (!png_save(path, rgba.data(), w, h, err)) {
        return failure(err);
    }
    return success("entry " + std::to_string(entry) + " frame " +
                   std::to_string(frame) + " -> " + path);
}

Result import_sprite_frame(const std::string& sha_path, int entry, int frame,
                           const uint8_t pal[768], const std::string& png,
                           const std::string& out_sha) {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    std::string err;
    if (!png_load(png, rgba, w, h, err)) {
        return failure(err);
    }
    ShaDoc sha;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    EntryView view;
    if (!sha_parse_entry(sha, entry, view) || frame >= (int)view.frames.size()) {
        return failure("frame not available");
    }
    const FrameInfo& f = view.frames[frame];
    if (w != f.w || h != f.h) {
        return failure("image dimensions do not match the frame");
    }
    const std::vector<uint8_t> idx =
        quantise_image(rgba.data(), w * h, pal, -1, 0);
    std::vector<uint8_t> payload;
    size_t off = 0;
    if (!sha_encode_frame(sha, entry, frame, idx, payload, off)) {
        return failure("frame payload size mismatch");
    }
    if (!sha_write_frame(sha, off, payload, out_sha, err)) {
        return failure(err);
    }
    return success("sprite frame imported");
}

Result export_sprite_entry(const std::string& sha_path, int entry,
                           const uint8_t pal[768], const std::string& dir) {
    ShaDoc sha;
    std::string err;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    EntryView view;
    if (!sha_parse_entry(sha, entry, view)) {
        return failure("entry is empty");
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    int count = 0;
    for (int f = 0; f < static_cast<int>(view.frames.size()); ++f) {
        const std::string path = dir + "/frame_" + std::to_string(f) + ".png";
        const Result r = export_sprite_frame(sha_path, entry, f, pal, path);
        if (r.ok) {
            ++count;
        }
    }
    return success("entry " + std::to_string(entry) + ": " +
                   std::to_string(count) + " frames -> " + dir);
}

// === palettes =============================================================

Result export_palette(const std::string& sha_path, int entry,
                      const uint8_t pal[768], const std::string& path) {
    ShaDoc sha;
    std::string err;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    std::vector<std::array<uint8_t, 3>> colours;
    if (!palette_colours(sha, entry, pal, colours)) {
        return failure("entry is empty");
    }
    if (!palette_write_file(path, colours)) {
        return failure("cannot write " + path);
    }
    return success("palette -> " + path);
}

Result import_palette(const std::string& sha_path, int entry,
                      const uint8_t pal[768], const std::string& in_path,
                      const std::string& out_sha) {
    ShaDoc sha;
    std::string err;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    EntryView view;
    if (!sha_parse_entry(sha, entry, view)) {
        return failure("entry is empty");
    }
    if (view.palette.empty()) {
        return failure("entry has no palette table (identity-mapped 8bpp)");
    }
    std::vector<uint8_t> indexes;
    if (!palette_read_file(in_path, pal, indexes, err)) {
        return failure(err);
    }
    if (indexes.size() < view.palette.size()) {
        return failure("palette has fewer colours than the entry");
    }
    std::vector<uint8_t> out = sha.file;
    const uint32_t base = sha.offsets[entry] + 11;
    for (size_t i = 0; i < view.palette.size(); ++i) {
        const uint32_t old = rd32(out.data() + base + i * 4);
        const uint32_t word = (old & 0xFFFF) |
                              (static_cast<uint32_t>(indexes[i]) << 16);
        put32_into(out, base + i * 4, word);
    }
    if (!write_file(out_sha, out.data(), out.size(), err)) {
        return failure(err);
    }
    return success("palette imported into entry " + std::to_string(entry));
}

// === VCL sampled sound ====================================================

Result export_sfx_wav(const std::string& vcl_path, int slot,
                      const std::string& path) {
    VclDoc vcl;
    std::string err;
    if (!vcl_load(vcl_path, vcl, err)) {
        return failure(err);
    }
    if (slot < 0 || slot >= kVclSlots || !vcl.sfx_size[slot]) {
        return failure("SFX slot has no data");
    }
    const uint8_t* data = vcl.file.data() + vcl.sfx_off[slot];
    if (!wav_write(path, data, vcl.sfx_size[slot], vcl.sfx_rate[slot], err)) {
        return failure(err);
    }
    return success("SFX " + std::to_string(slot) + " -> " + path);
}

Result import_sfx_wav(const std::string& vcl_path, int slot,
                      const std::string& wav, const std::string& out_vcl) {
    if (slot < 0 || slot >= kVclSlots) {
        return failure("SFX slot out of range");
    }
    std::vector<uint8_t> pcm8;
    int rate = 6000;
    std::string err;
    if (!wav_read(wav, pcm8, rate, err)) {
        return failure(err);
    }
    VclDoc vcl;
    if (!vcl_load(vcl_path, vcl, err)) {
        return failure(err);
    }
    uint32_t off = 0;
    vcl_append(vcl, pcm8.data(), pcm8.size(), off);
    vcl.sfx_off[slot] = off;
    vcl.sfx_size[slot] = static_cast<uint16_t>(
        std::min<size_t>(pcm8.size(), 65535));
    vcl.sfx_rate[slot] = static_cast<uint16_t>(rate);
    if (!vcl_save(out_vcl, vcl, err)) {
        return failure(err);
    }
    return success("SFX " + std::to_string(slot) + " imported");
}

Result export_all_sfx(const std::string& vcl_path, const std::string& dir) {
    VclDoc vcl;
    std::string err;
    if (!vcl_load(vcl_path, vcl, err)) {
        return failure(err);
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    int count = 0;
    for (int i = 0; i < kVclSlots; ++i) {
        if (!vcl.sfx_size[i]) {
            continue;
        }
        char name[64];
        std::snprintf(name, sizeof(name), "/sfx_%02d.wav", i);
        if (export_sfx_wav(vcl_path, i, dir + name).ok) {
            ++count;
        }
    }
    return success(std::to_string(count) + " SFX -> " + dir);
}

// === VCL text pages =======================================================

struct TextLine {
    uint8_t colour = 7;
    std::string text;
};

std::vector<TextLine> decode_page(const uint8_t* data, size_t len) {
    std::vector<TextLine> lines;
    std::string cur;
    auto flush = [&]() {
        while (!cur.empty()) {
            const unsigned char c = cur.back();
            if (c >= 0x20 && c < 0x7F) {
                break;
            }
            cur.pop_back();
        }
        TextLine line;
        if (cur.empty()) {
            line.colour = 7;
        } else {
            line.colour = 7;
            size_t at = 0;
            if (cur.size() > 1 && cur[0] > '/' && cur[0] < '8') {
                line.colour = static_cast<uint8_t>(cur[0] - '0');
                at = 1;
            }
            line.text = cur.substr(at);
        }
        lines.push_back(line);
        cur.clear();
    };
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = data[i];
        if (b == 0x0D) {
            flush();
        } else if (b >= 0x20 && b < 0x7F) {
            cur.push_back(static_cast<char>(b));
        }
    }
    if (!cur.empty()) {
        flush();
    }
    while (!lines.empty() && lines.back().text.empty()) {
        lines.pop_back();
    }
    return lines;
}

std::vector<uint8_t> encode_page(const std::vector<TextLine>& lines) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].colour != 7) {
            out.push_back(static_cast<uint8_t>('0' + lines[i].colour));
        }
        for (char c : lines[i].text) {
            const unsigned char b = static_cast<unsigned char>(c);
            if (b >= 0x20 && b < 0x7F) {
                out.push_back(b);
            }
        }
        if (i + 1 < lines.size()) {
            out.push_back(0x0D);
        }
    }
    return out;
}

Result export_text_page(const std::string& vcl_path, int page,
                        const std::string& path) {
    VclDoc vcl;
    std::string err;
    if (!vcl_load(vcl_path, vcl, err)) {
        return failure(err);
    }
    if (page < 0 || page >= kVclPages || !vcl.page_size[page]) {
        return failure("text page has no data");
    }
    const auto lines = decode_page(vcl.file.data() + vcl.page_off[page],
                                   vcl.page_size[page]);
    std::ostringstream ss;
    for (const TextLine& l : lines) {
        ss << l.text << "\n";
    }
    if (!write_text(path, ss.str(), err)) {
        return failure(err);
    }
    return success("page " + std::to_string(page) + " -> " + path);
}

Result import_text_page(const std::string& vcl_path, int page,
                        const std::string& txt, const std::string& out_vcl) {
    if (page < 0 || page >= kVclPages) {
        return failure("text page out of range");
    }
    std::vector<uint8_t> raw;
    std::string err;
    if (!read_file(txt, raw, err)) {
        return failure(err);
    }
    const std::string s(reinterpret_cast<const char*>(raw.data()), raw.size());
    std::istringstream ss(s);
    std::string line;
    std::vector<TextLine> lines;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        TextLine l;
        if (line.size() > 2 && line[1] == ':') {
            const char c = line[0];
            if (c >= '0' && c <= '7') {
                l.colour = static_cast<uint8_t>(c - '0');
                line = line.substr(2);
            }
        }
        l.text = line;
        lines.push_back(l);
    }
    while (!lines.empty() && lines.back().text.empty()) {
        lines.pop_back();
    }
    const std::vector<uint8_t> data = encode_page(lines);
    VclDoc vcl;
    if (!vcl_load(vcl_path, vcl, err)) {
        return failure(err);
    }
    uint32_t off = 0;
    vcl_append(vcl, data.data(), data.size(), off);
    vcl.page_off[page] = off;
    vcl.page_size[page] = static_cast<uint16_t>(
        std::min<size_t>(data.size(), 65535));
    if (!vcl_save(out_vcl, vcl, err)) {
        return failure(err);
    }
    return success("page " + std::to_string(page) + " imported");
}

Result export_text_pages(const std::string& vcl_path,
                         const std::string& dir) {
    VclDoc vcl;
    std::string err;
    if (!vcl_load(vcl_path, vcl, err)) {
        return failure(err);
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    int count = 0;
    for (int i = 0; i < kVclPages; ++i) {
        if (!vcl.page_size[i]) {
            continue;
        }
        char name[64];
        std::snprintf(name, sizeof(name), "/page_%02d.txt", i);
        if (export_text_page(vcl_path, i, dir + name).ok) {
            ++count;
        }
    }
    return success(std::to_string(count) + " pages -> " + dir);
}

// === portrait =============================================================

Result export_portrait(const std::string& sha_path, const uint8_t pal[768],
                       const std::string& path) {
    ShaDoc sha;
    std::string err;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    EntryView view;
    if (!sha_parse_entry(sha, kPortraitEntry, view) || view.frames.empty()) {
        return failure("portrait entry 24 is empty");
    }
    const int W = 64;
    const int H = 70;
    std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
    for (int i = 0; i < W * H; ++i) {
        rgba[i * 4 + 0] = pal[0];
        rgba[i * 4 + 1] = pal[1];
        rgba[i * 4 + 2] = pal[2];
        rgba[i * 4 + 3] = 255;
    }
    for (int i = 0; i < 16 && i < (int)view.frames.size(); ++i) {
        std::vector<uint8_t> idx;
        int w = 0;
        int h = 0;
        if (!sha_frame_indices(sha, kPortraitEntry, i, idx, w, h)) {
            continue;
        }
        const int ox = (i % 4) * 16;
        const int oy = (i / 4) * 16;
        for (int y = 0; y < h && oy + y < H; ++y) {
            for (int x = 0; x < w && ox + x < W; ++x) {
                const uint8_t p = idx[y * w + x];
                uint8_t* dst = rgba.data() +
                               ((oy + y) * W + ox + x) * 4;
                dst[0] = pal[p * 3 + 0];
                dst[1] = pal[p * 3 + 1];
                dst[2] = pal[p * 3 + 2];
                dst[3] = 255;
            }
        }
    }
    if (!png_save(path, rgba.data(), W, H, err)) {
        return failure(err);
    }
    return success("portrait -> " + path);
}

Result import_portrait(const std::string& sha_path, const uint8_t pal[768],
                       const std::string& png, const std::string& out_sha) {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    std::string err;
    if (!png_load(png, rgba, w, h, err)) {
        return failure(err);
    }
    if (w < 64 || h < 70) {
        return failure("portrait image should be at least 64x70");
    }
    ShaDoc sha;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    EntryView view;
    if (!sha_parse_entry(sha, kPortraitEntry, view)) {
        return failure("portrait entry is empty");
    }
    std::vector<uint8_t> out = sha.file;
    int written = 0;
    for (int i = 0; i < 16 && i < (int)view.frames.size(); ++i) {
        const FrameInfo& f = view.frames[i];
        if (f.opcode != 0 || f.payload_len != (size_t)f.w * f.h) {
            continue;
        }
        const int ox = (i % 4) * 16;
        const int oy = (i / 4) * 16;
        std::vector<uint8_t> idx(static_cast<size_t>(f.w) * f.h, 0);
        for (int y = 0; y < f.h; ++y) {
            for (int x = 0; x < f.w; ++x) {
                const int sx = std::min(w - 1, ox + x);
                const int sy = std::min(h - 1, oy + y);
                const uint8_t* p = rgba.data() +
                                   (static_cast<size_t>(sy) * w + sx) * 4;
                idx[y * f.w + x] = nearest_palette_index(p[0], p[1], p[2], pal);
            }
        }
        std::memcpy(out.data() + f.payload_off, idx.data(), idx.size());
        ++written;
    }
    if (!write_file(out_sha, out.data(), out.size(), err)) {
        return failure(err);
    }
    return success(std::to_string(written) + " portrait tiles imported");
}

// === font ================================================================

Result export_font(const std::string& sha_path, const uint8_t pal[768],
                   const std::string& dir) {
    ShaDoc sha;
    std::string err;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    EntryView view;
    if (!sha_parse_entry(sha, kFontEntry, view) || view.frames.empty()) {
        return failure("font entry 2 is empty");
    }
    int cell_w = 1;
    int cell_h = 1;
    for (const FrameInfo& f : view.frames) {
        cell_w = std::max(cell_w, f.w);
        cell_h = std::max(cell_h, f.h);
    }
    std::vector<uint8_t> sheet(static_cast<size_t>(cell_w) * 128 * cell_h * 4,
                               0);
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::create_directories(dir + "/glyphs", ec);
    std::ostringstream meta;
    meta << "{\"entry\":2,\"frames\":" << view.frames.size()
         << ",\"cell_width\":" << cell_w << ",\"cell_height\":" << cell_h
         << ",\"transparent_indices\":[0,3],\"glyphs\":[";
    int count = 0;
    for (int code = 0; code < 128 && code < (int)view.frames.size(); ++code) {
        std::vector<uint8_t> idx;
        int w = 0;
        int h = 0;
        if (!sha_frame_indices(sha, kFontEntry, code, idx, w, h)) {
            continue;
        }
        std::vector<uint8_t> glyph(static_cast<size_t>(w) * h * 4, 0);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint8_t p = idx[y * w + x];
                if (p == 0 || p == 3) {
                    continue;
                }
                const uint8_t white[4] = {255, 255, 255, 255};
                std::memcpy(glyph.data() + (y * w + x) * 4, white, 4);
                std::memcpy(
                    sheet.data() +
                        ((y) * cell_w * 128 + code * cell_w + x) * 4,
                    white, 4);
            }
        }
        char name[64];
        std::snprintf(name, sizeof(name), "/glyphs/glyph_%03d.png", code);
        png_save(dir + name, glyph.data(), w, h, err);
        if (count++) {
            meta << ",";
        }
        meta << "{\"code\":" << code << ",\"width\":" << w
             << ",\"height\":" << h << "}";
    }
    meta << "]}";
    png_save(dir + "/main.png", sheet.data(), cell_w * 128, cell_h, err);
    write_text(dir + "/font.json", meta.str(), err);
    return success("font: " + std::to_string(count) + " glyphs -> " + dir);
}

Result import_font(const std::string& sha_path, const uint8_t pal[768],
                   const std::string& sheet, const std::string& out_sha) {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    std::string err;
    if (!png_load(sheet, rgba, w, h, err)) {
        return failure(err);
    }
    if (w < 128) {
        return failure("font sheet is too narrow");
    }
    const int cell_w = w / 128;
    ShaDoc sha;
    if (!sha_load(sha_path, sha, err)) {
        return failure(err);
    }
    EntryView view;
    if (!sha_parse_entry(sha, kFontEntry, view)) {
        return failure("font entry is empty");
    }
    std::vector<uint8_t> out = sha.file;
    int done = 0;
    for (int code = 0; code < 128 && code < (int)view.frames.size(); ++code) {
        const FrameInfo& f = view.frames[code];
        if (f.w <= 0 || f.h <= 0 || cell_w < f.w ||
            (code + 1) * cell_w > w) {
            continue;
        }
        uint8_t fg = 1;
        guess_font_foreground(sha, code, fg);
        std::vector<uint8_t> idx(static_cast<size_t>(f.w) * f.h, 0);
        for (int y = 0; y < f.h && y < h; ++y) {
            for (int x = 0; x < f.w; ++x) {
                const uint8_t* p = rgba.data() +
                                   (static_cast<size_t>(y) * w +
                                    code * cell_w + x) * 4;
                idx[y * f.w + x] = p[3] >= 128 ? fg : 0;
            }
        }
        std::vector<uint8_t> payload;
        size_t off = 0;
        if (!sha_encode_frame(sha, kFontEntry, code, idx, payload, off)) {
            continue;
        }
        std::memcpy(out.data() + off, payload.data(), payload.size());
        ++done;
    }
    if (!write_file(out_sha, out.data(), out.size(), err)) {
        return failure(err);
    }
    return success(std::to_string(done) + " glyphs imported");
}

// === music ================================================================

Result export_music_wav(const std::string& jill_exe, const std::string& game_id,
                        const std::string& data_dir, const std::string& track,
                        const std::string& path, double seconds) {
    if (jill_exe.empty()) {
        return failure("no built jill.exe (build the port to render music)");
    }
    // The renderer writes the WAV directly; cmd.exe reports "system cannot
    // find the path specified" when the destination folder is missing.
    const std::string out_path(path);
    const size_t slash = out_path.find_last_of("/\\");
    if (slash != std::string::npos && slash > 0) {
        std::error_code ec;
        fs::create_directories(out_path.substr(0, slash), ec);
    }
    char secs[32];
    std::snprintf(secs, sizeof(secs), "%.1f", std::max(1.0, seconds));
    std::string cmd = shell_quote(jill_exe) + " --game " +
                      shell_quote(game_id) + " --data " +
                      shell_quote(data_dir) + " --dump-music " +
                      shell_quote(path) + " --music-file " +
                      shell_quote(track) + " --music-seconds " + secs;
    int rc = -1;
#ifdef _WIN32
    // CreateProcess takes the command line verbatim; going through cmd /c
    // mangles quoted relative paths ("'port' is not recognized...").
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> args(cmd.begin(), cmd.end());
    args.push_back('\0');
    if (CreateProcessA(nullptr, args.data(), nullptr, nullptr, FALSE, 0,
                       nullptr, nullptr, &si, &pi)) {
        const DWORD wait_ms = static_cast<DWORD>(
            std::max(120.0, seconds * 4.0) * 1000.0);
        WaitForSingleObject(pi.hProcess, wait_ms);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        rc = static_cast<int>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    rc = std::system(cmd.c_str());
#endif
    std::error_code ec;
    if (rc != 0 || !fs::exists(path, ec) || fs::file_size(path, ec) <= 44) {
        return failure("music render failed for " + track +
                       (rc != 0 ? " (renderer " + std::to_string(rc) + ")"
                                : ""));
    }
    return success(track + " -> " + path);
}

Result export_music_all(const std::string& jill_exe, const std::string& game_id,
                        const std::string& data_dir, const std::string& dir,
                        double seconds) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::vector<std::string> tracks;
    for (fs::directory_iterator it(data_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        const std::string name = it->path().filename().string();
        const std::string lower = [&] {
            std::string s = name;
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char c) { return std::tolower(c); });
            return s;
        }();
        if (lower.size() >= 4 &&
            (lower.substr(lower.size() - 4) == ".ddt" ||
             lower.substr(lower.size() - 4) == ".ark" ||
             lower.substr(lower.size() - 4) == ".xr0" ||
             lower.substr(lower.size() - 4) == ".xr1" ||
             lower.substr(lower.size() - 4) == ".xr2" ||
             lower.substr(lower.size() - 4) == ".xr3")) {
            tracks.push_back(name);
        }
    }
    std::sort(tracks.begin(), tracks.end());
    int count = 0;
    for (const std::string& name : tracks) {
        std::string stem = name.substr(0, name.find_last_of('.'));
        const std::string out = dir + "/" + stem + ".wav";
        if (export_music_wav(jill_exe, game_id, data_dir, name, out, seconds).ok) {
            ++count;
        }
    }
    return success(std::to_string(count) + " tracks -> " + dir);
}

// === reference pack =======================================================

Result export_pack(const std::string& game_id, const std::string& data_dir,
                   const std::string& sha_path, const std::string& dma_path,
                   const std::string& vcl_path, const std::string& jill_exe,
                   const std::vector<std::string>& boards,
                   const uint8_t pal[768], const std::string& out_dir,
                   const PackOptions& opt) {
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    std::string messages;
    auto run = [&](const Result& r) {
        messages += (r.ok ? "  " : "  ! ") + r.text + "\n";
    };
    if (opt.palettes) {
        std::vector<std::array<uint8_t, 3>> cols;
        ShaDoc sha;
        std::string err;
        if (sha_load(sha_path, sha, err) &&
            palette_colours(sha, 0, pal, cols)) {
            palette_write_file(out_dir + "/palette.pal", cols);
            messages += "  palette.pal\n";
        }
    }
    if (opt.tiles) {
        std::vector<DmaRec> recs;
        std::string err;
        if (dma_load(dma_path, recs, err)) {
            for (const DmaRec& r : recs) {
                export_tile(r.tile_id, sha_path, dma_path, pal,
                            out_dir + "/tiles/" + std::to_string(r.tile_id) +
                                ".png");
            }
            messages += "  " + std::to_string(recs.size()) + " tiles\n";
        }
    }
    if (opt.text_pages) {
        run(export_text_pages(vcl_path, out_dir + "/text_pages"));
    }
    if (opt.sfx) {
        run(export_all_sfx(vcl_path, out_dir + "/sfx"));
    }
    if (opt.fonts) {
        run(export_font(sha_path, pal, out_dir + "/fonts"));
    }
    if (opt.portrait) {
        run(export_portrait(sha_path, pal, out_dir + "/portrait.png"));
    }
    if (opt.board_previews) {
        for (const std::string& b : boards) {
            Board board;
            std::string err;
            if (board.load(b, err)) {
                const std::string name = fs::path(b).stem().string();
                run(export_board_render(board, sha_path, dma_path, pal,
                                        out_dir + "/boards/" + name + ".png"));
            }
        }
    }
    if (opt.music) {
        run(export_music_all(jill_exe, game_id, data_dir,
                             out_dir + "/music", opt.music_seconds));
    }
    std::ostringstream manifest;
    manifest << "{\n  \"game\": \"" << game_id << "\",\n"
             << "  \"sha\": \"" << sha_path << "\",\n"
             << "  \"dma\": \"" << dma_path << "\",\n"
             << "  \"vcl\": \"" << vcl_path << "\"\n}\n";
    std::string manifest_err;
    write_text(out_dir + "/manifest.json", manifest.str(), manifest_err);
    return success("reference pack -> " + out_dir + "\n" + messages);
}

// === resource browser support =============================================

std::vector<ResourceItem> list_tiles(const std::string& dma_path) {
    std::vector<ResourceItem> out;
    std::vector<DmaRec> recs;
    std::string err;
    if (!dma_load(dma_path, recs, err)) {
        return out;
    }
    for (const DmaRec& r : recs) {
        ResourceItem item;
        item.index = r.tile_id;
        char label[96];
        std::snprintf(label, sizeof(label), "%03X %s", r.tile_id,
                      r.name.c_str());
        item.label = label;
        std::snprintf(label, sizeof(label), "shape %02X:%02X  attr %04X",
                      (r.shape_id >> 8) & 0xFF, r.shape_id & 0xFF, r.attr);
        item.detail = label;
        out.push_back(item);
    }
    return out;
}

std::vector<ResourceItem> list_shapes(const std::string& sha_path) {
    std::vector<ResourceItem> out;
    ShaDoc doc;
    std::string err;
    if (!sha_load(sha_path, doc, err)) {
        return out;
    }
    for (int i = 0; i < kShaEntries; ++i) {
        EntryView view;
        if (!sha_parse_entry(doc, i, view)) {
            continue;
        }
        ResourceItem item;
        item.index = i;
        char label[96];
        std::snprintf(label, sizeof(label), "%02X  %2d frames  bpp %d  %s",
                      i, static_cast<int>(view.frames.size()), view.src_bpp,
                      (view.flags & 1) ? "raw" : "xlate");
        item.label = label;
        item.detail = "bytes " + std::to_string(doc.sizes[i]);
        out.push_back(item);
    }
    return out;
}

std::vector<ResourceItem> list_sfx(const std::string& vcl_path) {
    std::vector<ResourceItem> out;
    VclDoc vcl;
    std::string err;
    if (!vcl_load(vcl_path, vcl, err)) {
        return out;
    }
    for (int i = 0; i < kVclSlots; ++i) {
        if (!vcl.sfx_size[i]) {
            continue;
        }
        ResourceItem item;
        item.index = i;
        char label[96];
        std::snprintf(label, sizeof(label), "%2d  %5d Hz  %5d bytes", i,
                      vcl.sfx_rate[i], vcl.sfx_size[i]);
        item.label = label;
        item.detail = "VCL sampled effect";
        out.push_back(item);
    }
    return out;
}

std::vector<ResourceItem> list_pages(const std::string& vcl_path) {
    std::vector<ResourceItem> out;
    VclDoc vcl;
    std::string err;
    if (!vcl_load(vcl_path, vcl, err)) {
        return out;
    }
    for (int i = 0; i < kVclPages; ++i) {
        if (!vcl.page_size[i]) {
            continue;
        }
        const auto lines = decode_page(vcl.file.data() + vcl.page_off[i],
                                       vcl.page_size[i]);
        ResourceItem item;
        item.index = i;
        char label[96];
        std::snprintf(label, sizeof(label), "PAGE %02d  %s", i,
                      lines.empty() ? "" : lines.front().text.c_str());
        item.label = label;
        item.detail = std::to_string(lines.size()) + " lines";
        out.push_back(item);
    }
    return out;
}

std::vector<ResourceItem> list_music(const std::string& data_dir) {
    std::vector<ResourceItem> out;
    std::error_code ec;
    for (fs::directory_iterator it(data_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        const std::string name = it->path().filename().string();
        std::string low = name;
        std::transform(low.begin(), low.end(), low.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        const bool cmf = low.size() >= 4 &&
                         (low.substr(low.size() - 4) == ".ddt" ||
                          low.substr(low.size() - 4) == ".ark" ||
                          low.substr(low.size() - 4) == ".xr0" ||
                          low.substr(low.size() - 4) == ".xr1" ||
                          low.substr(low.size() - 4) == ".xr2" ||
                          low.substr(low.size() - 4) == ".xr3");
        if (!cmf) {
            continue;
        }
        ResourceItem item;
        item.label = name;
        item.detail = std::to_string(
                          static_cast<unsigned long long>(
                              fs::file_size(it->path(), ec))) + " bytes";
        out.push_back(item);
    }
    std::sort(out.begin(), out.end(),
              [](const ResourceItem& a, const ResourceItem& b) {
                  return a.label < b.label;
              });
    return out;
}

std::vector<ResourceItem> list_config(const std::string& data_dir) {
    std::vector<ResourceItem> out;
    std::error_code ec;
    for (fs::directory_iterator it(data_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::string low = it->path().filename().string();
        std::transform(low.begin(), low.end(), low.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (low.substr(low.size() >= 4 ? low.size() - 4 : 0) != ".cfg") {
            continue;
        }
        std::vector<uint8_t> raw;
        std::string err;
        if (!read_file(it->path().string(), raw, err) || raw.size() < 254) {
            continue;
        }
        for (int i = 0; i < 10; ++i) {
            std::string name(reinterpret_cast<const char*>(raw.data()) +
                                 i * 10,
                             10);
            name = name.substr(0, name.find('\0'));
            const uint32_t score = rd32(raw.data() + 0x78 + i * 4);
            if (name.empty() && !score) {
                continue;
            }
            ResourceItem item;
            item.index = i;
            char label[96];
            std::snprintf(label, sizeof(label), "SCORE %d  %s  %u", i + 1,
                          name.c_str(), score);
            item.label = label;
            item.detail = it->path().filename().string();
            out.push_back(item);
        }
        for (int i = 0; i < 11; ++i) {
            ResourceItem item;
            item.index = 100 + i;
            char label[96];
            std::snprintf(label, sizeof(label), "OPTION %d  %u", i,
                          rd16(raw.data() + 0xE8 + i * 2));
            item.label = label;
            item.detail = it->path().filename().string();
            out.push_back(item);
        }
        break;
    }
    return out;
}

bool shape_preview(const std::string& sha_path, int entry, int frame,
                   ShapePreview& out, std::string& err) {
    ShaDoc doc;
    if (!sha_load(sha_path, doc, err)) {
        return false;
    }
    EntryView view;
    if (!sha_parse_entry(doc, entry, view)) {
        err = "shape entry is empty";
        return false;
    }
    out.frames = static_cast<int>(view.frames.size());
    if (frame < 0 || frame >= out.frames) {
        err = "no such frame";
        return false;
    }
    return sha_frame_indices(doc, entry, frame, out.px, out.w, out.h);
}

bool sfx_preview(const std::string& vcl_path, int slot,
                 std::vector<uint8_t>& pcm, int& rate, std::string& err) {
    VclDoc vcl;
    if (!vcl_load(vcl_path, vcl, err)) {
        return false;
    }
    if (slot < 0 || slot >= kVclSlots || !vcl.sfx_size[slot]) {
        err = "SFX slot has no data";
        return false;
    }
    pcm.assign(vcl.file.begin() + vcl.sfx_off[slot],
               vcl.file.begin() + vcl.sfx_off[slot] + vcl.sfx_size[slot]);
    rate = vcl.sfx_rate[slot] > 0 ? vcl.sfx_rate[slot] : 6000;
    return true;
}

std::string page_preview(const std::string& vcl_path, int page) {
    VclDoc vcl;
    std::string err;
    if (!vcl_load(vcl_path, vcl, err) || page < 0 || page >= kVclPages ||
        !vcl.page_size[page]) {
        return std::string();
    }
    const auto lines = decode_page(vcl.file.data() + vcl.page_off[page],
                                   vcl.page_size[page]);
    std::string out;
    for (const TextLine& line : lines) {
        out += line.text + "\n";
    }
    return out;
}

bool wav_load(const std::string& path, std::vector<uint8_t>& pcm, int& rate,
              std::string& err) {
    return wav_read(path, pcm, rate, err);
}

}  // namespace jill_assets
