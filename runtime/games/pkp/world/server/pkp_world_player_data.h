// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the game data the world keeps per player (modding-docs world-server/P6-NOTES.md; PLAN.md section 0, owner defaults):
//   claims       the challenge ids this player claimed (each player claims each challenge once; the world's own state byte says done or
//                claimed for the world, pkp_world_menu_ops.h keeps the two apart)
//   friendships  per creature (chara < layout::kFriendCount) the per-player fields of its live record (proto::kFriendFields: points,
//                thanks, received-present level, the daily gate bytes). A creature this player never met has none: its fields are 0.
// The file is the world folder's <[fs] save_dir>/world-server/player-data.txt (text; line 1 the format, then per player, tab-separated:
// uuid, the claimed ids (comma-separated decimal, or "-"), the friendship rows ("chara:28 hex digits" comma-separated, or "-"), the stamp
// card in hex (or "-"; files without the field load with none)). Loaded at
// start, written whole (temp file + rename) at most every kFlushSeconds while something changed and at once on a forced flush.
// Threads: seat / unseat on the main thread (the session layer knows the UUIDs); everything else on the game thread. A change marks the
// player's data to be sent (take(): the slot and its PlayerData), so its client shows its own claims and friendships.
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::player_data {

inline constexpr double kFlushSeconds = 5.0;
using Fields = std::array<uint8_t, proto::kFriendBytes>;

void load();
// Main thread: the player in PM slot `slot` is `uuid`, named `name` (its join name: what the game gets as m_PlayerName in the acting
// scope); `who` is its log label (name + UUID head). Its data is sent once the game thread took the seat; unseat forgets the slot.
void seat(unsigned slot, const std::string& uuid, const std::string& name, const std::string& who);
void unseat(unsigned slot);
// Main thread: a joining player's stream started: its whole data goes again (the client writes it after its snapshot).
void resend(unsigned slot);

// Game thread.
void game_frame(double now_s);
bool seated(unsigned slot);
std::string who(unsigned slot);
std::string name(unsigned slot);   // the seated player's join name, empty for nobody (who() is a log label, never shown in game)
std::string uuid(unsigned slot);   // the seated player's UUID (32 hex digits), empty for nobody
// The player's claims.
bool claimed(unsigned slot, uint16_t id);
void add_claim(unsigned slot, uint16_t id);
// Drops `id` from every player's claims (the world's challenge went back to open); returns how many held it.
int clear_claim(uint16_t id);
// Every claimed id of any player (the reset check).
std::set<uint16_t> all_claims();
// The player's fields of creature `chara` (0s for one it never met).
Fields friend_row(unsigned slot, uint16_t chara);
std::map<uint16_t, Fields> friend_rows(unsigned slot);   // every row of the player (creatures it met)
void set_friend_row(unsigned slot, uint16_t chara, const Fields& f);
// The player's own stamp card (layout::kStampCard .. kStampCardEnd, from its stamp rally outcome; sent back in its PlayerData).
void set_stamp(unsigned slot, const std::vector<uint8_t>& card);
// Offline seeding (world_import): stores a friendship row directly for `uuid` (marks dirty for the next flush).
void seed_friend_row(const std::string& uuid, uint16_t chara, const Fields& f);
// Every player's fields of `chara` (the island tally takes the highest), seated or not.
std::vector<Fields> all_rows(uint16_t chara);

struct Send {
    unsigned slot = 0;
    proto::PlayerData data;
};
std::vector<Send> take();
void flush(double now_s, bool force, const char* why);

}  // namespace nxrt::games::pkp::world::server::player_data
