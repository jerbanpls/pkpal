// SPDX-License-Identifier: GPL-3.0-or-later
// World client: the server's world changes on this client (pkp_world_apply.h).
#include "world/client/pkp_world_apply.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <unordered_map>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "ui/pkp_screens.h"
#include "world/shared/pkp_world_bag.h"
#include "world/shared/pkp_world_cells.h"
#include "world/shared/pkp_world_drops.h"

namespace nxrt::games::pkp::world::client::apply {
namespace {

using proto::kTag;
namespace L = layout;

struct ItemIn {
    bool spawn = false;
    uint16_t net = 0;
    proto::ItemLook look;
};

uint64_t g_base = 0;
// shared (g_mu)
std::mutex g_mu;
std::vector<proto::CellRow> g_cells_in;
std::vector<ItemIn> g_items_in;
std::vector<proto::Photo> g_photos_in;
bool g_record_in = false;
proto::PlayerRecord g_record;
bool g_clear_items = false;   // P7: an area travel began: the ground item map goes at the stage change
// game thread
std::map<uint16_t, uint64_t> g_net_entry;   // server net slot -> client entry
bool g_have_bag = false;
bag::Contents g_server_bag;
uint32_t g_server_version = 0;
uint64_t g_cells_done = 0, g_cells_same = 0, g_cells_missing = 0;

void apply_cells(::Ctx* c, const std::vector<proto::CellRow>& rows) {
    const uint64_t w = cells::world(g_base);
    for (const proto::CellRow& r : rows) {
        uint16_t before = 0, after = 0;
        uint8_t b2 = 0, b2_after = 0;
        if (!cells::read(w, r.x(), r.y(), r.z(), &before, &b2)) {
            ++g_cells_missing;
            NXLOG_W(kTag, "apply: cell (%d,%d,%d) is not loaded here: the server's record (flags %u, %zu bytes) not applied", r.x(), r.y(), r.z(),
                    r.flags, r.bytes.size());
            continue;
        }
        // The record's +8 u16 block, +0xa u16 the anchored part (0: none), +0xc upper bits (pkp_world_cells.h).
        const uint16_t sblock = r.bytes.size() >= 0xe ? static_cast<uint16_t>(r.bytes[8] | (r.bytes[9] << 8)) : 0;
        const uint16_t spart = r.bytes.size() >= 0xe ? static_cast<uint16_t>(r.bytes[0xa] | (r.bytes[0xb] << 8)) : 0;
        cells::apply(c, g_base, r.word, r.flags, r.bytes, &after);
        cells::read(w, r.x(), r.y(), r.z(), &after, &b2_after);
        const bool same = after == before && b2 == b2_after;
        if (same) ++g_cells_same;
        else ++g_cells_done;
        if (same && g_cells_same > 64 && g_cells_same % 500) continue;   // a joiner's replay is mostly cells it already has
        NXLOG_I(kTag, "apply: cell (%d,%d,%d) 0x%04x b2 %02x, server block 0x%x part 0x%x (flags %u): now 0x%04x b2 %02x%s", r.x(), r.y(), r.z(),
                before, b2, sblock, spart, r.flags, after, b2_after,
                (r.flags & cells::kFlagRecord) && (after & 0x7ff) != (sblock & 0x7ff) ? " (block DIFFERS from the server)" : "");
    }
}

uint64_t adopt(const proto::ItemLook& l) {
    for (const drops::Ground& g : drops::list(g_base)) {
        if ((g.item & 0x7fffffff) != (l.item & 0x7fffffff) || g.count != l.count) continue;
        const float dx = g.pos[0] - l.pos[0], dy = g.pos[1] - l.pos[1], dz = g.pos[2] - l.pos[2];
        if (dx * dx + dy * dy + dz * dz > kAdoptUnits * kAdoptUnits) continue;
        bool taken = false;
        for (const auto& [n, e] : g_net_entry) taken |= e == g.entry;
        if (!taken) return g.entry;
    }
    return 0;
}

void apply_items(::Ctx* c, const std::vector<ItemIn>& in) {
    for (const ItemIn& i : in) {
        auto it = g_net_entry.find(i.net);
        if (!i.spawn) {
            if (it == g_net_entry.end()) {
                NXLOG_I(kTag, "apply: ground item %u despawn: this client has no entry for it", i.net);
                continue;
            }
            const int still = drops::net_of(g_base, it->second);
            drops::remove(c, g_base, it->second);
            NXLOG_I(kTag, "apply: ground item %u removed (client entry 0x%llx, its slot %d)", i.net, static_cast<unsigned long long>(it->second), still);
            g_net_entry.erase(it);
            continue;
        }
        if (it != g_net_entry.end()) {   // the slot holds another item now: the old one goes first
            drops::remove(c, g_base, it->second);
            g_net_entry.erase(it);
        }
        uint64_t e = adopt(i.look);
        const char* how = "adopted (this client's world already had it)";
        if (!e) {
            e = drops::spawn(c, g_base, i.look.item, i.look.count, i.look.pos);
            how = e ? "spawned" : "NOT made (the game's spawn gave no entry)";
        }
        if (e) g_net_entry[i.net] = e;
        NXLOG_I(kTag, "apply: ground item %u (item 0x%x x%u at %.0f %.0f %.0f) %s: client entry 0x%llx", i.net, i.look.item, i.look.count,
                i.look.pos[0], i.look.pos[1], i.look.pos[2], how, static_cast<unsigned long long>(e));
    }
}

void notify_bag_gains(::Ctx* c, const std::vector<proto::BagSlot>& before, const std::vector<proto::BagSlot>& after) {
    if (!g_base) return;
    std::unordered_map<uint16_t, uint32_t> prev_counts;
    std::unordered_map<uint16_t, uint32_t> next_counts;
    for (const proto::BagSlot& s : before) {
        const uint16_t id = static_cast<uint16_t>(s.item & items::kIdMask);
        if (id && s.count) prev_counts[id] += s.count;
    }
    for (const proto::BagSlot& s : after) {
        const uint16_t id = static_cast<uint16_t>(s.item & items::kIdMask);
        if (id && s.count) next_counts[id] += s.count;
    }
    for (const auto& [id, cur] : next_counts) {
        const auto it = prev_counts.find(id);
        const uint32_t old = it != prev_counts.end() ? it->second : 0;
        if (cur > old) {
            const uint16_t delta = static_cast<uint16_t>(std::min<uint32_t>(cur - old, 999u));
            guest::call(c, g_base + L::kPickupToast, 0, id, delta, 0);
        }
    }
}

void write_record(::Ctx* c, const proto::PlayerRecord& r, const char* why) {
    bag::Contents b;
    b.money = r.money;
    b.slots = r.bag;
    if (!bag::write(g_base, b)) {
        NXLOG_W(kTag, "apply: the bag record (%s) could not be written (%zu slots, save root %s)", why, r.bag.size(),
                guest::deref(g_base + L::kSaveRoot) ? "up" : "not up");
        return;
    }
    guest::call(c, g_base + L::kItemBarRefresh, 0, 0, 0);
    const screens::Top top = screens::top(g_base, 0);
    if (top.kind == screens::Kind::Bag && top.screen) {
        guest::call(c, g_base + L::kContainerScreenRefresh, top.screen);
    }
    NXLOG_I(kTag, "apply: bag record written (%s): %d stacks, money %u; item bar refreshed%s", why, bag::used(r.bag), r.money,
            (top.kind == screens::Kind::Bag && top.screen) ? " + 0x8d grid refreshed" : "");
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    NXLOG_I(kTag, "apply: up (server cells, ground items and this player's bag record are applied on the game thread)");
}

void stop() {
    std::lock_guard<std::mutex> lk(g_mu);
    NXLOG_I(kTag, "apply: stop: %llu cells applied, %llu already equal, %llu not loaded; %zu ground items mapped",
            static_cast<unsigned long long>(g_cells_done), static_cast<unsigned long long>(g_cells_same),
            static_cast<unsigned long long>(g_cells_missing), g_net_entry.size());
    g_cells_in.clear();
    g_items_in.clear();
    g_record_in = false;
    g_net_entry.clear();
    g_have_bag = false;
    g_base = 0;
}

void on_cells(const proto::CellDelta& d) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_cells_in.insert(g_cells_in.end(), d.rows.begin(), d.rows.end());
}

void on_item_spawn(const proto::EntitySpawn& s) {
    ItemIn i;
    i.spawn = true;
    i.net = s.key;
    if (!proto::decode_look(s.look, &i.look)) {
        NXLOG_W(kTag, "apply: ground item %u spawn with a look of %zu bytes: dropped", s.key, s.look.size());
        return;
    }
    std::lock_guard<std::mutex> lk(g_mu);
    g_items_in.push_back(i);
}

void on_item_despawn(uint16_t net) {
    ItemIn i;
    i.net = net;
    std::lock_guard<std::mutex> lk(g_mu);
    g_items_in.push_back(i);
}

void on_record(const proto::PlayerRecord& r) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_record = r;
    g_record_in = true;
}

void on_photo(proto::Photo p) {
    if (p.type != proto::PhotoType::PlaceSlot || p.image.empty() || p.subject_or_slot >= layout::kPhotoSlotCount) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_photos_in.push_back(std::move(p));
}

void on_travel() {
    std::lock_guard<std::mutex> lk(g_mu);
    NXLOG_I(kTag, "apply: area travel: %zu queued cells and %zu queued ground item changes of the old area dropped; ground item map cleared at "
                  "the stage change", g_cells_in.size(), g_items_in.size());
    g_cells_in.clear();
    g_items_in.clear();
    g_photos_in.clear();
    g_clear_items = true;
}

void game_frame(::Ctx* c, bool stage_up, bool logic_off) {
    if (!g_base) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_clear_items && !stage_up) {   // the area load removed every ground item entry: the old area's map would name freed ones
            NXLOG_I(kTag, "apply: the stage is down: %zu ground item entries of the old area forgotten", g_net_entry.size());
            g_net_entry.clear();
            g_clear_items = false;
        }
    }
    if (!stage_up || !logic_off) return;   // applied once the client's own logic is off (the replica's rule)
    std::vector<proto::CellRow> cells_in;
    std::vector<ItemIn> items_in;
    std::vector<proto::Photo> photos_in;
    bool rec = false;
    proto::PlayerRecord r;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cells_in.swap(g_cells_in);
        items_in.swap(g_items_in);
        photos_in.swap(g_photos_in);
        if (g_record_in) {
            r = g_record;
            rec = true;
            g_record_in = false;
        }
    }
    if (!cells_in.empty()) apply_cells(c, cells_in);
    if (!items_in.empty()) apply_items(c, items_in);
    if (!photos_in.empty()) {
        const uint64_t root = guest::deref(g_base + layout::kSaveRoot);
        if (root) {
            const uint64_t mgr = root + layout::kPhotoSlots;
            const uint64_t buf = guest::ok(mgr + layout::kPhotoSlotBuf, 8) ? guest::rd<uint64_t>(mgr + layout::kPhotoSlotBuf) : 0;
            if (buf) {
                for (const proto::Photo& ph : photos_in) {
                    const uint32_t slot = ph.subject_or_slot;
                    const size_t sz = std::min<size_t>(ph.image.size(), 0x6400);
                    const uint64_t dst = buf + uint64_t{slot} * 0x6400;
                    if (guest::ok(dst, sz) && guest::ok(mgr + layout::kPhotoSlotSizes + uint64_t{slot} * 8, 8) &&
                        guest::ok(mgr + layout::kPhotoSlotValid + slot, 1)) {
                        std::memcpy(reinterpret_cast<void*>(dst), ph.image.data(), sz);
                        guest::wr<uint64_t>(mgr + layout::kPhotoSlotSizes + uint64_t{slot} * 8, sz);
                        guest::wr<uint8_t>(mgr + layout::kPhotoSlotValid + slot, 1);
                    }
                }
            }
        }
    }
    if (rec) {
        if (r.bag.size() != proto::kBagSlots) {
            NXLOG_W(kTag, "apply: a bag record of %zu slots (not %zu): dropped", r.bag.size(), proto::kBagSlots);
        } else {
            const bool had_bag = g_have_bag;
            const std::vector<proto::BagSlot> prev_slots = had_bag ? g_server_bag.slots : std::vector<proto::BagSlot>{};
            g_server_bag.money = r.money;
            g_server_bag.slots = r.bag;
            g_server_version = r.version;
            g_have_bag = true;
            write_record(c, r, "from the server");
            if (had_bag) notify_bag_gains(c, prev_slots, r.bag);
        }
    }
}

int net_of(uint64_t client_entry) {
    for (const auto& [n, e] : g_net_entry)
        if (e == client_entry) return n;
    return -1;
}

bool server_bag(std::vector<proto::BagSlot>* out, uint32_t* version) {
    if (!g_have_bag) return false;
    *out = g_server_bag.slots;
    if (version) *version = g_server_version;
    return true;
}

bool server_money(uint32_t* out) {
    if (!g_have_bag) return false;
    *out = g_server_bag.money;
    return true;
}

}  // namespace nxrt::games::pkp::world::client::apply
