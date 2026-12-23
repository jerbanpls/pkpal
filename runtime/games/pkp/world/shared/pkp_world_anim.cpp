// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: an actor's animation state (pkp_world_anim.h).
#include "world/shared/pkp_world_anim.h"

#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::world::anim {
namespace {

namespace L = layout;

uint64_t vfn(uint64_t obj, uint64_t slot) { return guest::rd<uint64_t>(guest::rd<uint64_t>(obj) + slot); }

uint64_t component(::Ctx* c, uint64_t base, uint64_t actor) {
    const uint16_t idx = movement_index(c, base, actor);
    if (idx >= L::kMovementCount) return 0;
    const uint64_t m = guest::deref(base + L::kMovementManager);
    if (!guest::ok(m, L::kMovementComponents + 8 * L::kMovementCount)) return 0;
    const uint64_t comp = guest::rd<uint64_t>(m + L::kMovementComponents + 8ull * idx);
    return guest::ok(comp, L::kMoveMotionSet + 8) ? comp : 0;
}

uint64_t packs(uint64_t base) {
    const uint64_t p = guest::deref(base + L::kMotionPackMgr);
    return guest::ok(p, L::kMotionPacks + L::kPackOfChara + 2 * (L::kFormMax + 1)) ? p + L::kMotionPacks : 0;
}

}  // namespace

uint16_t movement_index(::Ctx* c, uint64_t base, uint64_t actor) {
    return guest::ok(actor, L::kPlayerActorId + 2) ? static_cast<uint16_t>(guest::call(c, base + L::kMovementIndex, actor) & 0xffff) : 0xffff;
}

uint16_t motion_index(::Ctx* c, uint64_t base, uint64_t actor) {
    const uint64_t comp = component(c, base, actor);
    const uint64_t m = comp ? guest::rd<uint64_t>(comp + L::kMoveMotion) : 0;
    if (!guest::ok(m, 4)) return 0;
    const uint32_t i = guest::rd<uint32_t>(m);
    return i < 0xffff ? static_cast<uint16_t>(i) : 0;
}

uint16_t action(uint64_t actor) {
    const uint64_t ac = guest::ok(actor + L::kAction, 8) ? guest::rd<uint64_t>(actor + L::kAction) : 0;
    return guest::ok(ac, L::kActionId + 2) ? guest::rd<uint16_t>(ac + L::kActionId) : 0;
}

proto::Anim read(::Ctx* c, uint64_t base, uint64_t actor, bool player) {
    proto::Anim a;
    if (!guest::ok(actor, L::kPlayerForm + 4)) return a;
    if (player) a.form = guest::rd<uint16_t>(actor + L::kPlayerForm);
    a.motion = motion_index(c, base, actor);
    a.action = action(actor);
    return a;
}

bool is_base(uint16_t id) { return id == L::kActionGround || id == L::kActionBase101 || id == L::kActionBase103 || id == L::kActionTurn; }

bool start_base(::Ctx* c, uint64_t base, uint64_t actor) {
    guest::call(c, base + L::kStartBaseLocomotion, actor);
    return is_base(action(actor));
}

bool start_action(::Ctx* c, uint64_t base, uint64_t actor, uint16_t id) {
    const uint64_t sp = guest::scratch(c, 0x200), blk = sp + 0x40;   // kStartBaseLocomotion's parameter block, the rest zero
    for (uint64_t o = 0; o < 0x40; o += 8) guest::wr<uint64_t>(blk + o, 0);
    guest::wr<uint32_t>(blk + 0x10, 4);
    guest::wr<uint32_t>(blk + 0x24, 4);
    guest::wr<uint64_t>(blk + 0x38, 4);
    guest::call_n<8>(c, vfn(actor, L::kActorStartAction), {actor, id, blk, 0, 1, 0, 0, 0}, sp);
    return action(actor) == id;
}

const char* form_step_name(FormStep s) {
    switch (s) {
        case FormStep::Done: return "in the form";
        case FormStep::PackAsked: return "motion pack asked for";
        case FormStep::PackWait: return "motion pack still loading";
        case FormStep::Asked: return "form change asked";
        case FormStep::Bad: return "not a form";
    }
    return "?";
}

FormStep set_form(::Ctx* c, uint64_t base, uint64_t player, uint16_t form, uint16_t* pack) {
    if (form == 0 || form > L::kFormMax || !guest::ok(player, L::kPlayerForm + 4)) return FormStep::Bad;
    if (guest::rd<uint16_t>(player + L::kPlayerForm) == form) return FormStep::Done;
    if (const uint64_t p = packs(base)) {
        const uint16_t id = guest::rd<uint16_t>(p + L::kPackOfChara + 2ull * form);
        if (id && !(guest::call(c, base + L::kPackLoaded, p, id) & 1)) {
            if (*pack == id) return FormStep::PackWait;   // one request per form, never one per try
            guest::call(c, base + L::kPackRequest, p, id);
            *pack = id;
            return FormStep::PackAsked;
        }
    }
    guest::call(c, base + L::kSetWantedForm, player, form);
    guest::call_n<6>(c, base + L::kFormRequestWrite, {player + L::kFormRequest, form, 1, 0, 0, L::kFormChangeMotion});
    return FormStep::Asked;
}

void release_pack(::Ctx* c, uint64_t base, uint16_t pack) {
    if (const uint64_t p = packs(base); p && pack) guest::call(c, base + L::kPackRelease, p, pack, 0);
}

bool play_motion(::Ctx* c, uint64_t base, uint64_t actor, uint16_t form, uint16_t index) {
    if (!index || !component(c, base, actor)) return false;
    if ((guest::call(c, vfn(actor, L::kActorCharaNumber), actor) & 0xffff) != form) return false;   // kPlayMotionById would refuse
    guest::call_nf<5, 1>(c, base + L::kPlayMotionById, {actor + L::kPlayerActorId, form, index, 0xffffffffull, 0}, {0.f}, nullptr,
                         guest::scratch(c));
    return true;
}

}  // namespace nxrt::games::pkp::world::anim
