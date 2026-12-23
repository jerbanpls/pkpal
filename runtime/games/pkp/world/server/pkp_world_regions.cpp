// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the shared save regions to every client (pkp_world_regions.h). The regions are kept as one flat copy (region after
// region); a block index runs over that copy, so a block never spans two regions only when a region's size is a multiple of kBlock (the
// last block of a region is short otherwise).
#include "world/server/pkp_world_regions.h"

#include <bit>
#include <cstring>
#include <map>
#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_domains.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::regions {
namespace {

using proto::kTag;
namespace L = layout;

struct Block {
    uint32_t flat;    // offset in the flat copy
    uint32_t at;      // save root offset
    uint16_t size;
    uint8_t region;
};

uint64_t g_base = 0;
// game thread
std::vector<Block> g_blocks;
std::vector<uint8_t> g_shadow;
std::vector<uint16_t> g_hot;       // per block: changed or not in each of the last 16 scans (bit 0 the last)
std::vector<bool> g_off;           // per block: left out (hot)
bool g_ready = false;
uint64_t g_frames = 0, g_scans = 0, g_runs_sent = 0, g_bytes_sent = 0;
uint32_t g_seq = 0;
size_t g_flat = 0;
std::map<uint32_t, std::vector<uint8_t>> g_baselines;   // gen -> the regions at that ask
// shared (g_mu)
std::mutex g_mu;
std::vector<std::pair<unsigned, uint32_t>> g_streams;   // catch-ups asked
std::vector<Out> g_out;

void build_blocks() {
    g_blocks.clear();
    uint32_t flat = 0;
    for (size_t r = 0; r < std::size(L::kSharedRegions); ++r) {
        const L::SharedRegion& g = L::kSharedRegions[r];
        for (uint32_t at = g.from; at < g.to; at += kBlock) {
            const uint16_t n = static_cast<uint16_t>(g.to - at < kBlock ? g.to - at : kBlock);
            g_blocks.push_back({flat, at, n, static_cast<uint8_t>(r)});
            flat += n;
        }
    }
    g_flat = flat;
}

bool read_live(std::vector<uint8_t>* out) {
    const uint64_t root = guest::deref(g_base + L::kSaveRoot);
    const L::SharedRegion& last = L::kSharedRegions[std::size(L::kSharedRegions) - 1];
    if (!root || !guest::ok(root + last.to - 1, 1)) return false;
    out->resize(g_flat);
    size_t o = 0;
    for (const L::SharedRegion& g : L::kSharedRegions) {
        std::memcpy(out->data() + o, reinterpret_cast<const void*>(root + g.from), g.to - g.from);
        o += g.to - g.from;
    }
    return true;
}

// The runs where `now` differs from `was` over the blocks that are not left out (and, for `mark`, the hot counts kept).
std::vector<proto::FieldRun> diff(const std::vector<uint8_t>& was, const std::vector<uint8_t>& now, bool mark) {
    std::vector<proto::FieldRun> runs;
    uint32_t run_at = 0, run_end = 0;   // save root offsets of the open run
    size_t run_flat = 0;
    bool open = false;
    auto close = [&]() {
        if (!open) return;
        proto::FieldRun r;
        r.at = run_at;
        r.bytes.assign(now.begin() + static_cast<std::ptrdiff_t>(run_flat), now.begin() + static_cast<std::ptrdiff_t>(run_flat + (run_end - run_at)));
        runs.push_back(std::move(r));
        open = false;
    };
    for (size_t b = 0; b < g_blocks.size(); ++b) {
        const Block& k = g_blocks[b];
        const bool changed = std::memcmp(was.data() + k.flat, now.data() + k.flat, k.size) != 0;
        if (mark) {
            g_hot[b] = static_cast<uint16_t>((g_hot[b] << 1) | (changed ? 1 : 0));
            if (changed && !g_off[b] && std::popcount(g_hot[b]) >= kHotScans) {
                g_off[b] = true;
                NXLOG_I(kTag, "regions: the block at save root + 0x%x (%u bytes, %s) changed in %d of the last 16 scans: a counter the game ticks on "
                              "its own, left out of the deltas from now on",
                        k.at, k.size, L::kSharedRegions[k.region].name, kHotScans);
            }
        }
        if (!changed || g_off[b]) continue;
        size_t first = 0, last = k.size;
        while (first < k.size && was[k.flat + first] == now[k.flat + first]) ++first;
        while (last > first && was[k.flat + last - 1] == now[k.flat + last - 1]) --last;
        const uint32_t a = k.at + static_cast<uint32_t>(first), e = k.at + static_cast<uint32_t>(last);
        if (open && a <= run_end + kMergeGap && a >= run_end && k.flat + first - run_flat == a - run_at) run_end = e;
        else {
            close();
            open = true;
            run_at = a;
            run_end = e;
            run_flat = k.flat + first;
        }
    }
    close();
    return runs;
}

void emit(int slot, uint8_t flags, std::vector<proto::FieldRun>&& runs, const char* what) {
    size_t bytes = 0, msgs = 0;
    proto::FieldDelta d;
    size_t in = 0;
    auto push = [&]() {
        if (d.runs.empty()) return;
        d.seq = ++g_seq;
        d.flags = flags;
        ++msgs;
        std::lock_guard<std::mutex> lk(g_mu);
        g_out.push_back({slot, std::move(d)});
        d = proto::FieldDelta{};
        in = 0;
    };
    const size_t runs_n = runs.size();
    std::string first;
    char t[96];
    for (size_t i = 0; i < runs.size() && i < 6; ++i) {
        std::snprintf(t, sizeof t, "%s0x%x+%zu", i ? ", " : "", runs[i].at, runs[i].bytes.size());
        first += t;
    }
    for (proto::FieldRun& r : runs) {
        bytes += r.bytes.size();
        in += r.bytes.size() + 8;
        d.runs.push_back(std::move(r));
        if (in >= kMessageBytes || d.runs.size() >= 0xffff) push();
    }
    push();
    g_runs_sent += runs_n;
    g_bytes_sent += bytes;
    static uint64_t live = 0;   // game thread; a catch-up is always logged, a live delta the first 20 and then every 100th
    if (slot < 0 && !(++live <= 20 || live % 100 == 0)) return;
    NXLOG_I(kTag, "regions: %s: %zu runs, %zu bytes in %zu messages (%s%s)", what, runs_n, bytes, msgs, first.c_str(), runs_n > 6 ? ", ..." : "");
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    build_blocks();
    g_hot.assign(g_blocks.size(), 0);
    g_off.assign(g_blocks.size(), false);
    g_ready = false;
    NXLOG_I(kTag, "regions: up: %zu shared regions, %zu bytes in %zu blocks of %zu, scanned every %d frames", std::size(L::kSharedRegions), g_flat,
            g_blocks.size(), kBlock, kScanFrames);
}

void stop() {
    NXLOG_I(kTag, "regions: stop: %llu scans, %llu runs and %llu bytes sent", static_cast<unsigned long long>(g_scans),
            static_cast<unsigned long long>(g_runs_sent), static_cast<unsigned long long>(g_bytes_sent));
    g_base = 0;
    g_shadow.clear();
    g_baselines.clear();
    std::lock_guard<std::mutex> lk(g_mu);
    g_out.clear();
    g_streams.clear();
}

void baseline(uint32_t gen) {
    if (!g_base) return;
    std::vector<uint8_t> v;
    if (!read_live(&v)) {
        NXLOG_W(kTag, "regions: no save root at the ask of save %u: its joiners get no catch-up", gen);
        return;
    }
    g_baselines[gen] = std::move(v);
    while (g_baselines.size() > kBaselines) g_baselines.erase(g_baselines.begin());
    NXLOG_I(kTag, "regions: baseline of save ask %u kept (%zu bytes)", gen, g_flat);
}

void stream(unsigned slot, uint32_t gen) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_streams.push_back({slot, gen});
}

void game_frame(bool stage_up) {
    if (!g_base || !stage_up) return;
    if (++g_frames % kScanFrames) return;
    std::vector<uint8_t> now;
    if (!read_live(&now)) return;
    ++g_scans;
    if (!g_ready) {
        g_shadow = std::move(now);
        g_ready = true;
        NXLOG_I(kTag, "regions: first scan: shadow copy taken (%zu bytes); changes from now on go to the clients", g_flat);
        return;
    }
    std::vector<proto::FieldRun> runs = diff(g_shadow, now, true);
    if (!runs.empty()) emit(-1, 0, std::move(runs), "changes to every streaming player");
    std::vector<std::pair<unsigned, uint32_t>> asks;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        asks.swap(g_streams);
    }
    for (const auto& [slot, gen] : asks) {
        auto it = g_baselines.find(gen);
        if (it == g_baselines.end()) {
            NXLOG_W(kTag, "regions: slot %u's snapshot came from save ask %u, whose baseline is gone: it gets every shared byte as its catch-up", slot, gen);
            std::vector<uint8_t> zero(g_flat, 0);
            std::vector<proto::FieldRun> all = diff(zero, now, false);
            emit(static_cast<int>(slot), proto::kFieldCatchUp, std::move(all), "full catch-up");
            continue;
        }
        std::vector<proto::FieldRun> c = diff(it->second, now, false);
        char what[96];
        std::snprintf(what, sizeof what, "catch-up of slot %u since save ask %u", slot, gen);
        if (c.empty()) NXLOG_I(kTag, "regions: %s: nothing changed", what);
        else emit(static_cast<int>(slot), proto::kFieldCatchUp, std::move(c), what);
    }
    g_shadow = std::move(now);
}

std::vector<Out> take() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<Out> v;
    v.swap(g_out);
    return v;
}

// The block holds a challenge's state byte (save root + kSaveChallenges + id * kChallengeSize, id 1..kChallengeMax). Those bytes are
// each player's own: every client lays its own claims over the world's copy (client/pkp_world_shared, the claims overlay), so they
// never match the server's (rig3 run 2: R+0x6fb186 client 03, server 04, a resync every 20 s that changed nothing).
static bool holds_claims(const Block& k) {
    const uint64_t first = L::kSaveChallenges + L::kChallengeSize, last = L::kSaveChallenges + uint64_t{L::kChallengeMax} * L::kChallengeSize;
    if (k.at + k.size <= first || k.at > last) return false;
    const uint64_t id = k.at <= first ? 1 : (k.at - L::kSaveChallenges + L::kChallengeSize - 1) / L::kChallengeSize;
    return id <= L::kChallengeMax && L::kSaveChallenges + id * L::kChallengeSize < uint64_t{k.at} + k.size;
}

bool shadow_digest(uint64_t* hash, std::vector<uint8_t>* hot_mask, uint32_t* seq) {
    if (!g_ready || g_shadow.size() != g_flat) return false;
    hot_mask->assign((g_blocks.size() + 7) / 8, 0);
    uint64_t h = proto::kFnvOffset;
    for (size_t b = 0; b < g_blocks.size(); ++b) {
        if (g_off[b] || holds_claims(g_blocks[b])) {
            (*hot_mask)[b >> 3] |= static_cast<uint8_t>(1u << (b & 7));
            continue;
        }
        const Block& k = g_blocks[b];
        // a player's own bytes (the camera, inside "contents, challenges, shop, histories") are each client's: hashed, they made every
        // client mismatch from its first camera turn (#1275: a resync every ~11 s)
        h = domains::hash_world(h, k.at, g_shadow.data() + k.flat, k.size);
    }
    *hash = h;
    *seq = g_seq;
    return true;
}

bool shadow_snapshot(std::vector<uint8_t>* flat, std::vector<uint8_t>* hot_mask) {
    if (!g_ready || g_shadow.size() != g_flat) return false;
    *flat = g_shadow;
    hot_mask->assign((g_blocks.size() + 7) / 8, 0);
    for (size_t b = 0; b < g_blocks.size(); ++b)
        if (g_off[b]) (*hot_mask)[b >> 3] |= static_cast<uint8_t>(1u << (b & 7));
    return true;
}

}  // namespace nxrt::games::pkp::world::server::regions
