// SPDX-License-Identifier: GPL-3.0-or-later
// World server: authoritative player world actions & menu/bag operations.
// World-modifying actions (break_block, pickup_drop, pickup_part, place_block, drop_held) run directly on the game thread inside
// acting::Scope (pkp_world_acting.h) with immediate poll_items() flushes for ground drops and BagChange emissions for bag mutations.
// Legacy break/pickup/place leaf-intent replay is removed (refused if received). Remaining queued intents (BagOrder, Buy, Claim,
// Container, BuildKit, Outcome) are phased out in M8-M11.
// Cells reach clients through the dirty-cell module (pkp_world_dirty.h). Ground items are polled every kItemFrames frames and
// immediately after drop-mutating actions (EntitySpawn / EntityDespawn of kind Item).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_bag.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::actions {

inline constexpr int kItemFrames = 6;

struct BagChange {
    unsigned slot = 0;
    bag::Contents bag;
    std::string why;
    uint32_t version = 0;   // the record version this change made (P6c)
};
struct Refused {
    unsigned slot = 0;
    proto::Refusal refusal;
};
struct Out {
    std::vector<Refused> refusals;
    std::vector<proto::EntitySpawn> item_spawns;
    std::vector<proto::EntityDespawn> item_despawns;
    std::vector<BagChange> bags;
};

void start(uint64_t base);
void stop();
// Main thread. seat: the player's bag from its record (has_bag false: the game thread gives it a copy of the world's own bag as its
// starter, reported as a BagChange). unseat: its bag is forgotten here (the record keeps it).
void seat(unsigned pm_slot, const std::string& who, bool has_bag, const bag::Contents& b);
void unseat(unsigned pm_slot);
// The slot's record version now (any thread): what a join's record carries.
uint32_t record_version(unsigned pm_slot);
void push(unsigned pm_slot, const proto::Intent& in);
// Main thread: the operator's cell edit (console `setblock`): the game's cell writer on the game thread, outside any player's scope,
// as the game's own scripts write cells (the dirty-cell module sends it like any other server change).
void edit_cell(int x, int y, int z, uint16_t block);
// Main thread: the operator's resident placement (console `tpnpc`, a rig aid for talks): the resident `chara` moved to kPlaceAhead
// units in front of the body in PM slot `slot` (along `heading`, the one the player's positions carry), turned to face it (the actor's
// own set-position and set-heading); the stream carries it. It is placed again every game frame for kPlaceHoldFrames (its own walk
// would take it out of the talk selector's reach before the press, P5a), quietly; a new tpnpc for it starts a new hold.
inline constexpr float kPlaceAhead = 70.0f;
inline constexpr unsigned kPlaceHoldFrames = 600;
void place_resident(uint32_t chara, unsigned slot, float heading);
// Main thread: the operator's gift (console `give`, a rig aid): `count` of item id `item` added to the record bag of the player in `slot`
// (stacked onto a slot of the same item, else the first empty slot) on the game thread; the player gets it as a BagChange.
void give(unsigned slot, uint32_t item, uint8_t count);
// Game thread (P5a): `fn` runs inside the acting scope of the player in `slot` with its body in PM slot `into` (a talk's start and its
// lane's ticks, pkp_world_talks.h); a bag it changed becomes a BagChange (`what` names it). Inside a scope already: fn runs as it is.
// False with *why when the player has no bag here or the scope cannot be made (fn did not run).
bool act(::Ctx* c, unsigned slot, unsigned into, const char* what, const std::function<void()>& fn, std::string* why);
bool take(Out* out);
// Main thread: every ground item alive now (spawns), for a client that just got its snapshot.
std::vector<proto::EntitySpawn> current_items();
void game_frame(::Ctx* c, bool stage_up);
// H13: game-thread read of the player's authoritative bag & money for PlayerData digest/resync.
bool bag_of(unsigned slot, bag::Contents* out);
// Game-thread commit of a server-authoritative bag/money change (screens/executor); emits BagChange + PlayerRecord.
bool commit_bag(unsigned slot, const bag::Contents& b, const char* why);
// M7: direct authoritative game-thread world-action handlers in acting::Scope (replace legacy leaf-intent replay).
bool break_block(::Ctx* c, unsigned slot, int cx, int cy, int cz);
bool pickup_drop(::Ctx* c, unsigned slot, uint16_t net);
bool pickup_part(::Ctx* c, unsigned slot, int cx, int cy, int cz, bool auto_inhale = false);
bool place_block(::Ctx* c, unsigned slot, int cx, int cy, int cz, uint8_t bar_slot);
bool drop_held(::Ctx* c, unsigned slot, uint8_t bar_slot, uint8_t count);

}  // namespace nxrt::games::pkp::world::server::actions
