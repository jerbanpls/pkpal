// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the players' own records, keyed by UUID (modding-docs world-server/PLAN.md 3.5, 8; P3-NOTES.md). P3 keeps what a
// rejoin needs: the name, the last position and heading the player sent while placed, and the look (kLookBytes: the one its hello
// carried, else the look its body got from the game the first time). The records are the server's own file in the world folder,
// <[fs] save_dir>/world-server/players.txt (text, one line per UUID, format line first; P4 adds the bag and money), loaded at start and written whole (temp file +
// rename, nxrt/file_write.h): at most every kFlushSeconds while something changed, at once on a leave or drop, on a console save and at
// stop. A missing file is an empty store; a line that does not parse is logged and skipped. Main thread only.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "world/shared/pkp_world_bag.h"

namespace nxrt::games::pkp::world::server::records {

inline constexpr double kFlushSeconds = 5.0;

struct Record {
    std::string uuid, name;
    bool has_pos = false;
    float pos[3] = {};
    float heading = 0;
    std::vector<uint8_t> look;   // empty or layout::kLookBytes
    int64_t seen = 0;            // unix seconds of the last change
    // P4: the player's own bag and money (empty until its first join gave it a starter bag)
    bool has_bag = false;
    bag::Contents bag;
};

void load();                              // at server start (logged: how many, from where)
const Record* find(const std::string& uuid);
// The player's record, made when new (with `name`); the name is kept up to date.
Record& touch(const std::string& uuid, const std::string& name);
void set_position(const std::string& uuid, const float pos[3], float heading);
void set_look(const std::string& uuid, const std::vector<uint8_t>& look, const char* source);
// P7: every record's position forgotten (an area travel: they name spots of the area the world left); how many had one.
size_t clear_positions(const char* why);
// P4: the player's bag as the server's game left it after one of its intents (or its starter bag); written at once (a bag is worth more
// than a position: flush is forced by the caller).
void set_bag(const std::string& uuid, const bag::Contents& b, const std::string& why);
// Writes the file when something changed: force = now, else when kFlushSeconds passed since the last write. `why` is logged.
void flush(double now_s, bool force, const char* why);
std::string path();

}  // namespace nxrt::games::pkp::world::server::records
