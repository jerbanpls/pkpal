// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: an actor's animation state as the game keeps it, read and applied through the game's own calls (#1275: other
// players' transformations never showed and every remote body slid in an idle pose). Read: a player's form (+kPlayerForm), the index of
// the motion its movement component plays (kMoveMotion), its action id ([+kAction]+kActionId). Apply: the form through the game's own
// change (motion pack asked for first: a form with no motions draws as nothing), a motion through the game's remote-pose apply
// kPlayMotionById (what Link Play's record apply 0x271360 calls), a resident's base locomotion through kStartBaseLocomotion (what the
// creature AI's behaviours call; cut on a logic-off client), any other action through StartAction. Game thread only (guest calls).
#pragma once
#include <cstdint>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::anim {

proto::Anim read(::Ctx* c, uint64_t base, uint64_t actor, bool player);   // form only for players (0 otherwise)
uint16_t motion_index(::Ctx* c, uint64_t base, uint64_t actor);          // 0: no movement component or no motion
uint16_t action(uint64_t actor);                                         // 0: none
uint16_t movement_index(::Ctx* c, uint64_t base, uint64_t actor);        // kMovementIndex; 0xffff none
bool is_base(uint16_t action);   // 100 / 101 / 103 (kStartBaseLocomotion's picks) and the actor update's own turn 884
bool start_base(::Ctx* c, uint64_t base, uint64_t actor);                 // true: its action is a base one afterwards
bool start_action(::Ctx* c, uint64_t base, uint64_t actor, uint16_t id);  // true: its action is `id` afterwards
enum class FormStep { Done, PackAsked, PackWait, Asked, Bad };
const char* form_step_name(FormStep s);
// *pack in / out: the pack this body holds (0 none), for the caller to give back (release_pack) when the body leaves that form or goes.
FormStep set_form(::Ctx* c, uint64_t base, uint64_t player, uint16_t form, uint16_t* pack);
void release_pack(::Ctx* c, uint64_t base, uint16_t pack);
bool play_motion(::Ctx* c, uint64_t base, uint64_t actor, uint16_t form, uint16_t index);   // false: form differs or no component

}  // namespace nxrt::games::pkp::world::anim
