// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the acting scope, the server's game made to act as one player for the length of one intent (modding-docs world-server/
// P4-NOTES.md P4b). The game keeps one bag and one money for its own player (pkp_world_bag.h) and acts through the player in PM slot 0
// (the player manager's first slot pointer, PM + layout::kManagerPlayer): the bag drop, the ground pickup and the placed-part pick-up
// (lane 0) all use that player, its position and reach. enter() puts the server's own bag aside and the player's bag in, and swaps the
// slot pointers of PM slot 0 and the player's slot, so the player's own server body is the game's player; leave() reads the player's
// bag back and restores both. The 4th player sits in slot 0 (the server's own body): no swap.
// Nothing keeps the slot-0 pointer across the scope: an intent runs synchronously inside one game-frame callback on the game thread, so
// whatever the game's code reads from PM + 0x30 inside the scope is the acting body, and the next frame's input, camera and HUD code read
// the restored pointer. A job that the intent's code queues for later runs with the server's own body (Later, P4-NOTES).
// P5a: a talk acts through its event lane's player (lane 0: PM slot 0, lane 1: PM slot 1, EVENT-LANES-STATIC), so the scope can put the
// player's body into another PM slot (`into`); the same swap with that slot. A talk's scope lasts one runner tick (pkp_world_talks.h).
// P6a: the player's own friendship fields go into the creatures' records for the scope too (pkp_world_friends.h), so every gain in it
// is the acting player's.
// #1267: inside a scope the acting body is "this process's own player" (the is-local virtual vt+0x200 answers 1 for it and 0 for the
// server's own body), so every offline own-player test (invite, leave, pickups, tool reach, ...) passes for players 2-4 without a
// per-function rewrite; the local-pad test vt+0x1f8 keeps the game's answer (position, heading and pad binding are unchanged).
// Game thread only.
#pragma once
#include <array>
#include <cstdint>
#include <string>

#include "core/pkp_hook_set.h"
#include "core/pkp_layout.h"
#include "world/server/pkp_world_friends.h"
#include "world/shared/pkp_world_bag.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::acting {

struct Scope {
    bool ok = false;
    unsigned slot = 0;
    unsigned into = 0;        // the PM slot the acting body sits in inside the scope
    uint64_t body = 0;        // the acting body (the game's player inside the scope)
    uint64_t own_body = 0;    // the body PM slot `into` holds outside the scope (slot 0: the server's own)
    bool swapped = false;
    bool identity_swapped = false;
    bool logged = false;      // whether enter() emitted a swap-in log line (so leave() logs symmetrically)
    std::array<uint64_t, players::kSlots> saved_pm{};
    std::array<uint8_t, layout::kOwnIdentityBytes> own_identity{};
    int prev_slot = -1;       // previous acting slot (restored on leave; supports nested scopes)
    int prev_into = -1;       // previous acting lane/into (restored on leave)
    uint64_t prev_own = 0;    // previous server own body (restored on leave)
    uint64_t prev_body = 0;   // previous acting body (restored on leave)
    bag::Contents own_bag;    // put back by leave()
    friends::Saved friends;   // the world's friendship fields, put back by leave()
};

// Install/stop diagnostic hooks for tests that read acting identity inside a scope (H18).
void install(HookSet& hooks, uint64_t base);
void stop();
// False (with *why) when there is no player manager, no body in the player's slot or the bag cannot be swapped; nothing changed then.
bool enter(uint64_t base, unsigned slot, const bag::Contents& player_bag, Scope* s, std::string* why, unsigned into = 0);
// The player's bag after the scope into *after; the server's own bag, 49 B identity, and slot pointers restored.
void leave(uint64_t base, Scope& s, bag::Contents* after);
// Game thread: the pm_slot of the currently active acting scope, or -1 outside any scope (H16).
int current_slot();
// Game thread: the `into` PM slot (0 = lane 0, 1 = lane 1) of the currently active acting scope, or -1 outside any scope (H17).
int current_into();
// Game thread: the server's own player body (PM slot 0 outside any scope, or saved own_body when a lane-0 scope swapped PM slot 0).
uint64_t server_own_body(uint64_t base);
// Game thread: the acting body of the innermost open scope, or 0 outside any scope.
uint64_t acting_body();

}  // namespace nxrt::games::pkp::world::server::acting
