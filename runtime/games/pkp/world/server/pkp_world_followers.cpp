// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the creatures that follow players (pkp_world_followers.h).
#include "world/server/pkp_world_followers.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_files.h"
#include "nxrt/file_write.h"
#include "nxrt/log.h"
#include "nxrt/text.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_acting.h"
#include "world/server/pkp_world_actions.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::server::followers {
namespace {

using proto::kTag;
namespace L = layout;
constexpr const char* kFormat = "# recompia world followers 1";
constexpr unsigned kSlots = players::kSlots;
constexpr double kFollowLogSeconds = 5.0;   // a follower's distance line, per follower
constexpr float kNearLeader = 1200.0f;      // a restored follower farther than this from its player is set beside them

struct Seat {
    std::string uuid, who;
    bool held = false;   // dropped, the slot waits for a rejoin: its followers are let go and not restored
};
struct Live {             // one resident that follows someone, as the last watch saw it
    uint16_t npc = 0;     // its actor id (this process's)
    uint16_t leader = 0;  // its party block's leader id
    uint16_t data = 0;    // its data id (what the spawn and the carry key by)
    uint32_t chara = 0;
    uint8_t row = 0;      // its follow row byte kFollowRowOn
};
struct Order {            // console / session work for the game thread
    enum Kind : uint8_t { Follow, Unfollow, Toggle, Release } kind = Follow;
    unsigned slot = 0;
    uint32_t chara = 0;
    std::string why;
};

uint64_t g_base = 0;
std::mutex g_mu;
// shared (g_mu)
std::array<Seat, kSlots> g_seats;
std::vector<Order> g_orders;
std::map<std::string, std::set<uint16_t>> g_record;   // UUID -> data ids that follow that player
bool g_record_dirty = false;
std::vector<std::string> g_status;
// game thread
unsigned g_frames = 0;
bool g_up = false;
double g_up_s = 0;
std::map<uint16_t, Live> g_live;                       // data id -> what the last watch saw
std::map<uint16_t, double> g_logged_s;                 // data id -> its last distance line
std::map<std::string, unsigned> g_tries;               // "uuid:data" -> restore tries
std::vector<uint16_t> g_carry;                         // data ids taken at the stage down, written into the carry at the stage up
int g_ours = 0;                                        // > 0 inside our own invite / leave calls

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

uint64_t pm() { return guest::deref(g_base + L::kPlayerManager); }
uint64_t pg() { return guest::deref(g_base + L::kPartyManager); }

bool valid_actor_id(uint16_t id, unsigned kind) { return !(id & 0x800) && (id >> 12) == kind; }
// A player's actor id names its member index (0x1000 | member + 1); on the server the member index is the PM slot.
int slot_of_leader(uint16_t id) { return valid_actor_id(id, 1) && (id & 0xff) >= 1 && (id & 0xff) <= kSlots ? (id & 0xff) - 1 : -1; }

uint64_t vcall(::Ctx* c, uint64_t obj, uint64_t slot) { return guest::call(c, guest::rd<uint64_t>(guest::rd<uint64_t>(obj) + slot), obj); }
// The resident's part (vt+kActorIsResident, then vt+kFollowPart), 0 for anything else.
uint64_t part_of(::Ctx* c, uint64_t a) {
    if (!a || !guest::ok(a, 8) || !(vcall(c, a, L::kActorIsResident) & 1)) return 0;
    const uint64_t p = vcall(c, a, L::kFollowPart);
    return guest::ok(p + L::kFollowBlock, 0x20) ? p : 0;
}
uint64_t row_of(uint64_t part) {
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    uint32_t idx = guest::rd<uint32_t>(part + L::kFollowBlock + L::kFollowSaveIndex);
    if (idx >= L::kFollowRowCount) idx = 0;
    return r ? r + L::kFollowRows + idx * L::kFollowRowSize : 0;
}

std::string record_path() { return save_files::u8(save_files::save_dir() / "world-server" / "followers.txt"); }

void load_record() {
    const std::string p = record_path();
    std::ifstream f(p);
    if (!f) {
        NXLOG_I(kTag, "followers: no record at %s yet: nobody has a follower", p.c_str());
        return;
    }
    std::string line;
    size_t n = 0;
    std::lock_guard<std::mutex> lk(g_mu);
    while (std::getline(f, line)) {
        line = text::trim(line);
        if (line.empty() || line[0] == '#') continue;
        std::istringstream is(line);
        std::string uuid, ids;
        is >> uuid >> ids;
        for (char& ch : ids)
            if (ch == ',') ch = ' ';
        std::istringstream list(ids);
        for (std::string s; list >> s;) {
            const unsigned v = static_cast<unsigned>(std::strtoul(s.c_str(), nullptr, 10));
            if (v && v < 0x400) {
                g_record[uuid].insert(static_cast<uint16_t>(v));
                ++n;
            }
        }
    }
    NXLOG_I(kTag, "followers: record loaded from %s: %zu followers of %zu players", p.c_str(), n, g_record.size());
}

// Under g_mu.
void flush_record_locked(const char* why) {
    if (!g_record_dirty) return;
    std::ostringstream o;
    o << kFormat << "\n";
    for (const auto& [uuid, ids] : g_record) {
        if (ids.empty()) continue;
        o << uuid << " ";
        bool first = true;
        for (uint16_t d : ids) {
            o << (first ? "" : ",") << d;
            first = false;
        }
        o << "\n";
    }
    std::string err;
    if (!write_file_atomic(record_path(), o.str(), &err)) NXLOG_W(kTag, "followers: record not written (%s): %s", why, err.c_str());
    else NXLOG_I(kTag, "followers: record written (%s)", why);
    g_record_dirty = false;
}

std::string uuid_short(const std::string& u) { return u.size() > 8 ? u.substr(0, 8) : u; }

// The game's leave for a creature (0x2a1dc0(0, &npc, 0, 1): whoever leads it lets it go; w3 1 skips the "still in range" test).
// Offline the leave, like the invite, takes only this process's own player as the leader (run f1: a leave naming slot 1's body left
// the creature led, row byte on), so a creature led by another body is first handed to the server's own player in its block.
void leave_npc(::Ctx* c, uint16_t npc, const char* why) {
    const uint64_t a = residents::actor_by_id(g_base, npc), p = a ? part_of(c, a) : 0, own = players::in_slot(g_base, 0);
    const uint64_t blk = p ? p + L::kFollowBlock : 0;
    const uint16_t before = blk ? guest::rd<uint16_t>(blk + L::kFollowLeader) : 0;
    if (blk && own) guest::wr<uint16_t>(blk + L::kFollowLeader, guest::rd<uint16_t>(own + L::kPlayerActorId));
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint16_t>(sp + 0x10, npc);
    ++g_ours;
    guest::call(c, g_base + L::kFollowLeaveNpc, 0, sp + 0x10, 0, 1, 0, sp);
    --g_ours;
    const uint64_t row = p ? row_of(p) : 0;
    NXLOG_I(kTag, "followers: creature 0x%x let go (%s): leader id 0x%x -> 0x%x, follow row byte %u", npc, why, before,
            blk ? guest::rd<uint16_t>(blk + L::kFollowLeader) : 0, row ? guest::rd<uint8_t>(row + L::kFollowRowOn) : 0xff);
}

// The creature `a` follows the player in `slot`. The game's invite runs with the server's own player as the leader (offline the
// invite takes only this process's own player, 0x658fc0, and writes no leader id), so it is in the party with its follow row on; then
// its party block names the player's body as its leader, which its follow walk reads (run f1: it walked after slot 1's body along a
// 5000-unit line, away from the server's own player). Logged with the block before and after.
bool attach(::Ctx* c, unsigned slot, uint64_t a, const char* why) {
    const uint64_t body = players::in_slot(g_base, slot), own = players::in_slot(g_base, 0);
    const uint64_t p = part_of(c, a);
    if (!body || !own || !p) {
        NXLOG_I(kTag, "followers: attach to slot %u (%s) not possible: body 0x%llx own 0x%llx part 0x%llx", slot, why,
                static_cast<unsigned long long>(body), static_cast<unsigned long long>(own), static_cast<unsigned long long>(p));
        return false;
    }
    const uint16_t npc = guest::rd<uint16_t>(a + L::kPlayerActorId);
    const uint16_t lead = guest::rd<uint16_t>(body + L::kPlayerActorId), own_id = guest::rd<uint16_t>(own + L::kPlayerActorId);
    const uint64_t blk = p + L::kFollowBlock, row = row_of(p);
    const uint16_t before = guest::rd<uint16_t>(blk + L::kFollowLeader);
    if (slot_of_leader(before) >= 0 && before != lead) leave_npc(c, npc, "it follows another player first");
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint16_t>(sp + 0x10, own_id);
    guest::wr<uint16_t>(sp + 0x14, npc);
    ++g_ours;
    guest::call(c, g_base + L::kFollowInvite, pg(), sp + 0x10, sp + 0x14, 0, 0, sp);
    --g_ours;
    const uint16_t after_invite = guest::rd<uint16_t>(blk + L::kFollowLeader);
    if (slot != 0) guest::wr<uint16_t>(blk + L::kFollowLeader, lead);
    NXLOG_I(kTag, "followers: creature 0x%x (chara %u, data %u) follows slot %u's body 0x%x (%s): invite with the server's own player "
                  "0x%x, leader id 0x%x -> 0x%x after the invite -> 0x%x now; block +0x1d %u +0x1e %u, follow row byte %u",
            npc, residents::chara_of(g_base, a), guest::rd<uint16_t>(p + L::kFollowDataId), slot, lead, why, own_id, before, after_invite,
            guest::rd<uint16_t>(blk + L::kFollowLeader), guest::rd<uint8_t>(blk + 0x1d), guest::rd<uint8_t>(blk + 0x1e),
            row ? guest::rd<uint8_t>(row + L::kFollowRowOn) : 0xff);
    return true;
}

// The live actor of data id `data` (kind-2 table), or 0.
uint64_t actor_of_data(::Ctx* c, uint16_t data) {
    const uint64_t m = pm();
    if (!m) return 0;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::rd<uint64_t>(m + L::kManagerKind2 + 8 * i);
        const uint64_t p = a ? part_of(c, a) : 0;
        if (p && guest::rd<uint16_t>(p + L::kFollowDataId) == data) return a;
    }
    return 0;
}

// The area move: the seated players' followers (taken when the stage goes down) go into the game's own carry table (kFollowCarry)
// when the new stage comes up, so the stage start's arrival 0x6571a0 (from 0xb4240, a few seconds later) spawns each beside the
// server's own player and invites it, as it does solo; the restore then hands it to its player. Written at the stage up because the
// load clears the table (run f3: written at the stage down, empty at the stage up). Calling the spawn 0x658028 ourselves crashed
// (run f2: a null read inside it, 4 s after stage up). Parents: the world owner's id, as every creature's on the server (a zero id
// is an empty entry the arrival skips).
std::vector<uint16_t> pick_carry(const std::array<Seat, kSlots>& seats, const std::map<uint16_t, Live>& live) {
    std::vector<uint16_t> v;
    std::string list;
    for (const auto& [d, l] : live) {
        const int s = slot_of_leader(l.leader);
        if (s < 0 || seats[s].uuid.empty() || seats[s].held) continue;
        if (v.size() == L::kFollowCarryCount) {
            NXLOG_W(kTag, "followers: carry full (%llu): data %u of %s stays behind", static_cast<unsigned long long>(L::kFollowCarryCount), d,
                    seats[s].who.c_str());
            continue;
        }
        v.push_back(d);
        list += (list.empty() ? "" : ", ") + std::to_string(d) + " (" + seats[s].who + ")";
    }
    NXLOG_I(kTag, "followers: the stage goes down: %zu followers to carry%s%s", v.size(), v.empty() ? "" : ": ", list.c_str());
    return v;
}

void write_carry(const std::vector<uint16_t>& v) {
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    if (!r || v.empty()) return;
    size_t k = 0;
    for (unsigned i = 0; i < L::kFollowCarryCount && k < v.size(); ++i) {
        const uint64_t e = r + L::kFollowCarry + i * L::kFollowCarrySize;
        const uint16_t had = guest::rd<uint16_t>(e);
        if (had == v[k]) { ++k; continue; }   // already there (the game's own carry)
        if (had) continue;                    // the game's own entry stays
        std::memset(reinterpret_cast<void*>(e), 0, L::kFollowCarrySize);
        guest::wr<uint16_t>(e, v[k++]);
        std::memcpy(reinterpret_cast<void*>(e + L::kFollowCarryParents), reinterpret_cast<const void*>(r + L::kOwnUserId), L::kUserIdSize);
    }
    if (k < v.size()) NXLOG_W(kTag, "followers: carry: %zu of %zu followers found no free entry", v.size() - k, v.size());
}

// The carry table as the arrival will read it (logged on stage up, before the arrival clears it).
void log_carry(const char* when) {
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    if (!r) return;
    std::string s;
    for (unsigned i = 0; i < L::kFollowCarryCount; ++i) {
        const uint16_t d = guest::rd<uint16_t>(r + L::kFollowCarry + i * L::kFollowCarrySize);
        if (d) s += (s.empty() ? "" : " ") + std::to_string(d);
    }
    NXLOG_I(kTag, "followers: game carry %s: [%s]", when, s.c_str());
}

// The watch: every resident's leader; changes logged; a seated body's follower recorded for its player.
void watch(::Ctx* c, const std::array<Seat, kSlots>& seats, bool settled) {
    std::map<uint16_t, Live> now;
    const uint64_t m = pm();
    if (!m) return;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::rd<uint64_t>(m + L::kManagerKind2 + 8 * i);
        const uint64_t p = a ? part_of(c, a) : 0;
        if (!p) continue;
        Live l;
        l.leader = guest::rd<uint16_t>(p + L::kFollowBlock + L::kFollowLeader);
        if (slot_of_leader(l.leader) < 0) continue;
        l.npc = guest::rd<uint16_t>(a + L::kPlayerActorId);
        l.data = guest::rd<uint16_t>(p + L::kFollowDataId);
        l.chara = residents::chara_of(g_base, a);
        const uint64_t row = row_of(p);
        l.row = row ? guest::rd<uint8_t>(row + L::kFollowRowOn) : 0;
        now[l.data] = l;
        const int s = slot_of_leader(l.leader);
        const uint64_t lb = players::in_slot(g_base, static_cast<unsigned>(s)), own = players::in_slot(g_base, 0);
        float pa[4] = {}, pl[4] = {}, po[4] = {};
        std::memcpy(pa, reinterpret_cast<const void*>(a + L::kPosition), sizeof pa);
        const bool hl = lb && players::position(lb, pl), ho = own && players::position(own, po);
        auto dist = [&](const float* q) { return std::sqrt((pa[0] - q[0]) * (pa[0] - q[0]) + (pa[2] - q[2]) * (pa[2] - q[2])); };
        const double t = now_s();
        const auto it = g_live.find(l.data);
        const bool changed = it == g_live.end() || it->second.leader != l.leader || it->second.npc != l.npc;
        if (changed || t - g_logged_s[l.data] >= kFollowLogSeconds) {
            g_logged_s[l.data] = t;
            NXLOG_I(kTag, "followers: %s data %u (chara %u, actor 0x%x) follows slot %d (leader id 0x%x, %s): at %.0f %.0f %.0f, %.0f units from "
                          "its leader, %.0f from the server's own player; follow row byte %u",
                    changed ? "NEW" : "still", l.data, l.chara, l.npc, s, l.leader, seats[s].uuid.empty() ? "nobody seated" : seats[s].who.c_str(),
                    pa[0], pa[1], pa[2], hl ? dist(pl) : -1.f, ho ? dist(po) : -1.f, l.row);
        }
        if (!settled || seats[s].uuid.empty() || (s == 0 && seats[0].uuid.empty())) continue;
        std::lock_guard<std::mutex> lk(g_mu);
        for (auto& [u, ids] : g_record)
            if (u != seats[s].uuid && ids.erase(l.data)) {
                NXLOG_I(kTag, "followers: data %u moves from player %s's record to %s's (it follows them now)", l.data, uuid_short(u).c_str(),
                        seats[s].who.c_str());
                g_record_dirty = true;
            }
        if (g_record[seats[s].uuid].insert(l.data).second) {
            NXLOG_I(kTag, "followers: data %u recorded as %s's follower", l.data, seats[s].who.c_str());
            g_record_dirty = true;
        }
    }
    for (const auto& [d, l] : g_live)
        if (!now.count(d)) NXLOG_I(kTag, "followers: data %u (chara %u, actor 0x%x) no longer follows anyone here (was slot %d)", d, l.chara, l.npc,
                                   slot_of_leader(l.leader));
    g_live.swap(now);
}

// The restore: each seated player's recorded creatures that do not follow its body here are made to.
void restore(::Ctx* c, const std::array<Seat, kSlots>& seats) {
    for (unsigned s = 0; s < kSlots; ++s) {
        if (seats[s].uuid.empty() || seats[s].held) continue;
        const uint64_t body = players::in_slot(g_base, s);
        if (!body) continue;
        const uint16_t lead = guest::rd<uint16_t>(body + L::kPlayerActorId);
        std::set<uint16_t> ids;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            const auto it = g_record.find(seats[s].uuid);
            if (it == g_record.end()) continue;
            ids = it->second;
        }
        for (uint16_t d : ids) {
            const auto lv = g_live.find(d);
            if (lv != g_live.end() && lv->second.leader == lead) {
                g_tries.erase(seats[s].uuid + ":" + std::to_string(d));
                continue;
            }
            unsigned& tries = g_tries[seats[s].uuid + ":" + std::to_string(d)];
            if (tries >= kRestoreTries) continue;
            ++tries;
            const uint64_t a = actor_of_data(c, d);
            if (!a) {
                NXLOG_I(kTag, "followers: %s's follower data %u is not in this area (the carry brought none; try %u of %u): it waits in its own area",
                        seats[s].who.c_str(), d, tries, kRestoreTries);
                continue;
            }
            char why[160];
            std::snprintf(why, sizeof why, "restored for %s (try %u, was %s 0x%x)", seats[s].who.c_str(), tries,
                          lv == g_live.end() ? "following nobody here" : "led by", lv == g_live.end() ? 0u : lv->second.leader);
            if (attach(c, s, a, why)) {
                // The follow walk starts only near its leader (run f1: led from ~2000 units it stood still, beside the player it walked
                // after them), so a creature that waited far away is set beside the player (the talk placement's hold, then it follows).
                float pa[4] = {}, pl[4] = {};
                std::memcpy(pa, reinterpret_cast<const void*>(a + L::kPosition), sizeof pa);
                const float dx = pa[0] - (players::position(body, pl) ? pl[0] : pa[0]), dz = pa[2] - pl[2];
                if (dx * dx + dz * dz > kNearLeader * kNearLeader) {
                    NXLOG_I(kTag, "followers: data %u is %.0f units from %s: set beside them", d, std::sqrt(dx * dx + dz * dz), seats[s].who.c_str());
                    actions::place_resident(residents::chara_of(g_base, a), s, 0.0f);
                }
            }
            if (tries == kRestoreTries)
                NXLOG_W(kTag, "followers: %s's follower data %u: last restore try; it is given up until the next area or rejoin", seats[s].who.c_str(), d);
        }
    }
}

// Every creature that follows slot `slot`'s body lets go.
void release_slot(::Ctx* c, unsigned slot, const std::string& why) {
    const uint64_t body = players::in_slot(g_base, slot);
    const uint16_t lead = body ? guest::rd<uint16_t>(body + L::kPlayerActorId) : static_cast<uint16_t>(0x1000 | (slot + 1));
    unsigned n = 0;
    for (const auto& [d, l] : g_live)
        if (l.leader == lead) {
            leave_npc(c, l.npc, ("slot " + std::to_string(slot) + " " + why).c_str());
            ++n;
        }
    NXLOG_I(kTag, "followers: slot %u %s: %u followers let go (the record keeps them for a rejoin)", slot, why.c_str(), n);
}

void run_orders(::Ctx* c) {
    std::vector<Order> v;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        v.swap(g_orders);
    }
    for (const Order& o : v) {
        if (o.kind == Order::Release) {
            release_slot(c, o.slot, o.why);
            continue;
        }
        const uint64_t a = residents::actor_of(g_base, o.chara);
        if (!a) {
            NXLOG_I(kTag, "followers: %s %s chara %u (slot %u): no such resident alive here", o.why.c_str(), o.kind == Order::Follow ? "follow" : "unfollow",
                    o.chara, o.slot);
            continue;
        }
        if (o.kind == Order::Follow) {
            NXLOG_I(kTag, "followers: %s: resident %u (actor 0x%x) to follow slot %u", o.why.c_str(), o.chara, guest::rd<uint16_t>(a + L::kPlayerActorId), o.slot);
            attach(c, o.slot, a, (o.why + " follow").c_str());
        } else if (o.kind == Order::Toggle) {
            const uint64_t p = part_of(c, a);
            const uint16_t cur_lead = p ? guest::rd<uint16_t>(p + L::kFollowBlock + L::kFollowLeader) : 0;
            const uint16_t npc = guest::rd<uint16_t>(a + L::kPlayerActorId);
            if (slot_of_leader(cur_lead) == static_cast<int>(o.slot)) {
                const uint16_t d = p ? guest::rd<uint16_t>(p + L::kFollowDataId) : 0;
                leave_npc(c, npc, "player unfollow");
                std::lock_guard<std::mutex> lk(g_mu);
                for (auto& [u, ids] : g_record)
                    if (ids.erase(d)) g_record_dirty = true;
            } else {
                NXLOG_I(kTag, "followers: %s: resident %u (actor 0x%x) to follow slot %u", o.why.c_str(), o.chara, npc, o.slot);
                attach(c, o.slot, a, (o.why + " follow").c_str());
            }
        } else {
            const uint64_t p = part_of(c, a);
            const uint16_t d = p ? guest::rd<uint16_t>(p + L::kFollowDataId) : 0;
            leave_npc(c, guest::rd<uint16_t>(a + L::kPlayerActorId), "console unfollow");
            std::lock_guard<std::mutex> lk(g_mu);
            for (auto& [u, ids] : g_record)
                if (ids.erase(d)) g_record_dirty = true;
        }
    }
}

// Under g_mu: compact summary of the follower record for logs (before/after a leave).
std::string format_record_locked() {
    std::ostringstream o;
    bool first_u = true;
    for (const auto& [u, ids] : g_record) {
        if (ids.empty()) continue;
        o << (first_u ? "" : "; ") << uuid_short(u) << ":[";
        first_u = false;
        bool first_d = true;
        for (uint16_t d : ids) {
            o << (first_d ? "" : ",") << d;
            first_d = false;
        }
        o << "]";
    }
    return o.str().empty() ? "empty" : o.str();
}

// H17: cut 0x472460 ("dismiss all followers of PM slot 0") outside any player's acting scope so boot/background/save
// triggers never invoke 0x551b40 -> 0x659588 (0x551e60) across the offline solo party list PG+0x148.
int on_leave_all(::Ctx* c, uint64_t, void*) {
    const uint64_t caller = c->x[30] - g_base;
    const int scope = acting::current_slot();
    const int lane = acting::current_into();
    if (scope < 0) {
        NXLOG_I(kTag, "followers: leave-all 0x472460 from main+0x%llx (scope=%d, lane=%d): CUT (outside any player acting scope)",
                static_cast<unsigned long long>(caller), scope, lane);
        return 1;
    }
    NXLOG_I(kTag, "followers: leave-all 0x472460 from main+0x%llx (scope=%d, lane=%d): ALLOW (on_leave will restrict to acting slot %d)",
            static_cast<unsigned long long>(caller), scope, lane, scope);
    return 0;
}

// The game's own invites (a talk's "follow me" choice, a story step). Outside a scope, and ours, the game runs as it is (logged). Inside a
// player's acting scope the acting body is the own player (#1267, pkp_world_acting.h), so 0x658fc0 takes it; the invite writes no leader
// id offline (0 = the own player, which after the scope is the server's body), so the acting body's id goes into the block afterwards and
// the watch records the creature for that player.
int on_invite(::Ctx* c, uint64_t, void*) {
    const uint16_t lead = guest::ok(c->x[1], 2) ? guest::rd<uint16_t>(c->x[1]) : 0, npc = guest::ok(c->x[2], 2) ? guest::rd<uint16_t>(c->x[2]) : 0;
    const int scope = acting::current_slot(), lane = acting::current_into();
    const uint64_t caller = c->x[30] - g_base;
    NXLOG_I(kTag, "followers: the game's invite 0x657a20(leader 0x%x, creature 0x%x, %llu, %llu) from main+0x%llx (scope=%d, lane=%d)%s", lead, npc,
            static_cast<unsigned long long>(c->x[3] & 0xff), static_cast<unsigned long long>(c->x[4] & 0xff),
            static_cast<unsigned long long>(caller), scope, lane, g_ours ? " (ours)" : "");
    const uint64_t body = acting::acting_body();
    if (g_ours || scope < 0 || !body) return 0;
    const uint16_t body_id = guest::rd<uint16_t>(body + L::kPlayerActorId);
    const uint64_t a = residents::actor_by_id(g_base, npc), p = a ? part_of(c, a) : 0, blk = p ? p + L::kFollowBlock : 0;
    const uint16_t before = blk ? guest::rd<uint16_t>(blk + L::kFollowLeader) : 0;
    ++g_ours;
    const uint64_t r = guest::call(c, g_base + L::kFollowInvite, c->x[0], c->x[1], c->x[2], c->x[3], c->x[4]);
    --g_ours;
    const uint64_t row = p ? row_of(p) : 0;
    const uint8_t on = row ? guest::rd<uint8_t>(row + L::kFollowRowOn) : 0;
    const uint16_t after = blk ? guest::rd<uint16_t>(blk + L::kFollowLeader) : 0;
    const bool named = lead == body_id && blk && on;
    if (named && slot_of_leader(after) < 0) guest::wr<uint16_t>(blk + L::kFollowLeader, body_id);
    NXLOG_I(kTag, "followers: invite in slot %d's scope (lane %d, caller main+0x%llx): creature 0x%x data %u, returned %llu, follow row byte %u, "
                  "leader id 0x%x -> 0x%x after the game -> 0x%x now (%s)",
            scope, lane, static_cast<unsigned long long>(caller), npc, p ? guest::rd<uint16_t>(p + L::kFollowDataId) : 0,
            static_cast<unsigned long long>(r & 0xff), on, before, after, blk ? guest::rd<uint16_t>(blk + L::kFollowLeader) : 0,
            !blk ? "no party block" : lead != body_id ? "the invite names another leader: left as the game set it"
                 : !on ? "the game did not take it" : slot_of_leader(after) >= 0 ? "the game named a player" : "named the acting player");
    c->x[0] = r;
    return 1;
}
int on_leave(::Ctx* c, uint64_t, void*) {
    const uint16_t lead = guest::ok(c->x[2], 2) ? guest::rd<uint16_t>(c->x[2]) : 0, npc = guest::ok(c->x[3], 2) ? guest::rd<uint16_t>(c->x[3]) : 0;
    const uint64_t w4 = c->x[4] & 0xff, w5 = c->x[5] & 0xff;
    const uint64_t caller = c->x[30] - g_base;
    const int scope = acting::current_slot();
    const int lane = acting::current_into();
    NXLOG_I(kTag, "followers: leave 0x659588(leader 0x%x, creature 0x%x, w4=%llu, w5=%llu) from main+0x%llx (scope=%d, lane=%d)%s", lead, npc,
            static_cast<unsigned long long>(w4), static_cast<unsigned long long>(w5), static_cast<unsigned long long>(caller), scope, lane,
            g_ours ? " (ours)" : "");
    if (g_ours || !g_up) return 0;

    const int lead_slot = slot_of_leader(lead);
    const uint64_t a = residents::actor_by_id(g_base, npc);
    const uint64_t p = a ? part_of(c, a) : 0;
    uint16_t data = p ? guest::rd<uint16_t>(p + L::kFollowDataId) : 0;
    if (!data) {
        for (const auto& [d, l] : g_live)
            if (l.npc == npc) { data = d; break; }
    }
    const uint64_t own = acting::server_own_body(g_base);
    const uint16_t own_id = own ? guest::rd<uint16_t>(own + L::kPlayerActorId) : 0;

    // H17: inside a player's acting scope (talk or intent), honour leaves for that player's own followers and cut leaves
    // targeting any other player's follower (e.g. 0x551b40 iterating PG+0x148 offline).
    if (scope >= 0) {
        if (lead_slot != scope) {
            NXLOG_I(kTag, "followers: leave decision=CUT (creature 0x%x data %u led by slot %d, not acting slot %d; caller main+0x%llx lane=%d)",
                    npc, data, lead_slot, scope, static_cast<unsigned long long>(caller), lane);
            return 1;
        }
        // The player's own "stop following" wish: inside the scope the acting body is the own player (#1267), so 0x659588 -> 0x658aa0
        // takes it as the game sends it; the creature leaves the record.
        std::string rec_before, rec_after;
        bool erased = false;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            rec_before = format_record_locked();
            if (data) {
                for (auto& [u, ids] : g_record)
                    if (ids.erase(data)) {
                        erased = true;
                        g_record_dirty = true;
                    }
            }
            rec_after = format_record_locked();
        }
        NXLOG_I(kTag, "followers: leave decision=ALLOW_PLAYER_WISH (slot %d, lane=%d, caller main+0x%llx, creature 0x%x data %u, "
                      "leader 0x%x = the acting body 0x%x: %s, erased=%d; record before={%s} after={%s})",
                scope, lane, static_cast<unsigned long long>(caller), npc, data, lead,
                acting::acting_body() ? guest::rd<uint16_t>(acting::acting_body() + L::kPlayerActorId) : 0,
                p ? "the game's leave runs as sent" : "no party block", erased ? 1 : 0, rec_before.c_str(), rec_after.c_str());
        return 0;
    }

    // Outside any player's acting scope: cut any spurious 0x551e60 leave; ignore leaves naming remote seated bodies.
    if (caller == L::kFollowLeaveAllCall) {
        NXLOG_I(kTag, "followers: leave decision=CUT (spurious 0x551e60 leave outside acting scope; creature 0x%x data %u leader 0x%x)",
                npc, data, lead);
        return 1;
    }
    if (lead_slot < 0) {
        NXLOG_I(kTag, "followers: leave decision=PASS (not a player leader 0x%x, creature 0x%x data %u)", lead, npc, data);
        return 0;
    }
    if (own && lead != own_id) {
        NXLOG_I(kTag, "followers: leave decision=IGNORE (outside acting scope, leader 0x%x slot %d is not server own 0x%x; creature 0x%x "
                      "data %u stays in record)", lead, lead_slot, own_id, npc, data);
        return 0;
    }
    std::string rec_before, rec_after;
    bool erased = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        rec_before = format_record_locked();
        if (data) {
            for (auto& [u, ids] : g_record)
                if (ids.erase(data)) {
                    erased = true;
                    g_record_dirty = true;
                }
        }
        rec_after = format_record_locked();
    }
    NXLOG_I(kTag, "followers: leave decision=PASS_GAME_OWN (outside acting scope, leader 0x%x == own 0x%x, caller main+0x%llx, creature 0x%x "
                  "data %u, erased=%d; record before={%s} after={%s})",
            lead, own_id, static_cast<unsigned long long>(caller), npc, data, erased ? 1 : 0, rec_before.c_str(), rec_after.c_str());
    return 0;
}
int on_story_attach(::Ctx* c, uint64_t, void*) {
    const uint16_t lead = guest::ok(c->x[1], 2) ? guest::rd<uint16_t>(c->x[1]) : 0, npc = guest::ok(c->x[2], 2) ? guest::rd<uint16_t>(c->x[2]) : 0;
    NXLOG_I(kTag, "followers: the story's attach 0x659280(leader 0x%x, creature 0x%x, %llu) from main+0x%llx", lead, npc,
            static_cast<unsigned long long>(c->x[3] & 1), static_cast<unsigned long long>(c->x[30] - g_base));
    return 0;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    g_frames = 0;
    g_up = false;
    g_live.clear();
    load_record();
    hooks.add_entry(base + L::kFollowInvite, &on_invite);
    hooks.add_entry(base + L::kFollowLeave, &on_leave);
    hooks.add_entry(base + L::kFollowLeaveAll, &on_leave_all);
    hooks.add_entry(base + L::kFollowStoryAttach, &on_story_attach);
    NXLOG_I(kTag, "followers: up (watch and restore every %u frames, %u restore tries, %.0f s settle after a stage comes up)", kScanFrames,
            kRestoreTries, kSettleSeconds);
}

void stop() {
    std::lock_guard<std::mutex> lk(g_mu);
    flush_record_locked("stop");
    g_base = 0;
}

void seat(unsigned slot, const std::string& uuid, const std::string& who) {
    if (slot >= kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_seats[slot] = {uuid, who, false};
    const auto it = g_record.find(uuid);
    NXLOG_I(kTag, "followers: %s seated in slot %u: %zu recorded followers to restore", who.c_str(), slot, it == g_record.end() ? 0 : it->second.size());
}

void unseat(unsigned slot, const std::string& why) {
    if (slot >= kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_orders.push_back({Order::Release, slot, 0, why});
    g_seats[slot] = Seat{};
    flush_record_locked("a player left");
}

void release(unsigned slot, const std::string& why) {
    if (slot >= kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_orders.push_back({Order::Release, slot, 0, why});
    g_seats[slot].held = true;
    flush_record_locked("a player dropped");
}

void call(unsigned slot, uint16_t chara, uint16_t client_actor) {
    if (slot >= kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_seats[slot].uuid.empty()) {
        NXLOG_I(kTag, "followers: follow call from slot %u at resident %u (client actor 0x%x): nobody seated there, dropped", slot, chara, client_actor);
        return;
    }
    NXLOG_I(kTag, "followers: follow call from slot %u at resident %u (client actor 0x%x): queued toggle for the next game frame", slot, chara, client_actor);
    g_orders.push_back({Order::Toggle, slot, chara, "the player's follow call"});
}

std::string command(const std::string& cmd, const std::string& arg) {
    unsigned chara = 0, slot = 0;
    if (cmd == "follow") {
        if (std::sscanf(arg.c_str(), "%u %u", &chara, &slot) != 2 || slot >= kSlots) return "follow: give the resident's chara and a player slot (0..3)";
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_seats[slot].uuid.empty() && slot != 0) return "follow: nobody is seated in slot " + std::to_string(slot);
        g_orders.push_back({Order::Follow, slot, chara, "console"});
        return "follow: resident " + std::to_string(chara) + " follows slot " + std::to_string(slot) + " on the next game frame";
    }
    if (cmd == "unfollow") {
        if (std::sscanf(arg.c_str(), "%u", &chara) != 1) return "unfollow: give the resident's chara";
        std::lock_guard<std::mutex> lk(g_mu);
        g_orders.push_back({Order::Unfollow, 0, chara, "console"});
        return "unfollow: resident " + std::to_string(chara) + " lets go on the next game frame (and leaves every record)";
    }
    const std::vector<std::string> v = status_lines();
    std::string out;
    for (const std::string& l : v) out += (out.empty() ? "" : "\n") + l;
    return out.empty() ? "followers: none" : out;
}

std::vector<std::string> status_lines() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_status;
}

void game_frame(::Ctx* c, bool up) {
    if (!g_base) return;
    const double t = now_s();
    if (up != g_up) {
        g_up = up;
        g_up_s = t;
        g_tries.clear();   // a new area: every recorded follower gets its tries again
        if (!up) {
            std::array<Seat, kSlots> seats;
            {
                std::lock_guard<std::mutex> lk(g_mu);
                seats = g_seats;
            }
            g_carry = pick_carry(seats, g_live);
            g_live.clear();
        } else {
            log_carry("on stage up (the load's)");
            write_carry(g_carry);
            if (!g_carry.empty()) log_carry("with ours, for the arrival");
            g_carry.clear();
        }
        NXLOG_I(kTag, "followers: the stage is %s", up ? "up (restore after the settle)" : "down (the area's actors go)");
    }
    if (!up) return;
    run_orders(c);
    if (++g_frames % kScanFrames) return;
    std::array<Seat, kSlots> seats;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        seats = g_seats;
    }
    const bool settled = t - g_up_s >= kSettleSeconds;
    watch(c, seats, settled);
    if (settled) restore(c, seats);
    std::vector<std::string> st;
    for (const auto& [d, l] : g_live)
        st.push_back("follower data " + std::to_string(d) + " chara " + std::to_string(l.chara) + " -> slot " + std::to_string(slot_of_leader(l.leader)));
    std::lock_guard<std::mutex> lk(g_mu);
    for (const auto& [u, ids] : g_record)
        if (!ids.empty()) st.push_back("record " + uuid_short(u) + ": " + std::to_string(ids.size()) + " followers");
    g_status.swap(st);
    flush_record_locked("a change");
}

}  // namespace nxrt::games::pkp::world::server::followers
