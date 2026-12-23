// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the players' actions (pkp_world_actions.h).
#include "world/server/pkp_world_actions.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_acting.h"
#include "world/server/pkp_world_building.h"
#include "world/server/pkp_world_menu_ops.h"
#include "world/server/pkp_world_player_data.h"
#include "world/server/pkp_world_requests.h"
#include "world/shared/pkp_world_cells.h"
#include "world/shared/pkp_world_drops.h"
#include "world/shared/pkp_world_placing.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::server::actions {
namespace {

using proto::kTag;
namespace L = layout;

struct Queued {
    unsigned slot = 0;
    proto::Intent in;
};
struct CellEdit {
    int x, y, z;
    uint16_t block;
};
struct Placement {
    uint32_t chara;
    unsigned slot;
    float heading;
    unsigned frames = 0;   // game frames it was held so far
};
std::vector<Placement> g_held;   // game thread: placements held for kPlaceHoldFrames
struct Gift {
    unsigned slot;
    uint32_t item;
    uint8_t count;
};
struct Seat {
    std::string who;
    bool pending = false;     // set by seat(), taken by the game thread
    bool has_bag = false;
    bag::Contents bag;
};

uint64_t g_base = 0;
// shared (g_mu)
std::mutex g_mu;
std::deque<Queued> g_in;
std::vector<CellEdit> g_edits_in;
std::vector<Placement> g_places_in;
std::vector<Gift> g_gifts_in;
std::array<Seat, players::kSlots> g_seat_in{};
std::array<bool, players::kSlots> g_unseat_in{};
Out g_out;
bool g_out_any = false;
std::map<uint16_t, proto::EntitySpawn> g_items_alive;
// game thread
std::array<std::optional<bag::Contents>, players::kSlots> g_bags;
std::array<std::string, players::kSlots> g_who;
std::map<uint16_t, drops::Ground> g_items;
uint64_t g_frames = 0, g_intents = 0, g_refused = 0;
bool g_items_ready = false;
bool g_acting = false;   // inside act()'s scope
std::array<std::atomic<uint32_t>, players::kSlots> g_version{};   // per slot: the record version (bumped by emit_bag; read by the join)

std::string who(unsigned slot) { return g_who[slot].empty() ? "slot " + std::to_string(slot) : g_who[slot] + " (slot " + std::to_string(slot) + ")"; }

// Every change of a player's record bumps its version (P6c: an Outcome names the version it started from).
void emit_bag(unsigned slot, const bag::Contents& b, const std::string& why) {
    const uint32_t v = g_version[slot].fetch_add(1, std::memory_order_relaxed) + 1;
    std::lock_guard<std::mutex> lk(g_mu);
    g_out.bags.push_back({slot, b, why, v});
    g_out_any = true;
}

// The intent not run: logged, a Refusal to the player and its record again (the client's bag shows the server's).
void refuse(unsigned slot, const proto::Intent& in, const std::string& why) {
    ++g_refused;
    NXLOG_I(kTag, "actions: intent %u %s from %s refused: %s", in.seq, proto::intent_name(in.type), who(slot).c_str(), why.c_str());
    std::lock_guard<std::mutex> lk(g_mu);
    g_out.refusals.push_back({slot, proto::Refusal{in.seq, in.type, why}});
    if (g_bags[slot])
        g_out.bags.push_back({slot, *g_bags[slot], "refused " + std::string(proto::intent_name(in.type)), g_version[slot].load(std::memory_order_relaxed)});
    g_out_any = true;
}

proto::EntitySpawn item_spawn(const drops::Ground& g) {
    proto::EntitySpawn s;
    s.kind = proto::EntityKind::Item;
    s.key = g.net;
    proto::ItemLook l;
    l.item = g.item;
    l.count = g.count;
    std::memcpy(l.pos, g.pos, sizeof l.pos);
    s.look = proto::encode_look(l);
    return s;
}

void poll_items() {
    std::map<uint16_t, drops::Ground> now;
    for (const drops::Ground& g : drops::list(g_base)) now[g.net] = g;
    std::vector<proto::EntitySpawn> sp;
    std::vector<proto::EntityDespawn> de;
    for (const auto& [net, g] : g_items) {
        auto it = now.find(net);
        if (it != now.end() && it->second.item == g.item && it->second.count == g.count) continue;
        de.push_back({proto::EntityKind::Item, net});
        if (g_items_ready)
            NXLOG_I(kTag, "actions: ground item %u (item 0x%x x%u at %.0f %.0f %.0f) gone: despawn to every client", net, g.item, g.count, g.pos[0],
                    g.pos[1], g.pos[2]);
    }
    for (const auto& [net, g] : now) {
        auto it = g_items.find(net);
        if (it != g_items.end() && it->second.item == g.item && it->second.count == g.count) continue;
        sp.push_back(item_spawn(g));
        if (g_items_ready)
            NXLOG_I(kTag, "actions: ground item %u appeared (item 0x%x x%u at %.0f %.0f %.0f): spawn to every client", net, g.item, g.count, g.pos[0],
                    g.pos[1], g.pos[2]);
    }
    if (!g_items_ready) NXLOG_I(kTag, "actions: %zu ground items on the server's stage at the first read", now.size());
    g_items_ready = true;
    g_items = std::move(now);
    if (sp.empty() && de.empty()) return;
    std::lock_guard<std::mutex> lk(g_mu);
    for (const proto::EntityDespawn& d : de) g_items_alive.erase(d.key);
    for (const proto::EntitySpawn& s : sp) g_items_alive[s.key] = s;
    g_out.item_despawns.insert(g_out.item_despawns.end(), de.begin(), de.end());
    g_out.item_spawns.insert(g_out.item_spawns.end(), sp.begin(), sp.end());
    g_out_any = true;
}

std::string bag_line(const bag::Contents& b) {
    return std::to_string(bag::used(b.slots)) + " stacks, money " + std::to_string(b.money);
}

// The slots (and money) that differ between two bags: "slot 3 0x40a x10 -> 0x40a x9" ...
std::string bag_diff(const bag::Contents& a, const bag::Contents& b) {
    std::string s;
    char t[96];
    if (a.money != b.money) {
        std::snprintf(t, sizeof t, "money %u -> %u", a.money, b.money);
        s = t;
    }
    for (size_t i = 0; i < a.slots.size() && i < b.slots.size(); ++i) {
        if (a.slots[i] == b.slots[i]) continue;
        std::snprintf(t, sizeof t, "%sslot %zu 0x%x x%u -> 0x%x x%u", s.empty() ? "" : ", ", i, a.slots[i].item, a.slots[i].count, b.slots[i].item,
                      b.slots[i].count);
        s += t;
    }
    return s.empty() ? "no slot differs" : s;
}

// Every stack of a bag with what it places (the run scripts pick a block item and a part item from this line).
void log_bag_kinds(::Ctx* c, unsigned slot, const bag::Contents& b) {
    std::string s;
    char t[96];
    for (size_t i = 0; i < b.slots.size(); ++i) {
        const proto::BagSlot& st = b.slots[i];
        if (!(st.item & items::kIdMask) || !st.count) continue;
        const uint64_t rec = items::record(c, g_base, st.item & items::kIdMask);
        const uint8_t kind = rec && guest::ok(rec + L::kItemKindByte, 1) ? guest::rd<uint8_t>(rec + L::kItemKindByte) : 0;
        const uint16_t id = rec && guest::ok(rec + L::kItemBlockId, 2) ? guest::rd<uint16_t>(rec + L::kItemBlockId) : 0;
        if (kind == L::kItemKindPart)
            std::snprintf(t, sizeof t, " [%zu] 0x%x x%u kind 2 part 0x%x (its item 0x%x)", i, st.item, st.count, id,
                          placing::part_item(c, g_base, id));
        else std::snprintf(t, sizeof t, " [%zu] 0x%x x%u kind %u id 0x%x", i, st.item, st.count, kind, id);
        s += t;
    }
    NXLOG_I(kTag, "actions: %s bag stacks:%s", who(slot).c_str(), s.empty() ? " none" : s.c_str());
}

void take_one(bag::Contents& b, int at) {
    if (--b.slots[at].count == 0) b.slots[at].item = 0;
}

void write_cell_plain(::Ctx* c, uint64_t w, int x, int y, int z, uint16_t block) {
    const uint64_t sp = guest::scratch(c, 0x400);
    const uint64_t rec = sp + 0x100;
    std::memset(reinterpret_cast<void*>(rec), 0, 0x20);
    guest::wr<float>(rec, -1.0f);
    guest::wr<uint16_t>(rec + 0xe, 9);
    guest::wr<uint32_t>(rec + 0x10, 0xff);
    guest::wr<uint16_t>(rec + 0x14, 0xff);
    guest::call_n<8>(c, g_base + L::kCellWriter,
                     {w, static_cast<uint64_t>(x), static_cast<uint64_t>(y), static_cast<uint64_t>(z), block, 0, rec, 0}, sp);
}

uint32_t block_drop_item(::Ctx* c, uint16_t block_id) {
    const uint32_t bid = block_id & 0x7ffu;
    if (bid == 0) return 0;
    if ((guest::call(c, g_base + L::kBlockHasDrop, bid) & 1u) == 0) return 0;
    const uint64_t mgr_root = guest::deref(guest::deref(g_base + L::kGotBlockDropMgr));
    if (!mgr_root) return 0;
    const uint64_t sp = guest::scratch(c, 0x200);
    const uint64_t out_extra = sp + 0x40;
    std::memset(reinterpret_cast<void*>(out_extra), 0, 0x40);
    const uint32_t item = static_cast<uint32_t>(guest::call(c, g_base + L::kBlockDropItem, mgr_root + L::kBlockDropMgrOff, bid, out_extra, 0, 0, sp)) & 0xffffu;
    return (item >= 1 && item <= 0x176fu) ? item : 0;
}

void run(::Ctx* c, const Queued& q) {
    const unsigned slot = q.slot;
    const proto::Intent& in = q.in;
    ++g_intents;
    if (!g_bags[slot]) return refuse(slot, in, "the player has no bag here yet (not seated or its record not loaded)");
    const uint64_t w = cells::world(g_base);
    if (!w) return refuse(slot, in, "no stage on the server");
    if (in.type == proto::IntentType::BagOrder) {
        if (in.bag.size() != proto::kBagSlots || !bag::same_items(in.bag, g_bags[slot]->slots))
            return refuse(slot, in, in.bag.size() == proto::kBagSlots ? "the bag order holds other items than the player's record" :
                                                                         "the bag order is not a whole bag");
        g_bags[slot]->slots = in.bag;
        NXLOG_I(kTag, "actions: intent %u bag-order from %s taken (%s)", in.seq, who(slot).c_str(), bag_line(*g_bags[slot]).c_str());
        emit_bag(slot, *g_bags[slot], "bag rearranged");
        return;
    }
    // Authoritative world-mutation intents forwarded from native client ability/place/break leaves.
    if (in.type == proto::IntentType::Break) {
        const int cx = static_cast<int>(static_cast<int16_t>(in.regs[1] & 0xffffu));
        const int cy = static_cast<int>(in.regs[2] & 0xffu);
        const int cz = static_cast<int>(static_cast<int16_t>(in.regs[3] & 0xffffu));
        if (!break_block(c, slot, cx, cy, cz))
            NXLOG_I(kTag, "actions: native Break (%d,%d,%d) from %s did not change cell", cx, cy, cz, who(slot).c_str());
        return;
    }
    if (in.type == proto::IntentType::BreakPart) {
        const int cx = static_cast<int>(static_cast<int16_t>(in.regs[1] & 0xffffu));
        const int cy = static_cast<int>(in.regs[2] & 0xffu);
        const int cz = static_cast<int>(static_cast<int16_t>(in.regs[3] & 0xffffu));
        const uint64_t prec = placing::part_at(g_base, cx, cy, cz, true);
        if (!prec) {
            NXLOG_I(kTag, "actions: native BreakPart (%d,%d,%d) from %s: no part at cell", cx, cy, cz, who(slot).c_str());
            return;
        }
        const uint16_t part_id = static_cast<uint16_t>(guest::rd<uint32_t>(prec + 4) & 0xfffu);
        const uint32_t drop_item = placing::part_item(c, g_base, part_id);
        acting::Scope s;
        std::string why;
        if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return;
        const uint64_t sp = guest::scratch(c, 0x400);
        for (uint64_t o = 0; o < 0x40; o += 8) guest::wr<uint64_t>(sp + o, 0);
        guest::call_n<8>(c, g_base + L::kBreakPartLeaf, {0, static_cast<uint64_t>(static_cast<uint16_t>(cx)),
                         static_cast<uint64_t>(static_cast<uint8_t>(cy)), static_cast<uint64_t>(static_cast<uint16_t>(cz)),
                         0, 0, 0, 0}, sp);
        const bool broke = placing::part_at(g_base, cx, cy, cz, true) == 0;
        if (broke && drop_item) {
            const float pos[3] = {cx * 100.0f - 100000.0f + 50.0f, cy * 100.0f + 25.0f, cz * 100.0f - 100000.0f + 50.0f};
            drops::spawn(c, g_base, drop_item, 1, pos);
        }
        bag::Contents after;
        acting::leave(g_base, s, &after);
        if (broke) poll_items();
        NXLOG_I(kTag, "actions: %s break_part (%d,%d,%d) part=%u: %s (drop item 0x%x)",
                who(slot).c_str(), cx, cy, cz, part_id, broke ? "broken" : "remained", drop_item);
        return;
    }
    if (in.type == proto::IntentType::Place) {
        if (in.item < proto::kBagSlots) {
            const proto::BagSlot held = g_bags[slot]->slots[in.item];
            if (held.item && held.count) {
                const placing::ItemPlaces pl = placing::item_places(c, g_base, held.item);
                if (pl.kind == L::kItemKindBlock && pl.block != 0 && pl.block == in.block) {
                    place_block(c, slot, in.cell[0], in.cell[1], in.cell[2], static_cast<uint8_t>(in.item));
                    return;
                }
            }
        }
        // Terrain-transforming abilities (Water Gun, Leafage, Rototiller) write a block and/or upper state byte directly.
        const uint8_t upper = static_cast<uint8_t>(in.regs[5] & 0xffu);
        if (in.block != 0 || upper != 0) {
            uint16_t before = 0, after_cell = 0;
            uint8_t b2_before = 0, b2_after = 0;
            if (cells::read(w, in.cell[0], in.cell[1], in.cell[2], &before, &b2_before)) {
                acting::Scope s;
                std::string why;
                if (acting::enter(g_base, slot, *g_bags[slot], &s, &why)) {
                    const uint64_t sp = guest::scratch(c, 0x200), rec = sp + 0x40;
                    std::memset(reinterpret_cast<void*>(rec), 0, L::kPlaceRecordBytes);
                    guest::call_n<8>(c, g_base + L::kCellWriter,
                                     {w, static_cast<uint64_t>(static_cast<uint16_t>(in.cell[0])),
                                      static_cast<uint64_t>(static_cast<uint8_t>(in.cell[1])),
                                      static_cast<uint64_t>(static_cast<uint16_t>(in.cell[2])),
                                      in.block, upper, rec, 0}, sp);
                    cells::read(w, in.cell[0], in.cell[1], in.cell[2], &after_cell, &b2_after);
                    bag::Contents after;
                    acting::leave(g_base, s, &after);
                    NXLOG_I(kTag, "actions: %s ability cell_write (%d,%d,%d): 0x%04x(b2=%u) -> 0x%04x(b2=%u)",
                            who(slot).c_str(), in.cell[0], in.cell[1], in.cell[2], before, b2_before, after_cell, b2_after);
                }
            }
        }
        return;
    }
    if (in.type == proto::IntentType::AddPart) {
        uint16_t part_id = 0;
        std::memcpy(&part_id, in.part_rec, sizeof part_id);
        if (!part_id) return refuse(slot, in, "empty part id");
        const bool from_bag = in.item < proto::kBagSlots;
        if (from_bag) {
            const proto::BagSlot held = g_bags[slot]->slots[in.item];
            if (!held.item || !held.count) return refuse(slot, in, "empty slot");
            const placing::ItemPlaces pl = placing::item_places(c, g_base, held.item);
            if (pl.kind != L::kItemKindPart) return refuse(slot, in, "held item is not a placeable part");
            const uint32_t expected_item = placing::part_item(c, g_base, part_id);
            if (expected_item && expected_item != (held.item & items::kIdMask))
                return refuse(slot, in, "part id does not match held item");
        }
        acting::Scope s;
        std::string why;
        if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return refuse(slot, in, why);
        const uint64_t sp = guest::scratch(c, 0x300);
        const uint64_t rec = sp + 0x40;
        const uint64_t ok_out = sp + 0x80;
        const uint64_t desc = sp + 0x90;
        std::memcpy(reinterpret_cast<void*>(rec), in.part_rec, proto::kPartRec);
        guest::wr<uint8_t>(ok_out, 0);
        if (in.has_desc) std::memcpy(reinterpret_cast<void*>(desc), in.part_desc, proto::kPartDesc);
        const uint64_t r = guest::call_n<8>(c, g_base + L::kPartAdd, {w, rec, ok_out, in.has_desc ? desc : 0, 0, 0, 0, 0}, sp);
        const bool placed = (r & 1u) != 0;
        if (placed) {
            const uint64_t gs = guest::deref(g_base + L::kGameState);
            const uint64_t sched = (gs && guest::ok(gs + L::kContentsScheduler, 8)) ? guest::rd<uint64_t>(gs + L::kContentsScheduler) : 0;
            if (sched) {
                int16_t cx = 0, cy = 0, cz = 0;
                std::memcpy(&cx, in.part_rec + 2, 2);
                std::memcpy(&cy, in.part_rec + 4, 2);
                std::memcpy(&cz, in.part_rec + 6, 2);
                const uint8_t dir = in.part_rec[8];
                guest::call_n<6>(c, g_base + L::kPlacedNotice,
                                 {sched, part_id, static_cast<uint64_t>(static_cast<uint16_t>(cx)),
                                  static_cast<uint64_t>(static_cast<uint16_t>(cy)),
                                  static_cast<uint64_t>(static_cast<uint16_t>(cz)), dir},
                                 sp);
            }
        }
        bag::Contents after;
        acting::leave(g_base, s, &after);
        if (placed) {
            if (from_bag) {
                take_one(after, static_cast<int>(in.item));
                g_bags[slot] = after;
                emit_bag(slot, after, "place part");
            }
            NXLOG_I(kTag, "actions: %s %s id=%u (slot %u): placed (r=%llu ok_out=%u)", who(slot).c_str(),
                    from_bag ? "place_part" : "ability_part", part_id, in.item,
                    static_cast<unsigned long long>(r & 0xff), static_cast<unsigned>(guest::rd<uint8_t>(ok_out)));
        } else {
            NXLOG_I(kTag, "actions: %s %s id=%u (slot %u): refused by game (r=%llu ok_out=%u)", who(slot).c_str(),
                    from_bag ? "place_part" : "ability_part", part_id, in.item,
                    static_cast<unsigned long long>(r & 0xff), static_cast<unsigned>(guest::rd<uint8_t>(ok_out)));
        }
        return;
    }
    if (in.type == proto::IntentType::Pickup) {
        const uint64_t body = players::in_slot(g_base, slot);
        float pp[4] = {};
        if (!body || !players::position(body, pp)) return refuse(slot, in, "player body unavailable");
        bool found = false;
        float dist2 = 0.0f;
        for (const drops::Ground& g : drops::list(g_base)) {
            if (g.net != in.net) continue;
            const float dx = g.pos[0] - pp[0], dy = g.pos[1] - pp[1], dz = g.pos[2] - pp[2];
            dist2 = dx * dx + dy * dy + dz * dz;
            found = true;
            break;
        }
        if (!found) return refuse(slot, in, "ground item not present");
        if (dist2 > 700.0f * 700.0f) return refuse(slot, in, "ground item out of pickup range");
        pickup_drop(c, slot, in.net);
        return;
    }
    if (in.type == proto::IntentType::PickUpPart) {
        const uint64_t body = players::in_slot(g_base, slot);
        float pp[4] = {};
        if (!body || !players::position(body, pp)) return refuse(slot, in, "player body unavailable");
        const float cx = static_cast<float>(in.cell[0]) * 100.0f - 102400.0f + 50.0f;
        const float cy = static_cast<float>(in.cell[1]) * 100.0f + 50.0f;
        const float cz = static_cast<float>(in.cell[2]) * 100.0f - 102400.0f + 50.0f;
        const float dx = cx - pp[0], dy = cy - pp[1], dz = cz - pp[2];
        if (dx * dx + dy * dy + dz * dz > 700.0f * 700.0f) return refuse(slot, in, "placed part out of pickup range");
        if (!placing::part_at(g_base, in.cell[0], in.cell[1], in.cell[2], false)) return refuse(slot, in, "placed part not present");
        pickup_part(c, slot, in.cell[0], in.cell[1], in.cell[2], in.block != 0);
        return;
    }
    if (in.type == proto::IntentType::BreakDrop || in.type == proto::IntentType::Drop) {
        return refuse(slot, in, "legacy leaf-intent replay removed");
    }
    acting::Scope s;
    std::string why;
    if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return refuse(slot, in, "the acting scope could not be made: " + why);
    requests::check_in_scope(c, who(slot).c_str());   // P6c: general requests met by this player's bag
    bool menu_ok = true;
    std::string what, menu_why;
    switch (in.type) {
        case proto::IntentType::Buy:
        case proto::IntentType::Claim:
        case proto::IntentType::Container:   // P6a: the menu operations (pkp_world_menu_ops.h)
        case proto::IntentType::Craft:
        case proto::IntentType::StampExchange:
            menu_ok = menu_ops::run(c, g_base, slot, in, &what, &menu_why);
            break;
        case proto::IntentType::BuildKit:    // H6: building kits (pkp_world_building.h)
            menu_ok = building::run(c, g_base, slot, in, &what, &menu_why);
            break;
        case proto::IntentType::ActorHit: {
            const uint64_t gm = guest::deref(g_base + L::kGameState);
            const uint64_t hit_mgr = (gm && guest::ok(gm + L::kGmAbilityHitboxOff, 8)) ? guest::rd<uint64_t>(gm + L::kGmAbilityHitboxOff) : 0;
            const uint64_t attacker = players::in_slot(g_base, slot);
            const uint64_t target = residents::actor_of(g_base, in.chara);
            if (!hit_mgr || !attacker || !target || !guest::ok(attacker + L::kPlayerActorId + 2, 2) ||
                !guest::ok(target + L::kPlayerActorId + 2, 2)) {
                menu_ok = false;
                menu_why = "actor-hit target or attacker unavailable";
                break;
            }
            const uint64_t handler = hit_mgr + L::kAbilityHitHandlerOff;
            const uint64_t sp = guest::scratch(c, 0x100);
            const uint64_t rec_addr = sp + 0x40;
            std::memcpy(reinterpret_cast<void*>(rec_addr), in.hit_rec, sizeof in.hit_rec);
            guest::wr<uint16_t>(rec_addr + 0x18, guest::rd<uint16_t>(attacker + L::kPlayerActorId));
            guest::wr<uint16_t>(rec_addr + 0x1a, guest::rd<uint16_t>(target + L::kPlayerActorId));
            guest::wr<uint64_t>(sp + 0x00, static_cast<uint64_t>(in.flag));
            guest::wr<uint64_t>(sp + 0x08, rec_addr);
            guest::wr<uint64_t>(sp + 0x10, static_cast<uint64_t>(in.upper));
            guest::call_n<8>(c, g_base + L::kAbilityActorHit,
                             {handler, attacker, target, in.regs[3], in.regs[4], in.regs[5], in.regs[6], in.regs[7]}, sp);
            what = "actor-hit chara " + std::to_string(in.chara) + " ability " + std::to_string(in.regs[4]) + " react " +
                   std::to_string(in.regs[6]);
            break;
        }
        default:
            break;
    }
    bag::Contents after;
    acting::leave(g_base, s, &after);
    const bool changed = !(after.money == g_bags[slot]->money && after.slots == g_bags[slot]->slots);
    if (!menu_ok) {
        if (changed) {   // a refused operation that still moved the bag: the record follows the game
            NXLOG_W(kTag, "actions: refused intent %u %s still changed %s's bag: %s", in.seq, proto::intent_name(in.type), who(slot).c_str(),
                    bag_diff(*g_bags[slot], after).c_str());
            g_bags[slot] = after;
        }
        return refuse(slot, in, menu_why);
    }
    NXLOG_I(kTag, "actions: intent %u %s from %s ran (acting body 0x%llx%s): %s; bag %s", in.seq, proto::intent_name(in.type), who(slot).c_str(),
            static_cast<unsigned long long>(s.body), s.swapped ? ", swapped into PM slot 0" : ", the server's own", what.c_str(),
            changed ? ("changed: " + bag_diff(*g_bags[slot], after)).c_str() : "unchanged");
    if (!changed) return;
    g_bags[slot] = after;
    emit_bag(slot, after, std::string(proto::intent_name(in.type)) + " " + std::to_string(in.seq));
}

void tick_quests_for_players(::Ctx* c) {
    static unsigned next_slot = 1;
    unsigned chosen = 0;
    for (unsigned step = 0; step < players::kSlots - 1; ++step) {
        const unsigned cand = 1 + ((next_slot - 1 + step) % (players::kSlots - 1));
        if (g_bags[cand] && players::in_slot(g_base, cand)) {
            chosen = cand;
            next_slot = 1 + (cand % (players::kSlots - 1));
            break;
        }
    }
    if (!chosen) return;
    acting::Scope s;
    std::string why;
    if (!acting::enter(g_base, chosen, *g_bags[chosen], &s, &why)) return;
    requests::check_in_scope(c, who(chosen).c_str());
    const uint64_t gm = guest::deref(g_base + L::kGameState);
    if (gm && guest::ok(gm + L::kContentsScheduler, 8)) {
        const uint64_t sp = guest::scratch(c, 0x200);
        if (const uint64_t sched = guest::rd<uint64_t>(gm + L::kContentsScheduler)) {
            guest::call_nf<2, 1>(c, g_base + L::kContentsSchedulerTick, {sched, 0}, {0.0f}, nullptr, sp);
        }
        if (guest::ok(gm + L::kGmStoryGateOff, 8) && guest::rd<uint64_t>(gm + L::kGmStoryGateOff) != 0) {
            guest::call_nf<1, 1>(c, g_base + L::kStoryPumpTick, {gm + L::kGmStoryPumpOff}, {0.0f}, nullptr, sp);
        }
    }
    bag::Contents after;
    acting::leave(g_base, s, &after);
    if (!(after.money == g_bags[chosen]->money && after.slots == g_bags[chosen]->slots)) {
        g_bags[chosen] = after;
        emit_bag(chosen, after, "quest/contents update");
    }
}

void run_edit(::Ctx* c, const CellEdit& e) {
    const uint64_t w = cells::world(g_base);
    uint16_t before = 0, after = 0;
    uint8_t b2 = 0;
    if (!cells::read(w, e.x, e.y, e.z, &before, &b2)) {
        NXLOG_I(kTag, "actions: operator cell edit at (%d,%d,%d): the cell is not loaded on the server", e.x, e.y, e.z);
        return;
    }
    write_cell_plain(c, w, e.x, e.y, e.z, e.block);
    cells::read(w, e.x, e.y, e.z, &after, &b2);
    NXLOG_I(kTag, "actions: operator cell edit at (%d,%d,%d) block 0x%x through the cell writer: cell 0x%04x -> 0x%04x", e.x, e.y, e.z, e.block,
            before, after);
}

// The resident in front of the body (heading = atan2(x, z): ahead is (sin h, cos h)), turned to face it.
bool run_place(::Ctx* c, const Placement& p) {
    const uint64_t a = residents::actor_of(g_base, p.chara);
    const uint64_t body = players::in_slot(g_base, p.slot);
    float at[4] = {};
    if (!a || !players::position(body, at)) {
        NXLOG_I(kTag, "actions: operator places resident %u in front of slot %u: %s", p.chara, p.slot, !a ? "no such resident alive" : "no body there");
        return false;
    }
    const float h = p.heading;
    const uint64_t sp = guest::scratch(c);
    const float to[4] = {at[0] + kPlaceAhead * std::sin(h), at[1], at[2] + kPlaceAhead * std::cos(h), 1.f};
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), to, sizeof to);
    guest::call(c, guest::rd<uint64_t>(guest::rd<uint64_t>(a) + L::kActorSetPosition), a, sp + 0x10, 1, 0, 0, sp);
    const float face = h + 3.14159265f;
    guest::call_nf<1, 1>(c, guest::rd<uint64_t>(guest::rd<uint64_t>(a) + L::kActorSetHeading), {a}, {face}, nullptr, sp);
    if (p.frames) return true;   // held: placed again quietly
    float now[4] = {};
    std::memcpy(now, reinterpret_cast<const void*>(a + L::kPosition), sizeof now);
    NXLOG_I(kTag, "actions: operator placed resident %u (actor 0x%llx, id 0x%x) %.0f units ahead of slot %u's body at %.0f %.0f %.0f heading %.2f: "
                  "now at %.0f %.0f %.0f; held there %u frames",
            p.chara, static_cast<unsigned long long>(a), guest::rd<uint16_t>(a + L::kPlayerActorId), kPlaceAhead, p.slot, at[0], at[1], at[2], h,
            now[0], now[1], now[2], kPlaceHoldFrames);
    return true;
}

void run_gift(::Ctx* c, const Gift& g) {
    if (!g_bags[g.slot]) {
        NXLOG_I(kTag, "actions: operator gift of item 0x%x x%u to slot %u: no player with a bag there", g.item, g.count, g.slot);
        return;
    }
    bag::Contents b = *g_bags[g.slot];
    int at = bag::find(b.slots, g.item);
    if (at >= 0 && b.slots[at].count + g.count > 255) at = -1;
    if (at < 0) {
        for (size_t i = 0; i < b.slots.size(); ++i)
            if (!b.slots[i].count) {
                at = static_cast<int>(i);
                break;
            }
        if (at < 0) {
            NXLOG_I(kTag, "actions: operator gift of item 0x%x x%u to %s: its bag is full", g.item, g.count, who(g.slot).c_str());
            return;
        }
        b.slots[at].item = (b.slots[at].item & 0x80000000u) | g.item;
        b.slots[at].count = 0;
    }
    b.slots[at].count = static_cast<uint8_t>(b.slots[at].count + g.count);
    NXLOG_I(kTag, "actions: operator gift: item 0x%x x%u into %s's bag slot %d (now x%u)", g.item, g.count, who(g.slot).c_str(), at, b.slots[at].count);
    g_bags[g.slot] = b;
    emit_bag(g.slot, b, "operator gift");
    log_bag_kinds(c, g.slot, b);   // what the gift places (a part's id for the rig's placepart)
}

}  // namespace

void give(unsigned slot, uint32_t item, uint8_t count) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_gifts_in.push_back({slot, item, count});
}

void edit_cell(int x, int y, int z, uint16_t block) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_edits_in.push_back({x, y, z, block});
}

void place_resident(uint32_t chara, unsigned slot, float heading) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_places_in.push_back({chara, slot, heading});
}

uint32_t record_version(unsigned slot) { return slot < players::kSlots ? g_version[slot].load(std::memory_order_relaxed) : 0; }

bool act(::Ctx* c, unsigned slot, unsigned into, const char* what, const std::function<void()>& fn, std::string* why) {
    (void)c;
    if (g_acting) {
        fn();
        return true;
    }
    if (slot >= players::kSlots || !g_bags[slot]) {
        *why = "the player has no bag here (not seated or its record not loaded)";
        return false;
    }
    acting::Scope s;
    if (!acting::enter(g_base, slot, *g_bags[slot], &s, why, into)) return false;
    g_acting = true;
    requests::check_in_scope(c, who(slot).c_str());   // P6c: a talk tick sees the general requests as this player's bag meets them
    fn();
    g_acting = false;
    bag::Contents after;
    acting::leave(g_base, s, &after);
    if (after.money == g_bags[slot]->money && after.slots == g_bags[slot]->slots) return true;
    NXLOG_I(kTag, "actions: %s in %s's scope (body 0x%llx in PM slot %u) changed its bag: %s", what, who(slot).c_str(),
            static_cast<unsigned long long>(s.body), into, bag_diff(*g_bags[slot], after).c_str());
    g_bags[slot] = after;
    emit_bag(slot, after, what);
    return true;
}

void start(uint64_t base) {
    g_base = base;
    NXLOG_I(kTag, "actions: up (intents run in the acting scope; ground items read every %d frames)", kItemFrames);
}

void stop() {
    std::lock_guard<std::mutex> lk(g_mu);
    NXLOG_I(kTag, "actions: stop: %llu intents run, %llu refused", static_cast<unsigned long long>(g_intents),
            static_cast<unsigned long long>(g_refused));
    g_in.clear();
    g_out = Out{};
    g_out_any = false;
    g_items_alive.clear();
    g_base = 0;
}

void seat(unsigned pm_slot, const std::string& who_, bool has_bag, const bag::Contents& b) {
    if (pm_slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_seat_in[pm_slot] = {who_, true, has_bag, b};
    g_unseat_in[pm_slot] = false;
}

void unseat(unsigned pm_slot) {
    if (pm_slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_unseat_in[pm_slot] = true;
    g_seat_in[pm_slot].pending = false;
}

void push(unsigned pm_slot, const proto::Intent& in) {
    if (pm_slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_in.push_back({pm_slot, in});
}

bool take(Out* out) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_out_any) return false;
    *out = std::move(g_out);
    g_out = Out{};
    g_out_any = false;
    return true;
}

std::vector<proto::EntitySpawn> current_items() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<proto::EntitySpawn> v;
    for (const auto& [k, s] : g_items_alive) v.push_back(s);
    return v;
}

void game_frame(::Ctx* c, bool stage_up) {
    if (!g_base) return;
    std::deque<Queued> work;
    std::vector<CellEdit> edits;
    std::vector<Placement> places;
    std::vector<Gift> gifts;
    std::array<Seat, players::kSlots> seats{};
    std::array<bool, players::kSlots> unseats{};
    {
        std::lock_guard<std::mutex> lk(g_mu);
        seats = g_seat_in;
        unseats = g_unseat_in;
        for (Seat& s : g_seat_in) s.pending = false;
        g_unseat_in = {};
        if (stage_up) {
            work.swap(g_in);
            edits.swap(g_edits_in);
            places.swap(g_places_in);
            gifts.swap(g_gifts_in);
        }
    }
    for (unsigned i = 0; i < players::kSlots; ++i) {
        if (unseats[i]) {
            NXLOG_I(kTag, "actions: %s unseated: its bag is no longer kept here (%s)", who(i).c_str(),
                    g_bags[i] ? bag_line(*g_bags[i]).c_str() : "none");
            g_bags[i].reset();
        }
        if (!seats[i].pending) continue;
        g_who[i] = seats[i].who;
        if (seats[i].has_bag) {
            g_bags[i] = seats[i].bag;
            NXLOG_I(kTag, "actions: %s seated with the bag of its record (%s)", who(i).c_str(), bag_line(seats[i].bag).c_str());
        } else {
            bag::Contents starter;
            if (bag::read(g_base, &starter)) {
                g_bags[i] = starter;
                NXLOG_I(kTag, "actions: %s has no bag record yet: it starts with a copy of the world's own bag (%s)", who(i).c_str(),
                        bag_line(starter).c_str());
                emit_bag(i, starter, "starter bag (a copy of the world's own)");
            } else {   // the save root is not up yet: asked again next frame
                std::lock_guard<std::mutex> lk(g_mu);
                if (!g_seat_in[i].pending && !g_unseat_in[i]) g_seat_in[i] = seats[i];
                continue;
            }
        }
        log_bag_kinds(c, i, *g_bags[i]);
    }
    if (!stage_up) return;
    ++g_frames;
    for (const Queued& q : work) run(c, q);
    for (const CellEdit& e : edits) run_edit(c, e);
    for (const Gift& g : gifts) run_gift(c, g);
    for (const Placement& p : places) {
        for (auto it = g_held.begin(); it != g_held.end();) it = it->chara == p.chara ? g_held.erase(it) : it + 1;
        if (run_place(c, p)) g_held.push_back(p);
    }
    for (auto it = g_held.begin(); it != g_held.end();) {
        // A talk's resident walks off while the player turns and presses (P5a: A ~4.5 s after the placement): it stays put a while.
        if (++it->frames >= kPlaceHoldFrames || !run_place(c, *it)) {
            if (it->frames >= kPlaceHoldFrames) NXLOG_I(kTag, "actions: resident %u is no longer held in front of slot %u", it->chara, it->slot);
            it = g_held.erase(it);
        } else ++it;
    }
    if (g_frames % kItemFrames == 0) poll_items();
    if (g_frames % menu_ops::kResetFrames == 0) menu_ops::reset_check(g_base);
    if (g_frames % 6 == 0) tick_quests_for_players(c);
}

bool bag_of(unsigned slot, bag::Contents* out) {
    if (slot >= players::kSlots || !g_bags[slot]) return false;
    *out = *g_bags[slot];
    return true;
}

bool commit_bag(unsigned slot, const bag::Contents& b, const char* why) {
    if (slot >= players::kSlots || !g_bags[slot]) return false;
    *g_bags[slot] = b;
    emit_bag(slot, b, why ? why : "server commit");
    return true;
}

bool break_block(::Ctx* c, unsigned slot, int cx, int cy, int cz) {
    if (!g_base || slot >= players::kSlots || !g_bags[slot]) return false;
    const uint64_t w = cells::world(g_base);
    uint16_t before = 0, after_cell = 0;
    uint8_t b2 = 0;
    if (!w || !cells::read(w, cx, cy, cz, &before, &b2) || (before & 0x7ffu) == 0) return false;
    const uint32_t drop_item = block_drop_item(c, before);
    acting::Scope s;
    std::string why;
    if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return false;
    write_cell_plain(c, w, cx, cy, cz, 0);
    cells::read(w, cx, cy, cz, &after_cell, &b2);
    const bool broke = (after_cell & 0x7ffu) == 0 && (before & 0x7ffu) != 0;
    if (broke && drop_item) {
        const float pos[3] = {cx * 100.0f - 100000.0f + 50.0f, cy * 100.0f + 25.0f, cz * 100.0f - 100000.0f + 50.0f};
        drops::spawn(c, g_base, drop_item, 1, pos);
    }
    bag::Contents after;
    acting::leave(g_base, s, &after);
    if (broke) poll_items();
    NXLOG_I(kTag, "actions: %s break_block (%d,%d,%d): 0x%04x -> 0x%04x (drop item 0x%x)",
            who(slot).c_str(), cx, cy, cz, before, after_cell, drop_item);
    return broke;
}

bool pickup_drop(::Ctx* c, unsigned slot, uint16_t net) {
    if (!g_base || slot >= players::kSlots || !g_bags[slot]) return false;
    const uint64_t e = drops::entry_of(g_base, net);
    if (!e) return false;
    acting::Scope s;
    std::string why;
    if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return false;
    const uint64_t sp = guest::scratch(c, 0x400);
    guest::call(c, g_base + L::kDropPickup, drops::manager(g_base), e, s.body, 0, 0, sp);
    bag::Contents after;
    acting::leave(g_base, s, &after);
    const bool taken = drops::entry_of(g_base, net) == 0;
    if (taken) poll_items();
    if (!(after.money == g_bags[slot]->money && after.slots == g_bags[slot]->slots)) {
        g_bags[slot] = after;
        emit_bag(slot, after, "pickup drop");
    }
    NXLOG_I(kTag, "actions: %s pickup_drop net=%u: %s", who(slot).c_str(), net, taken ? "taken" : "remained");
    return taken;
}

bool pickup_part(::Ctx* c, unsigned slot, int cx, int cy, int cz, bool auto_inhale) {
    if (!g_base || slot >= players::kSlots || !g_bags[slot]) return false;
    const uint64_t prec = placing::part_at(g_base, cx, cy, cz, true);
    if (!prec) return false;
    acting::Scope s;
    std::string why;
    if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return false;
    const uint64_t sp = guest::scratch(c, 0x400);
    const uint64_t fn = auto_inhale ? L::kPartAutoPickUp : L::kPartPickUp;
    const uint64_t r = guest::call(c, g_base + fn, prec, 0, 0, 0, 0, sp);
    bag::Contents after;
    acting::leave(g_base, s, &after);
    const bool bag_changed = !(after.money == g_bags[slot]->money && after.slots == g_bags[slot]->slots);
    if (bag_changed) {
        g_bags[slot] = after;
        emit_bag(slot, after, auto_inhale ? "inhale part" : "pickup part");
    }
    const bool ok = auto_inhale ? (bag_changed || placing::part_at(g_base, cx, cy, cz, true) == 0) : ((r & 1u) != 0);
    NXLOG_I(kTag, "actions: %s %s (%d,%d,%d): ok=%d", who(slot).c_str(),
            auto_inhale ? "inhale_part" : "pickup_part", cx, cy, cz, ok ? 1 : 0);
    return ok;
}

bool place_block(::Ctx* c, unsigned slot, int cx, int cy, int cz, uint8_t bar_slot) {
    if (!g_base || slot >= players::kSlots || !g_bags[slot] || bar_slot >= g_bags[slot]->slots.size()) return false;
    const proto::BagSlot held = g_bags[slot]->slots[bar_slot];
    if (!held.item || !held.count) return false;
    const placing::ItemPlaces pl = placing::item_places(c, g_base, held.item);
    if (pl.kind != L::kItemKindBlock || pl.block == 0) return false;
    const uint64_t w = cells::world(g_base);
    uint16_t before = 0, after_cell = 0;
    uint8_t b2 = 0;
    if (!w || !cells::read(w, cx, cy, cz, &before, &b2)) return false;
    acting::Scope s;
    std::string why;
    if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return false;
    write_cell_plain(c, w, cx, cy, cz, pl.block);
    cells::read(w, cx, cy, cz, &after_cell, &b2);
    bag::Contents after;
    acting::leave(g_base, s, &after);
    const bool placed = (after_cell & 0x7ffu) == (pl.block & 0x7ffu) && (before & 0x7ffu) != (pl.block & 0x7ffu);
    if (placed) {
        take_one(after, static_cast<int>(bar_slot));
        g_bags[slot] = after;
        emit_bag(slot, after, "place block");
    }
    NXLOG_I(kTag, "actions: %s place_block (%d,%d,%d) block 0x%x from bar %u: %s (0x%04x -> 0x%04x)",
            who(slot).c_str(), cx, cy, cz, pl.block, bar_slot, placed ? "placed" : "failed", before, after_cell);
    return placed;
}

bool drop_held(::Ctx* c, unsigned slot, uint8_t bar_slot, uint8_t count) {
    if (!g_base || slot >= players::kSlots || !g_bags[slot] || bar_slot >= proto::kBagSlots || !count) return false;
    const proto::BagSlot held = g_bags[slot]->slots[bar_slot];
    if (!held.item || !held.count) return false;
    acting::Scope s;
    std::string why;
    if (!acting::enter(g_base, slot, *g_bags[slot], &s, &why)) return false;
    const uint64_t root = guest::deref(g_base + L::kSaveRoot);
    const bool cur_ok = root && guest::ok(root + L::kSelectedSlot, 2);
    const uint16_t own_cursor = cur_ok ? guest::rd<uint16_t>(root + L::kSelectedSlot) : 0;
    if (cur_ok) guest::wr<uint16_t>(root + L::kSelectedSlot, bar_slot);
    const uint64_t sp = guest::scratch(c, 0x400);
    const uint64_t r = cur_ok ? guest::call(c, g_base + L::kBagDrop, s.body, count, 0, 0, 0, sp) : 0;
    if (cur_ok) guest::wr<uint16_t>(root + L::kSelectedSlot, own_cursor);
    bag::Contents after;
    acting::leave(g_base, s, &after);
    const bool dropped = (r & 1u) != 0;
    if (dropped) poll_items();
    if (!(after.money == g_bags[slot]->money && after.slots == g_bags[slot]->slots)) {
        g_bags[slot] = after;
        emit_bag(slot, after, "drop held");
    }
    NXLOG_I(kTag, "actions: %s drop_held bar=%u x%u: %s", who(slot).c_str(), bar_slot, count, dropped ? "dropped" : "not dropped");
    return dropped;
}

}  // namespace nxrt::games::pkp::world::server::actions
