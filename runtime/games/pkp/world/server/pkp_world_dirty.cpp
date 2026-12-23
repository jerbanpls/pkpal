// SPDX-License-Identifier: GPL-3.0-or-later
// World server: every cell the server's world changes (pkp_world_dirty.h).
#include "world/server/pkp_world_dirty.h"

#include <array>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_cells.h"

namespace nxrt::games::pkp::world::server::dirty {
namespace {

using proto::kTag;
namespace L = layout;

constexpr int kKinds = 6;
constexpr int kSweepKind = kKinds + 1;          // marks the sweep made (g_kind_marks' last entry)
constexpr unsigned kSweepLogged = 64;           // unmarked cells logged one by one per stage (the rest counted)
constexpr size_t kSweepReloadCells = 4096;      // more changed cells in one chunk between two sweeps: the chunk was loaded again

uint64_t g_base = 0;
std::mutex g_mu;
// shared (g_mu)
std::vector<uint32_t> g_marked;            // in first-mark order
std::unordered_set<uint32_t> g_marked_set;
uint64_t g_kind_marks[kSweepKind + 1] = {};   // per mark kind (then the cell writer's own entry, then the sweep)
std::unordered_map<uint32_t, uint64_t> g_recent;   // cell word -> the frame of its last game mark (the sweep skips those)
proto::CellDelta g_out;
std::map<uint32_t, proto::CellRow> g_sent;   // cell word -> the last row sent for it (the replay)
// game thread
bool g_was_up = false;
uint64_t g_dropped = 0, g_rows = 0, g_same = 0, g_unloaded = 0, g_frames_with_rows = 0;
uint64_t g_frame = 0;

// #1268: the sweep. Not every cell writer of the game goes through the mark or the cell writer (field grass 0x03 turning to dry field
// grass 0x51 never did: o.unmarked-dry-grass-cells), and a change no client is told about drifts every client until its digest resyncs
// the chunk. Once a frame one loaded chunk is compared with the copy the sweep took of it last time; a cell that changed with no game
// mark since the chunk's last sweep is marked here (the delta then goes out the usual way) and logged: its writer is unknown, the log
// names the block before / after and where, and the stop line counts each (before, after) pair, so the writer can be found.
struct Shadow {
    uint16_t column = 0xffff;      // the chunk map index the slot held when the copy was taken (a new column: a new copy)
    std::vector<uint8_t> bytes;    // layout::kChunkBytes
};
std::array<Shadow, L::kChunkSlots> g_shadow;
uint16_t g_sweep_next = 0;
uint64_t g_sweep_cycle_frames = L::kChunkSlots;
uint64_t g_unmarked = 0, g_unmarked_logged = 0, g_sweeps = 0;
std::map<std::pair<uint16_t, uint16_t>, uint64_t> g_unmarked_kinds;   // (block before, block after) -> count

void mark(uint32_t word, int kind) {
    std::lock_guard<std::mutex> lk(g_mu);
    ++g_kind_marks[kind];
    if (kind != kSweepKind) g_recent[word] = g_frame;
    if (g_marked_set.insert(word).second) g_marked.push_back(word);
}

void sweep_reset() {
    for (Shadow& s : g_shadow) {
        s.column = 0xffff;
        s.bytes.clear();
        s.bytes.shrink_to_fit();
    }
    std::lock_guard<std::mutex> lk(g_mu);
    g_recent.clear();
}

// One chunk slot compared with its copy; every cell changed since with no game mark in the last two sweep cycles is marked.
void sweep_one() {
    const uint64_t w = cells::world(g_base);
    if (!w) return;
    const uint64_t map = guest::rd<uint64_t>(w + L::kWorldChunkMap), base = guest::rd<uint64_t>(w + L::kWorldCells);
    if (!guest::ok(map, L::kChunkColumns * 2) || !base) return;
    const uint16_t slot = g_sweep_next;
    g_sweep_next = static_cast<uint16_t>((g_sweep_next + 1) % L::kChunkSlots);
    uint16_t column = 0xffff;
    for (uint32_t i = 0; i < L::kChunkColumns && column == 0xffff; ++i)
        if (guest::rd<uint16_t>(map + i * 2) == slot) column = static_cast<uint16_t>(i);
    Shadow& sh = g_shadow[slot];
    const uint64_t a = base + uint64_t{slot} * L::kChunkBytes;
    if (column == 0xffff || !guest::ok(a, L::kChunkBytes)) {
        sh.column = 0xffff;
        sh.bytes.clear();
        return;
    }
    const uint8_t* now = reinterpret_cast<const uint8_t*>(a);
    if (sh.column != column || sh.bytes.size() != L::kChunkBytes) {
        sh.column = column;
        sh.bytes.assign(now, now + L::kChunkBytes);
        return;
    }
    ++g_sweeps;
    if (std::memcmp(now, sh.bytes.data(), L::kChunkBytes) == 0) return;
    const int cx = (column % 64) * 32, cz = (column / 64) * 32;
    size_t changed = 0;
    for (size_t i = 0; i + 3 <= L::kChunkBytes; i += 3) changed += std::memcmp(now + i, sh.bytes.data() + i, 3) != 0;
    if (changed > kSweepReloadCells) {   // the slot was filled again (a load), not drift: a new copy, nothing marked
        NXLOG_I(kTag, "dirty: sweep: chunk slot %u (column %u): %zu cells differ from its copy: taken as a reload, nothing marked", slot, column,
                changed);
        sh.bytes.assign(now, now + L::kChunkBytes);
        return;
    }
    unsigned found = 0;
    for (size_t i = 0; i + 3 <= L::kChunkBytes; i += 3) {
        if (std::memcmp(now + i, sh.bytes.data() + i, 3) == 0) continue;
        const size_t idx = i / 3;
        const int x = cx + static_cast<int>(idx & 31), z = cz + static_cast<int>((idx >> 5) & 31), y = static_cast<int>(idx >> 10);
        const uint32_t word = proto::cell_word(x, y, z);
        bool marked = false;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            const auto it = g_recent.find(word);
            marked = it != g_recent.end() && g_frame - it->second <= 2 * g_sweep_cycle_frames;
            if (marked) g_recent.erase(it);
        }
        if (marked) continue;
        const uint16_t before = static_cast<uint16_t>(sh.bytes[i] | (sh.bytes[i + 1] << 8)), after = static_cast<uint16_t>(now[i] | (now[i + 1] << 8));
        ++g_unmarked;
        ++g_unmarked_kinds[{static_cast<uint16_t>(before & 0x7ff), static_cast<uint16_t>(after & 0x7ff)}];
        if (g_unmarked_logged < kSweepLogged) {
            ++g_unmarked_logged;
            NXLOG_I(kTag, "dirty: sweep: cell (%d,%d,%d) changed with no game mark: 0x%04x b2 %02x -> 0x%04x b2 %02x (block 0x%x -> 0x%x, chunk slot %u): "
                          "marked here for every client",
                    x, y, z, before, sh.bytes[i + 2], after, now[i + 2], before & 0x7ff, after & 0x7ff, slot);
        }
        mark(word, kSweepKind);
        ++found;
    }
    sh.bytes.assign(now, now + L::kChunkBytes);
    if (found)
        NXLOG_I(kTag, "dirty: sweep: chunk slot %u (column %u): %u cells changed with no game mark (%llu this stage, %llu logged one by one)", slot,
                column, found, static_cast<unsigned long long>(g_unmarked), static_cast<unsigned long long>(g_unmarked_logged));
}

std::string unmarked_line() {
    std::string s;
    char t[48];
    for (const auto& [k, n] : g_unmarked_kinds) {
        std::snprintf(t, sizeof t, "%s0x%x->0x%x x%llu", s.empty() ? "" : ", ", k.first, k.second, static_cast<unsigned long long>(n));
        s += t;
    }
    return s.empty() ? "none" : s;
}

int on_mark(::Ctx* c, uint64_t, void*) {
    const uint64_t p = c->x[1];
    const uint32_t kind = static_cast<uint32_t>(c->x[2]);
    if (!g_base || !guest::ok(p, 4) || kind >= kKinds) return 0;
    mark(guest::rd<uint32_t>(p), static_cast<int>(kind));
    return 0;
}

int on_writer(::Ctx* c, uint64_t, void*) {
    if (!g_base) return 0;
    mark(proto::cell_word(static_cast<int>(static_cast<int32_t>(c->x[1])), static_cast<int>(static_cast<int32_t>(c->x[2])),
                          static_cast<int>(static_cast<int32_t>(c->x[3]))),
         kKinds);
    return 0;
}

std::string kinds_line() {
    std::string s;
    char t[48];
    for (int k = 0; k <= kSweepKind; ++k) {
        if (!g_kind_marks[k]) continue;
        std::snprintf(t, sizeof t, "%s%s %llu", s.empty() ? "" : ", ",
                      k == kKinds ? "writer" : k == kSweepKind ? "sweep (unmarked)" : ("kind " + std::to_string(k)).c_str(),
                      static_cast<unsigned long long>(g_kind_marks[k]));
        s += t;
    }
    return s.empty() ? "none" : s;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    hooks.add_entry(base + L::kCellMark, &on_mark);
    hooks.add_entry(base + L::kCellWriter, &on_writer);
    NXLOG_I(kTag, "dirty: up (the cell mark 0x%llx and the cell writer 0x%llx feed the cell deltas; at most %zu rows a frame)",
            static_cast<unsigned long long>(L::kCellMark), static_cast<unsigned long long>(L::kCellWriter), kRowsPerFrame);
}

void stop() {
    std::lock_guard<std::mutex> lk(g_mu);
    NXLOG_I(kTag, "dirty: stop: %llu rows sent over %llu frames, %llu marked cells unchanged, %llu not loaded, %llu marks before a stage; marks "
                  "by kind: %s; replay %zu cells; this stage's sweep: %llu cells with no game mark [%s]",
            static_cast<unsigned long long>(g_rows), static_cast<unsigned long long>(g_frames_with_rows), static_cast<unsigned long long>(g_same),
            static_cast<unsigned long long>(g_unloaded), static_cast<unsigned long long>(g_dropped), kinds_line().c_str(), g_sent.size(),
            static_cast<unsigned long long>(g_unmarked), unmarked_line().c_str());
    g_recent.clear();
    g_marked.clear();
    g_marked_set.clear();
    g_out = {};
    g_sent.clear();
    g_base = 0;
}

void game_frame(::Ctx* c, bool stage_up) {
    if (!g_base) return;
    ++g_frame;
    if (!stage_up && g_was_up) {
        NXLOG_I(kTag, "dirty: sweep: the stage went down after %llu chunk sweeps: %llu cells changed with no game mark [%s]",
                static_cast<unsigned long long>(g_sweeps), static_cast<unsigned long long>(g_unmarked), unmarked_line().c_str());
        sweep_reset();
        g_unmarked = g_unmarked_logged = g_sweeps = 0;
        g_unmarked_kinds.clear();
    }
    if (stage_up && g_was_up) {
        if (g_sweep_next == 0) {   // a cycle: game marks older than two cycles are no longer the sweep's concern
            std::lock_guard<std::mutex> lk(g_mu);
            for (auto it = g_recent.begin(); it != g_recent.end();)
                it = g_frame - it->second > 2 * g_sweep_cycle_frames ? g_recent.erase(it) : std::next(it);
        }
        sweep_one();
    }
    std::vector<uint32_t> work;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!stage_up) {
            g_dropped += g_marked.size();
            g_marked.clear();
            g_marked_set.clear();
            if (g_was_up && (!g_sent.empty() || !g_out.rows.empty()))   // P7: an area move; the old area's cells are in its STGDAT now
                NXLOG_I(kTag, "dirty: the stage went down: the replay of %zu cells and %zu unsent rows of the old area dropped", g_sent.size(),
                        g_out.rows.size());
            g_sent.clear();
            g_out.rows.clear();
            g_was_up = false;
            return;
        }
        const size_t n = g_marked.size() < kRowsPerFrame ? g_marked.size() : kRowsPerFrame;
        work.assign(g_marked.begin(), g_marked.begin() + static_cast<std::ptrdiff_t>(n));
        g_marked.erase(g_marked.begin(), g_marked.begin() + static_cast<std::ptrdiff_t>(n));
        for (uint32_t w : work) g_marked_set.erase(w);
    }
    if (!g_was_up) {
        g_was_up = true;
        NXLOG_I(kTag, "dirty: a stage is up: %llu marks before it dropped (the stage's own load); marks by kind so far: %s",
                static_cast<unsigned long long>(g_dropped), kinds_line().c_str());
    }
    if (work.empty()) return;
    std::vector<proto::CellRow> rows;
    for (uint32_t w : work) {
        proto::CellRow r;
        r.word = w;
        r.flags = cells::kFlagRecord;
        if (!cells::serialize(c, g_base, w, r.flags, &r.bytes)) {
            ++g_unloaded;
            NXLOG_I(kTag, "dirty: cell (%d,%d,%d) marked but not loaded on the server: not sent", r.x(), r.y(), r.z());
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(g_mu);
            auto it = g_sent.find(w);
            if (it != g_sent.end() && it->second.bytes == r.bytes) {
                ++g_same;
                continue;
            }
            g_sent[w] = r;
        }
        uint16_t cell = 0;
        uint8_t b2 = 0;
        cells::read(cells::world(g_base), r.x(), r.y(), r.z(), &cell, &b2);
        const uint16_t part = r.bytes.size() >= 0xc ? static_cast<uint16_t>(r.bytes[0xa] | (r.bytes[0xb] << 8)) : 0;
        if (rows.size() < 64)
            NXLOG_I(kTag, "dirty: cell (%d,%d,%d) now 0x%04x b2 %02x (block 0x%x, anchored part 0x%x): %zu bytes to every client", r.x(), r.y(),
                    r.z(), cell, b2, cell & 0x7ff, part, r.bytes.size());
        rows.push_back(std::move(r));
    }
    if (rows.empty()) return;
    g_rows += rows.size();
    ++g_frames_with_rows;
    if (rows.size() >= 64) NXLOG_I(kTag, "dirty: %zu changed cells this frame (the first 64 logged)", rows.size());
    std::lock_guard<std::mutex> lk(g_mu);
    g_out.rows.insert(g_out.rows.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
}

bool take(proto::CellDelta* out) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_out.rows.empty()) return false;
    *out = std::move(g_out);
    g_out = {};
    return true;
}

proto::CellDelta replay() {
    std::lock_guard<std::mutex> lk(g_mu);
    proto::CellDelta d;
    for (const auto& [w, r] : g_sent) d.rows.push_back(r);
    return d;
}

}  // namespace nxrt::games::pkp::world::server::dirty
