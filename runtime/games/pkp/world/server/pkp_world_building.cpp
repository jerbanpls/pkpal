// SPDX-License-Identifier: GPL-3.0-or-later
// World server: building kits and construction tracking (pkp_world_building.h).
#include "world/server/pkp_world_building.h"

#include <array>
#include <cstdio>
#include <map>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_bag.h"

namespace nxrt::games::pkp::world::server::building {
namespace {

using proto::kTag;
namespace L = layout;
constexpr uint64_t kScratchRoom = 0x10000;
constexpr uint32_t kWatchEveryFrames = 30;   // 1 Hz at 30 ticks/s

struct RecSnap {
    bool active = false;
    uint16_t x = 0, y = 0, z = 0;
    uint16_t worker = 0;
    int8_t state = -1;
    uint8_t step = 0;
    uint8_t working = 0;
};

struct State {
    uint64_t base = 0;
    uint32_t frames = 0;
    std::array<RecSnap, L::kBuildRecordCount> recs{};
    uint64_t starts = 0, recalls = 0, completes = 0, refused = 0;
};

State& st() {
    static State s;
    return s;
}

bool is_building_vt(uint64_t base, uint64_t vt) {
    return vt == base + L::kBuildClass0 || vt == base + L::kBuildClass1 || vt == base + L::kBuildClass2;
}

const char* action_name(uint32_t a) {
    switch (static_cast<proto::BuildAction>(a)) {
        case proto::BuildAction::Start: return "start";
        case proto::BuildAction::Recall: return "recall";
        case proto::BuildAction::Complete: return "complete";
        case proto::BuildAction::Press: return "press";
    }
    return "unknown";
}

uint64_t lookup_building(::Ctx* c, uint64_t base, const int16_t cell[3], uint64_t sp) {
    const uint64_t key_buf = sp + 0x100;
    guest::wr<uint16_t>(key_buf + 0, static_cast<uint16_t>(cell[0]));
    guest::wr<uint16_t>(key_buf + 2, static_cast<uint16_t>(cell[1]));
    guest::wr<uint16_t>(key_buf + 4, static_cast<uint16_t>(cell[2]));
    return guest::call(c, base + L::kPlacedObjectByKey, key_buf, 0, 0, 0, 0, sp);
}

// Verify that `after` contains no more of any item than `before` (materials may only be consumed, never conjured).
bool bag_is_subset(const std::vector<proto::BagSlot>& before, const std::vector<proto::BagSlot>& after, std::string* diff) {
    std::map<uint32_t, uint32_t> tb, ta;
    for (const proto::BagSlot& s : before)
        if ((s.item & 0x1fff) && s.count) tb[s.item & 0x7fffffff] += s.count;
    for (const proto::BagSlot& s : after)
        if ((s.item & 0x1fff) && s.count) ta[s.item & 0x7fffffff] += s.count;
    for (const auto& [k, v] : ta) {
        const auto it = tb.find(k);
        const uint32_t have = it == tb.end() ? 0 : it->second;
        if (v > have) {
            char t[64];
            std::snprintf(t, sizeof t, "item 0x%x increased %u -> %u", k, have, v);
            *diff = t;
            return false;
        }
    }
    return true;
}

bool run_start(::Ctx* c, uint64_t base, uint64_t obj, uint64_t vt, const proto::Intent& in, uint64_t sp, std::string* what,
               std::string* why) {
    const int8_t cur = guest::rd<int8_t>(obj + L::kBuildState);
    if (cur >= 6) {
        *why = "building is already started or finished (state " + std::to_string(static_cast<int>(cur)) + ")";
        return false;
    }
    int stacks_diff = 0;
    if (in.bag.size() == proto::kBagSlots) {
        bag::Contents now_bag;
        if (!bag::read(base, &now_bag)) {
            *why = "could not read acting player bag on server";
            return false;
        }
        std::string diff;
        if (!bag_is_subset(now_bag.slots, in.bag, &diff)) {
            *why = "deposit bag is not a subset of server bag (" + diff + ")";
            return false;
        }
        stacks_diff = bag::used(now_bag.slots) - bag::used(in.bag);
        now_bag.slots = in.bag;
        bag::write(base, now_bag);
    }
    // Host's own start sequence from 0x85b430 (without the local screen UI): vt+0x928(obj, 0), then SetBuildState(obj, 6, 0xff, 1).
    if (guest::ok(vt + L::kBuildVtPreStart, 8)) {
        const uint64_t pre = guest::rd<uint64_t>(vt + L::kBuildVtPreStart);
        if (pre) guest::call(c, pre, obj, 0, 0, 0, 0, sp);
    }
    const uint64_t set_fn = guest::ok(vt + L::kBuildVtSetState, 8) ? guest::rd<uint64_t>(vt + L::kBuildVtSetState) : 0;
    if (!set_fn) {
        *why = "building vtable has no SetBuildState";
        return false;
    }
    guest::call(c, set_fn, obj, 6, 0xff, 1, 0, sp);
    const int8_t after = guest::rd<int8_t>(obj + L::kBuildState);
    const uint8_t rec_slot = guest::rd<uint8_t>(obj + L::kBuildSlot);
    ++st().starts;
    char t[220];
    std::snprintf(t, sizeof t, "building (%d,%d,%d) started: state %d -> %d (slot %u, bag stacks consumed %d, class main+0x%llx)",
                  in.cell[0], in.cell[1], in.cell[2], static_cast<int>(cur), static_cast<int>(after),
                  static_cast<unsigned>(rec_slot), stacks_diff, static_cast<unsigned long long>(vt - base));
    *what = t;
    return true;
}

bool run_state9(::Ctx* c, uint64_t base, uint64_t obj, uint64_t vt, proto::BuildAction act, const proto::Intent& in, uint64_t sp,
                std::string* what, std::string* why) {
    const int8_t cur = guest::rd<int8_t>(obj + L::kBuildState);
    if (cur != 9) {
        *why = "building is not at state 9 (current state " + std::to_string(static_cast<int>(cur)) + ")";
        return false;
    }
    if (act == proto::BuildAction::Complete && vt != base + L::kBuildClass1) {
        // Class 0x327cf68 / 0x327e248 complete via kBuildConfirm (0x863d48, vt+0x6b8).
        guest::call(c, base + L::kBuildConfirm, obj, 0, 0, 0, 0, sp);
        ++st().completes;
    } else {
        // vt+0x4b8: 0x85ec8c (class 0x327d8d8 -> 0xc) or 0x8739f8 (0x327cf68/0x327e248 -> 0xa worker recall).
        const uint64_t fn = guest::ok(vt + L::kBuildVtComplete, 8) ? guest::rd<uint64_t>(vt + L::kBuildVtComplete) : 0;
        if (!fn) {
            *why = "building vtable has no vt+0x4b8";
            return false;
        }
        guest::call(c, fn, obj, 0, 0, 0, 0, sp);
        if (act == proto::BuildAction::Recall) ++st().recalls;
        else ++st().completes;
    }
    const int8_t after = guest::rd<int8_t>(obj + L::kBuildState);
    char t[192];
    std::snprintf(t, sizeof t, "building (%d,%d,%d) %s: state %d -> %d (class main+0x%llx)",
                  in.cell[0], in.cell[1], in.cell[2], action_name(static_cast<uint32_t>(act)),
                  static_cast<int>(cur), static_cast<int>(after), static_cast<unsigned long long>(vt - base));
    *what = t;
    return true;
}

}  // namespace

void start(uint64_t main_base) {
    State& s = st();
    s = State{};
    s.base = main_base;
    NXLOG_I(kTag, "building: server on (no-roles ownership: any player may use any kit; watching %u build records)",
            L::kBuildRecordCount);
}

void stop() {
    State& s = st();
    if (s.base)
        NXLOG_I(kTag, "building: server off (starts=%llu recalls=%llu completes=%llu refused=%llu)",
                static_cast<unsigned long long>(s.starts), static_cast<unsigned long long>(s.recalls),
                static_cast<unsigned long long>(s.completes), static_cast<unsigned long long>(s.refused));
    s.base = 0;
}

bool run(::Ctx* c, uint64_t main_base, unsigned slot, const proto::Intent& in, std::string* what, std::string* why) {
    const uint64_t sp = guest::scratch(c, kScratchRoom);
    const uint64_t obj = lookup_building(c, main_base, in.cell, sp);
    if (!obj || !guest::ok(obj, L::kBuildSlot + 1)) {
        ++st().refused;
        char t[128];
        std::snprintf(t, sizeof t, "no building object at key (%d,%d,%d)", in.cell[0], in.cell[1], in.cell[2]);
        *why = t;
        NXLOG_W(kTag, "building: slot %u %s refused: %s", slot, action_name(in.menu[0]), why->c_str());
        return false;
    }
    const uint64_t vt = guest::rd<uint64_t>(obj);
    if (!is_building_vt(main_base, vt)) {
        ++st().refused;
        char t[160];
        std::snprintf(t, sizeof t, "object 0x%llx at (%d,%d,%d) is not a building (vtable main+0x%llx)",
                      static_cast<unsigned long long>(obj), in.cell[0], in.cell[1], in.cell[2],
                      static_cast<unsigned long long>(vt > main_base ? vt - main_base : 0));
        *why = t;
        NXLOG_W(kTag, "building: slot %u %s refused: %s", slot, action_name(in.menu[0]), why->c_str());
        return false;
    }

    const auto act = static_cast<proto::BuildAction>(in.menu[0]);
    bool ok = false;
    if (act == proto::BuildAction::Start) {
        ok = run_start(c, main_base, obj, vt, in, sp, what, why);
    } else if (act == proto::BuildAction::Recall || act == proto::BuildAction::Complete) {
        ok = run_state9(c, main_base, obj, vt, act, in, sp, what, why);
    } else if (act == proto::BuildAction::Press) {
        const int8_t cur = guest::rd<int8_t>(obj + L::kBuildState);
        if (cur == 0 || cur == 1) ok = run_start(c, main_base, obj, vt, in, sp, what, why);
        else if (cur == 9) ok = run_state9(c, main_base, obj, vt, proto::BuildAction::Complete, in, sp, what, why);
        else {
            *why = "kit press has no action at build state " + std::to_string(static_cast<int>(cur));
            ok = false;
        }
    } else {
        *why = "unknown build action " + std::to_string(in.menu[0]);
    }
    if (!ok) {
        ++st().refused;
        NXLOG_W(kTag, "building: slot %u %s at (%d,%d,%d) refused: %s", slot, action_name(in.menu[0]),
                in.cell[0], in.cell[1], in.cell[2], why->c_str());
    } else {
        NXLOG_I(kTag, "building: slot %u ran: %s", slot, what->c_str());
    }
    return ok;
}

void game_frame(bool stage_up) {
    State& s = st();
    if (!s.base || !stage_up || (++s.frames % kWatchEveryFrames) != 0) return;
    const uint64_t root = guest::deref(s.base + L::kSaveRoot);
    if (!root || !guest::ok(root + L::kBuildRecords, uint64_t{L::kBuildRecordCount} * L::kBuildRecordSize)) return;
    for (uint32_t i = 0; i < L::kBuildRecordCount; ++i) {
        const uint64_t rec = root + L::kBuildRecords + uint64_t{i} * L::kBuildRecordSize;
        RecSnap cur;
        cur.active = (guest::rd<uint8_t>(rec + L::kBuildRecordActive) & 1) != 0;
        if (cur.active) {
            cur.x = guest::rd<uint16_t>(rec + 0);
            cur.y = guest::rd<uint16_t>(rec + 2);
            cur.z = guest::rd<uint16_t>(rec + 4);
            cur.worker = guest::rd<uint16_t>(rec + L::kBuildRecordWorker);
            cur.state = guest::rd<int8_t>(rec + L::kBuildRecordState);
            cur.step = guest::rd<uint8_t>(rec + L::kBuildRecordStep);
            cur.working = guest::rd<uint8_t>(rec + L::kBuildRecordWorking);
        }
        const RecSnap& prev = s.recs[i];
        if (cur.active != prev.active || cur.state != prev.state || cur.step != prev.step || cur.worker != prev.worker ||
            cur.working != prev.working) {
            if (cur.active)
                NXLOG_I(kTag, "building watch: slot %u (%u,%u,%u) state %d -> %d, step %u -> %u, worker %u (at_work=%u)",
                        i, cur.x, cur.y, cur.z, static_cast<int>(prev.state), static_cast<int>(cur.state),
                        static_cast<unsigned>(prev.step), static_cast<unsigned>(cur.step),
                        static_cast<unsigned>(cur.worker), static_cast<unsigned>(cur.working));
            else if (prev.active)
                NXLOG_I(kTag, "building watch: slot %u (%u,%u,%u) cleared (was state %d)", i, prev.x, prev.y, prev.z,
                        static_cast<int>(prev.state));
            s.recs[i] = cur;
        }
    }
}

}  // namespace nxrt::games::pkp::world::server::building
