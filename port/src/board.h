#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

// Object record, 31 bytes in the board file and in DGROUP.  Fields match
// docs/jill1-engine.md #6.1; offsets are listed so the documentation stays
// traceable.
struct BoardObject {
    int kind = 0;        // +0x00
    int x = 0;           // +0x01
    int y = 0;           // +0x03
    int dx = 0;          // +0x05
    int dy = 0;          // +0x07
    int w = 0;           // +0x09
    int h = 0;           // +0x0B
    int state = 0;       // +0x0D
    int p0f = 0;         // +0x0F
    int p11 = 0;         // +0x11
    int p13 = 0;         // +0x13
    int flags = 0;       // +0x15
    int p1b = 0;         // +0x1B
    int ttl = 0;         // +0x1D
    // Player only: frames left in the pull-up ("raise") that finishes a climb.
    // Visual state; the documented state 3 still ends in state 0 as written.
    int raise = 0;
    // High-framerate presentation only: position at the previous logic tick.
    int prev_x = 0;
    int prev_y = 0;
    std::string text;    // attached board string, if any
};

struct Board {
    static constexpr int kCols = 128;
    static constexpr int kRows = 64;
    static constexpr int kHeaderSize = 0x46;
    // The shipped loader reads any u16 count; the runtime pool has room for
    // 0x100 records, and total-conversion mods exceed that (JillE peaks at
    // 258).  The port uses a vector, so allow a generous ceiling.
    static constexpr int kMaxObjects = 384;

    std::array<uint16_t, kCols * kRows> map{};
    std::vector<BoardObject> objects;
    std::array<uint8_t, kHeaderSize> header{};
    // Port-only save tail: opaque payload kept by save files (the hub board
    // stashed when a level was entered).  Empty for game boards.
    std::vector<uint8_t> extra;

    bool load(const std::string& path, std::string& err);
    // Parse a board payload that is already in memory (used for the hub block
    // embedded in a port save).  Trailing port save tails are ignored unless
    // `allow_extra` is set.
    bool decode(const uint8_t* data, size_t size, const std::string& label,
                std::string& err) {
        return parse(data, size, label, false, err);
    }
    // Write the live board back in the on-disk board layout.  This is exactly
    // what the original's save routine (FUN_22ab_0c9a) does, so a port save is
    // a normal board file (JN1SAVE.n and friends).  `extra` is appended as a
    // magic-tagged tail that only Board::load understands.
    bool save(const std::string& path, std::string& err) const;
    // Board payload without the `extra` tail, for embedding in a save.
    void encode(std::vector<uint8_t>& out) const;

    // Both records are ordinary board objects, so authored maps need no new
    // file format, header field or trailing data: they stay byte-compatible
    // with the original board format.  The originals recognise their hub by
    // board NAME plus a runtime flag that no board file can force; the port
    // stands in with the board name, plus TINY as the overworld avatar.
    //
    //   MAPDEMO (kind 67) is NOT a map marker.  The reconstructed source
    //     (JOBJ2.C msg_mapdemo) shows a demo watermark: dx=0 draws "DEMO",
    //     dx=1 draws "MAP", gated on video mode and `designflag`.  It is only
    //     added during demo playback (JUNGLE.C).  Only Jill 2/3/Onesimus have
    //     the kind; original Jill 1 has 64 kinds (0..63).
    //   TINY (kind 23) is the 4x10 top-down map avatar and IS the portable
    //     marker, present in every Jill including Jill 1.
    bool has_map_demo() const {
        for (const BoardObject& o : objects) {
            if (o.kind == 67) {
                return true;
            }
        }
        return false;
    }
    bool has_map_avatar() const {
        // Only object 0 is the player; other kind-23 records can be morphs.
        return !objects.empty() && objects[0].kind == 23;
    }
    bool world_map() const { return has_map_avatar(); }
    void set_map_demo(bool on) {
        if (!on) {
            objects.erase(
                std::remove_if(objects.begin(), objects.end(),
                               [](const BoardObject& o) { return o.kind == 67; }),
                objects.end());
            return;
        }
        if (has_map_demo()) {
            return;
        }
        BoardObject demo;
        demo.kind = 67;  // MAPDEMO, 64x16 where the kind exists
        demo.x = 32;
        demo.y = 10;
        demo.w = 64;
        demo.h = 16;
        demo.dx = 1;
        demo.prev_x = demo.x;
        demo.prev_y = demo.y;
        objects.push_back(demo);
    }

    int level_id() const { return header[0] | (header[1] << 8); }
    int health() const { return header[2] | (header[3] << 8); }
    int item_count_slot() const { return header[4] | (header[5] << 8); }
    int item_id(int i) const { return header[6 + i * 2] | (header[7 + i * 2] << 8); }
    std::string item_ids() const;

    static bool looks_like_board(const std::string& path);

private:
    bool parse(const uint8_t* d, size_t size, const std::string& label,
               bool allow_extra, std::string& err);
};
