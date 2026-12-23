// SPDX-License-Identifier: GPL-3.0-or-later
// World client: the world's shared game data and the player's own on this client (pkp_world_shared.h).
#include "world/client/pkp_world_shared.h"

#include <cstring>
#include <mutex>
#include <set>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_domains.h"

namespace nxrt::games::pkp::world::client::shared {
namespace {

using proto::kTag;
namespace L = layout;

uint64_t g_base = 0;
WriteObserver g_write_observer = nullptr;
SaveWriter g_save_writer = nullptr;
std::mutex g_mu;
std::vector<proto::FieldDelta> g_fields_in;
bool g_have_data_in = false;
proto::PlayerData g_data_in;
// game thread
std::set<uint16_t> g_claimed;
bool g_have_data = false;
uint32_t g_last_field_seq = 0;
uint64_t g_deltas = 0, g_runs = 0, g_bytes = 0, g_refused = 0, g_waits = 0;

bool in_shared(uint32_t at, size_t n) {
    for (const L::SharedRegion& r : L::kSharedRegions)
        if (at >= r.from && at + n <= r.to) return true;
    return false;
}

uint64_t state_at(uint64_t root, uint32_t id) { return root + L::kSaveChallenges + uint64_t{id} * L::kChallengeSize; }

void write_root(uint64_t root, uint32_t off, const void* data, size_t n) {
    if (g_save_writer && g_save_writer(root, off, data, n)) return;
    std::memcpy(reinterpret_cast<void*>(root + off), data, n);
}

// The claims overlay; returns how many bytes it wrote.
int overlay(uint64_t root) {
    if (!g_have_data) return 0;
    int n = 0;
    for (uint32_t id = 1; id <= L::kChallengeMax; ++id) {
        const uint64_t a = state_at(root, id);
        const uint8_t s = guest::rd<uint8_t>(a);
        const bool mine = g_claimed.count(static_cast<uint16_t>(id)) != 0;
        if (mine && s != L::kChallengeClaimed) {
            const uint8_t v = L::kChallengeClaimed;
            write_root(root, static_cast<uint32_t>(a - root), &v, 1);
            if (g_write_observer) g_write_observer(static_cast<uint32_t>(a - root), 1);
            ++n;
        } else if (!mine && s == L::kChallengeClaimed) {
            const uint8_t v = L::kChallengeDone;
            write_root(root, static_cast<uint32_t>(a - root), &v, 1);
            if (g_write_observer) g_write_observer(static_cast<uint32_t>(a - root), 1);
            ++n;
        }
    }
    return n;
}

void apply_fields(uint64_t root, const proto::FieldDelta& d) {
    size_t bytes = 0, bad = 0;
    std::string chal;
    char t[48];
    for (const proto::FieldRun& r : d.runs) {
        if (!in_shared(r.at, r.bytes.size())) {
            ++bad;
            if (++g_refused <= 10)
                NXLOG_W(kTag, "shared: field delta %u: a run at save root + 0x%x (%zu bytes) outside the shared regions: not written", d.seq, r.at,
                        r.bytes.size());
            continue;
        }
        // the challenge states it moves (the test logs read them)
        const uint32_t from = L::kSaveChallenges + L::kChallengeSize, to = L::kSaveChallenges + (L::kChallengeMax + 1) * L::kChallengeSize;
        if (r.at < to && r.at + r.bytes.size() > from) {
            for (uint32_t id = 1; id <= L::kChallengeMax; ++id) {
                const uint32_t o = L::kSaveChallenges + id * L::kChallengeSize;
                if (o < r.at || o >= r.at + r.bytes.size()) continue;
                const uint8_t was = guest::rd<uint8_t>(root + o), now = r.bytes[o - r.at];
                if (was == now) continue;
                std::snprintf(t, sizeof t, "%s%u: %u -> %u", chal.empty() ? "" : ", ", id, was, now);
                chal += t;
            }
        }
        // a player's own bytes (the camera) are never the world's: a run over them would snap this client's camera to the server's
        if (g_save_writer) {
            std::vector<uint8_t> buf(r.bytes.size());
            std::memcpy(buf.data(), reinterpret_cast<const void*>(root + r.at), r.bytes.size());
            domains::copy_world(buf.data(), r.bytes.data(), r.at, r.bytes.size());
            write_root(root, r.at, buf.data(), buf.size());
        } else {
            domains::copy_world(reinterpret_cast<uint8_t*>(root + r.at), r.bytes.data(), r.at, r.bytes.size());
        }
        if (g_write_observer) g_write_observer(r.at, r.bytes.size());
        bytes += r.bytes.size();
    }
    ++g_deltas;
    g_last_field_seq = d.seq;
    g_runs += d.runs.size();
    g_bytes += bytes;
    const int ov = overlay(root);
    // A live delta comes every scan with changes: logged when it is a catch-up, changes a challenge or refuses a run, else the first 20 and every 100th.
    if ((d.flags & proto::kFieldCatchUp) || bad || !chal.empty() || g_deltas <= 20 || g_deltas % 100 == 0)
    NXLOG_I(kTag, "shared: field %s %u written: %zu runs, %zu bytes%s%s%s; claims overlay %d bytes", (d.flags & proto::kFieldCatchUp) ? "catch-up" : "delta",
            d.seq, d.runs.size(), bytes, bad ? " (some runs refused)" : "", chal.empty() ? "" : "; challenge states ", chal.c_str(), ov);
}

void apply_data(uint64_t root, const proto::PlayerData& p) {
    std::vector<uint8_t> rows(size_t{L::kFriendCount} * proto::kFriendBytes, 0);
    for (const proto::FriendRow& f : p.friends)
        if (f.chara < L::kFriendCount) std::memcpy(rows.data() + size_t{f.chara} * proto::kFriendBytes, f.bytes, proto::kFriendBytes);
    int changed = 0;
    for (unsigned c = 0; c < L::kFriendCount; ++c) {
        const uint64_t rec = root + L::kFriendOwn + uint64_t{c} * L::kFriendSize;
        const uint8_t* in = rows.data() + size_t{c} * proto::kFriendBytes;
        size_t o = 0;
        bool diff = false;
        for (const proto::FriendField& f : proto::kFriendFields) {
            if (std::memcmp(reinterpret_cast<const void*>(rec + f.at), in + o, f.size) != 0) {
                write_root(root, static_cast<uint32_t>((rec + f.at) - root), in + o, f.size);
                diff = true;
            }
            o += f.size;
        }
        changed += diff;
    }
    // the player's own stamp card (not in the shared regions: neither drift nor the digest looks at it)
    if (p.stamp.size() == L::kStampCardEnd - L::kStampCard) {
        auto* card = reinterpret_cast<uint8_t*>(root + L::kStampCard);
        if (std::memcmp(card, p.stamp.data(), p.stamp.size()) != 0) {
            write_root(root, L::kStampCard, p.stamp.data(), p.stamp.size());
            NXLOG_I(kTag, "shared: the player's own stamp card written from the server's record (card byte %u, flags 0x%02x)", p.stamp[0], p.stamp[0xa1]);
        }
    } else if (!g_have_data) {
        NXLOG_I(kTag, "shared: no stamp card recorded for this player on the server (%zu bytes): the save's stays until its first stamp", p.stamp.size());
    }
    g_claimed = std::set<uint16_t>(p.claimed.begin(), p.claimed.end());
    g_have_data = true;
    const int ov = overlay(root);
    std::string ids;
    for (uint16_t id : p.claimed) ids += (ids.empty() ? "" : ",") + std::to_string(id);
    NXLOG_I(kTag, "shared: player data written: %zu friendship rows (%d creature records changed), %zu claims (%s); claims overlay %d bytes",
            p.friends.size(), changed, p.claimed.size(), ids.empty() ? "none" : ids.c_str(), ov);
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    NXLOG_I(kTag, "shared: on (%zu shared regions; the player's own friendships and claims)", std::size(L::kSharedRegions));
}

void set_write_observer(WriteObserver fn) { g_write_observer = fn; }
void set_save_writer(SaveWriter fn) { g_save_writer = fn; }

void stop() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_base)
        NXLOG_I(kTag, "shared: off: %llu field deltas (%llu runs, %llu bytes) written, %llu runs refused", static_cast<unsigned long long>(g_deltas),
                static_cast<unsigned long long>(g_runs), static_cast<unsigned long long>(g_bytes), static_cast<unsigned long long>(g_refused));
    g_fields_in.clear();
    g_have_data_in = false;
    g_base = 0;
}

void on_fields(proto::FieldDelta d) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_fields_in.push_back(std::move(d));
}

void on_player_data(proto::PlayerData p) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_data_in = std::move(p);
    g_have_data_in = true;
}

void game_frame(bool stage_up) {
    if (!g_base) return;
    const uint64_t root = guest::deref(g_base + L::kSaveRoot);
    std::vector<proto::FieldDelta> fields;
    proto::PlayerData data;
    bool have_data = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!stage_up || !root) {   // the snapshot's world is not in yet: the deltas wait (they are absolute bytes, order kept)
            if ((!g_fields_in.empty() || g_have_data_in) && ++g_waits % 300 == 1)
                NXLOG_I(kTag, "shared: %zu field deltas%s wait for the world to come up", g_fields_in.size(), g_have_data_in ? " and the player data" : "");
            return;
        }
        fields.swap(g_fields_in);
        have_data = g_have_data_in;
        if (have_data) data = std::move(g_data_in);
        g_have_data_in = false;
    }
    for (const proto::FieldDelta& d : fields) apply_fields(root, d);
    if (have_data) apply_data(root, data);
}

uint32_t last_field_seq() { return g_last_field_seq; }

void reapply_claims_overlay() {
    const uint64_t root = g_base ? guest::deref(g_base + L::kSaveRoot) : 0;
    if (root) overlay(root);
}

bool current_claims(std::vector<uint16_t>* out) {
    if (!g_have_data) return false;
    out->assign(g_claimed.begin(), g_claimed.end());
    return true;
}

void replace_player_data(const proto::PlayerData& p) {
    const uint64_t root = g_base ? guest::deref(g_base + L::kSaveRoot) : 0;
    if (root) apply_data(root, p);
}

}  // namespace nxrt::games::pkp::world::client::shared
