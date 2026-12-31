// SPDX-License-Identifier: GPL-3.0-or-later
// Item Finder (pkp_item_finder.h). No hook: the Settings tab starts a reading, the frame step does it, the tab asks for an item.
//
// How the game keeps boxes (main 3.0.0, static reading):
//  * A box is a record of its container type (kCabinetRecords, 0x7da6b0..0x7da6cc: one load from the save root), with its cell. The
//    record's number within the type is the slice of slots it opens (0x3762a8, 0x61aa38). 0x61a9c4 gives the store and the slice.
//  * The furniture a box is (chest, closet, refrigerator) is the part placed at that cell (0x7daf4c..0x7dafcc); 0x11958 gives its item.
//  * The Portal Pod's type has one slice for every pod (0x61aa3c), in the store that all towns share; so has the Cheaters Chest's.
//  * Box Tabs keeps a tab's items in the slice of a number no box has: they count for the box that shows the tab.
//  * Cells to places: 0x2ed714. The local player's place is in the save (0x3129c8: save root + kSavePosition).
//  * Right of the camera is (-z, x) of its look: the game turns the stick so (0xae74c4..0xae74e4, up is negative there).
#include "ui/pkp_item_finder.h"

#include <algorithm>
#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "core/pkp_parts.h"
#include "nxrt/log.h"
#include "ui/pkp_box_tabs_storage.h"
#include "ui/pkp_cheats.h"
#include "ui/pkp_options_model.h"

namespace nxrt::games::pkp::item_finder {
namespace {

using guest::rd;

constexpr const char* kTag = "item_finder";
constexpr int kSlotsPerFrame = 4096, kNamesPerFrame = 64;
constexpr int kMaxItems = 4096;   // the game has about 3,900 named items

struct Kind {
    uint8_t type;
    const char* shared;   // the name of a box with the same items in every town; null: each box has its own
};
constexpr uint8_t kChestType = 8;   // mods/pkp_cheaters_chest.cpp
constexpr Kind kKinds[] = {
    {1, nullptr},      // storage boxes, chests, closets, shelves, refrigerators, coolers
    {2, nullptr},      // big storage boxes
    {0x10, nullptr},   // community box
    {0x15, nullptr},   // picnic basket
    {0x1d, nullptr},   // garbage bins
    {0x1e, nullptr},   // safe
    {0x22, nullptr},   // accessory case
    {0x1b, "Portal Pod"},
    {kChestType, "Cheaters Chest"},
};
constexpr int kKindCount = static_cast<int>(sizeof kKinds / sizeof kKinds[0]);

enum class Step : uint8_t { Idle, Boxes, Names, Done };
struct Cursor { int kind = 0; uint32_t id = 0; };

uint64_t g_base = 0;
Step g_step = Step::Idle;
Cursor g_at;                                         // Boxes: where the reading goes on
uint32_t g_next = 0;                                 // Names: the next item number
uint8_t g_seen[layout::kItemHistoryMax / 8];         // a bit per item number: in some box
uint64_t g_items[kMaxItems];                         // the name's first six bytes, then the number: sorts by name
int g_count = 0;
uint32_t g_in_box[layout::kCabinetRecordCount];      // a search: how many of the item, by box record
int g_logs = 0;

uint64_t save() { return guest::deref(g_base + layout::kSaveRoot); }

bool own_town(::Ctx* c) {
    uint8_t stage = 0;
    return on() && cheats::own_save(c) && guest::read(guest::deref(g_base + layout::kGameState) + layout::kStateStage, stage) &&
           stage && stage != layout::kStageCloudIsland && stage != layout::kStageDreamIsland && stage != layout::kStageDreamOffline;
}

uint32_t table(uint64_t at, uint8_t type) { return rd<uint16_t>(g_base + at + 2 * type); }

uint64_t record(uint8_t type, uint32_t id) {
    return save() + layout::kCabinetRecords + (table(layout::kCabinetBases, type) + id) * layout::kCabinetRecordSize;
}

// The box that shows the slots of number `id`; -1 when none does.
int box_of(const Kind& k, uint32_t id, uint32_t count) {
    const auto placed = [&](uint32_t i) { return (rd<uint8_t>(record(k.type, i) + layout::kCabinetFlags) & layout::kCabinetOccupied) != 0; };
    if (k.shared || placed(id)) return static_cast<int>(id);
    if (k.type > 2 || !settings::live_bool(settings::Key::BoxTabs)) return -1;
    const uint32_t box = box_tabs::box_of_tab(k.type, count, id);
    return placed(box) ? static_cast<int>(box) : -1;
}

// Calls f(record number, item, count) for every filled slot, from `at` on, until about `slots` are read. True at the end.
template <class F> bool walk(::Ctx* c, Cursor& at, int slots, F&& f) {
    for (; at.kind < kKindCount; ++at.kind, at.id = 0) {
        const Kind& k = kKinds[at.kind];
        if (k.type == kChestType && !(settings::live_bool(settings::Key::CheatersChest))) continue;
        const uint64_t sp = guest::scratch(c), first = sp + 0x10, size = sp + 0x14;
        const uint64_t store = guest::call_n<6>(c, g_base + layout::kStoreSlice, {0, k.type, 0, 0, first, size}, sp);
        const uint32_t n = rd<uint32_t>(size), boxes = k.shared ? 1 : table(layout::kCabinetCounts, k.type);
        const uint64_t begin = store + rd<uint32_t>(first) * items::kSlotSize;
        if (!store || !guest::ok(begin, uint64_t{boxes} * n * items::kSlotSize) || !guest::ok(record(k.type, 0), boxes * layout::kCabinetRecordSize))
            continue;
        for (; at.id < boxes; ++at.id) {
            if (slots <= 0) return false;
            --slots;
            const int box = box_of(k, at.id, boxes);
            if (box < 0) continue;
            slots -= static_cast<int>(n);
            for (uint32_t i = 0; i < n; ++i) {
                const auto p = rd<uint64_t>(begin + (uint64_t{at.id} * n + i) * items::kSlotSize + items::kSlotPayload);
                const uint32_t id = items::id_of(p), count = items::count_of(p);
                if (id && id <= layout::kItemIdMax && count) f(table(layout::kCabinetBases, k.type) + static_cast<uint32_t>(box), id, count);
            }
        }
    }
    return true;
}

// The items seen, a few a frame: those with a name go into the list.
bool read_names(::Ctx* c) {
    for (int left = kNamesPerFrame; g_next <= layout::kItemIdMax; ++g_next) {
        if (!(g_seen[g_next >> 3] >> (g_next & 7) & 1)) continue;
        if (left-- == 0) return false;
        char text[64];
        name(c, g_next, text, sizeof text);
        if (!text[0] || g_count == kMaxItems) continue;
        uint64_t key = 0;
        for (int i = 0, end = 0; i < 6; ++i) {
            end |= !text[i];
            key = key << 8 | (end ? 0 : static_cast<uint8_t>(text[i]));
        }
        g_items[g_count++] = key << 16 | g_next;
    }
    std::sort(g_items, g_items + g_count);
    return true;
}

void advance(::Ctx* c) {
    if (g_step == Step::Idle || g_step == Step::Done) return;
    if (!own_town(c)) {
        g_step = Step::Idle;
        return;
    }
    if (g_step == Step::Boxes) {
        const auto seen = [](uint32_t, uint32_t id, uint32_t) { g_seen[id >> 3] |= static_cast<uint8_t>(1 << (id & 7)); };
        if (walk(c, g_at, kSlotsPerFrame, seen)) g_step = Step::Names;
        return;
    }
    if (!read_names(c)) return;
    g_step = Step::Done;
    NXLOG_I(kTag, "%d different items in this town's boxes", g_count);
}

uint32_t room_at(::Ctx* c, const float (&pos)[3]) {
    const uint64_t sp = guest::scratch(c);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, sizeof pos);
    return static_cast<uint32_t>(guest::call(c, g_base + layout::kRoomAt, sp + 0x10, 0, 0, 0, 0, sp));
}

struct Player {
    float pos[3] = {}, look_x = 0, look_z = 0;
    uint32_t room = 0;

    explicit Player(::Ctx* c) {
        guest::read(save() + layout::kSavePosition, pos, sizeof pos);
        room = room_at(c, pos);
        const uint64_t camera = guest::deref(g_base + layout::kCameraManager) + layout::kFollowCamera;
        float at[3] = {}, eye[3] = {};
        if (!guest::read(camera + layout::kCameraLook, at, sizeof at) || !guest::read(camera + layout::kCameraEye, eye, sizeof eye)) return;
        look_x = at[0] - eye[0], look_z = at[2] - eye[2];
    }
    Where toward(float dx, float dz) const {
        constexpr float kTan = 0.41421356f;   // of 22.5 degrees: half of one of the eight directions
        const float ahead = dx * look_x + dz * look_z, right = dz * look_x - dx * look_z;
        const float a = __builtin_fabsf(ahead), r = __builtin_fabsf(right);
        if (r <= a * kTan) return ahead >= 0 ? Where::Ahead : Where::Behind;
        if (a <= r * kTan) return right > 0 ? Where::Right : Where::Left;
        return ahead > 0 ? (right > 0 ? Where::AheadRight : Where::AheadLeft) : (right > 0 ? Where::BehindRight : Where::BehindLeft);
    }
};

struct Cell { uint32_t x, y, z; };
Cell cell_of(uint64_t rec) {
    return {rd<uint16_t>(rec + layout::kCabinetCellX), rd<uint16_t>(rec + layout::kCabinetCellY), rd<uint16_t>(rec + layout::kCabinetCellZ)};
}

void place(::Ctx* c, const Player& player, uint64_t rec, Box* out) {
    const Cell at = cell_of(rec);
    const float pos[3] = {static_cast<float>(at.x) * 100 - 102350, static_cast<float>(at.y) * 100, static_cast<float>(at.z) * 100 - 102350};
    if (const uint32_t room = room_at(c, pos); room != player.room) {   // rooms are off the town's map: no distance
        out->where = room ? Where::Indoors : Where::Outdoors;
        return;
    }
    const float dx = pos[0] - player.pos[0], dz = pos[2] - player.pos[2];
    out->blocks = static_cast<uint32_t>(__builtin_sqrtf(dx * dx + dz * dz) / 100 + 0.5f);
    out->up = static_cast<int>(at.y) - static_cast<int>((player.pos[1] + 1) / 100);
    out->where = player.toward(dx, dz);
}

// Shared boxes first, then by distance, those in another building last.
uint32_t order(const Box& b) { return b.where == Where::EveryTown ? 0 : b.where >= Where::Indoors ? ~0u : b.blocks + 1; }

void furniture_name(::Ctx* c, uint64_t rec, char* out, size_t len) {
    const Cell at = cell_of(rec);
    const uint64_t part = parts::record_at(c, g_base, at.x, at.y, at.z);
    const uint64_t id = part ? guest::call(c, g_base + layout::kPartItem, rd<uint32_t>(part + 4) & 0xfff) & 0xffff : 0;
    out[0] = 0;
    if (id) name(c, static_cast<uint32_t>(id), out, len);
    if (!out[0]) std::memcpy(out, "Box", 4);
}

void game_frame(::Ctx* c) { advance(c); }
void install(const FeatureInstall& in) { g_base = in.base; }

}  // namespace

void start() {
    g_step = Step::Boxes;
    g_at = {};
    g_next = 1;
    g_count = 0;
    std::memset(g_seen, 0, sizeof g_seen);
}

bool ready(::Ctx* c) {
    if (g_step == Step::Idle) start();   // switched on since the screen opened
    while (g_step == Step::Boxes || g_step == Step::Names) advance(c);
    return g_step == Step::Done && own_town(c);
}

int items() { return g_count; }
uint32_t item(int i) { return i >= 0 && i < g_count ? static_cast<uint32_t>(g_items[i] & 0xffff) : 0; }

void name(::Ctx* c, uint32_t id, char* out, size_t len) {
    items::plain_name(c, g_base, id, out, len);
    for (char* p = out; *p; ++p)
        if ((p == out || p[-1] == ' ') && *p >= 'a' && *p <= 'z') *p = static_cast<char>(*p - 'a' + 'A');
}

void find(::Ctx* c, uint32_t id, Found* out) {
    std::memset(out, 0, sizeof *out);
    if (!id || !own_town(c)) return;
    std::memset(g_in_box, 0, sizeof g_in_box);
    Cursor from;
    walk(c, from, 1 << 30, [id](uint32_t rec, uint32_t held, uint32_t count) { if (held == id && rec < layout::kCabinetRecordCount) g_in_box[rec] += count; });

    const Player player(c);
    uint64_t recs[kShown] = {};
    for (const Kind& k : kKinds) {
        const uint32_t boxes = k.shared ? 1 : table(layout::kCabinetCounts, k.type), base = table(layout::kCabinetBases, k.type);
        for (uint32_t i = 0; i < boxes; ++i) {
            const uint32_t count = g_in_box[base + i];
            if (!count) continue;
            ++out->boxes;
            out->total += count;
            Box b{};
            b.count = count;
            const uint64_t rec = record(k.type, i);
            if (k.shared) {
                b.where = Where::EveryTown;
                options_detail::put_str(b.name, b.name + sizeof b.name, k.shared);
            } else {
                place(c, player, rec, &b);
            }
            int at = out->shown;
            while (at > 0 && order(b) < order(out->box[at - 1])) --at;
            if (at == kShown) continue;
            out->shown = std::min(out->shown + 1, kShown);
            for (int m = out->shown - 1; m > at; --m) out->box[m] = out->box[m - 1], recs[m] = recs[m - 1];
            out->box[at] = b, recs[at] = k.shared ? 0 : rec;
        }
    }
    for (int i = 0; i < out->shown; ++i)
        if (recs[i]) furniture_name(c, recs[i], out->box[i].name, sizeof out->box[i].name);
    if (g_logs >= 40) return;
    ++g_logs;
    const Box& b = out->box[0];
    NXLOG_I(kTag, "item %u: %u in %d boxes; first: %u in \"%s\", %u blocks, direction %d, %d up (player %d %d %d, look %d %d)", id, out->total,
            out->boxes, b.count, b.name, b.blocks, static_cast<int>(b.where), b.up, static_cast<int>(player.pos[0]),
            static_cast<int>(player.pos[1]), static_cast<int>(player.pos[2]), static_cast<int>(player.look_x), static_cast<int>(player.look_z));
}

}  // namespace nxrt::games::pkp::item_finder

namespace nxrt::games::pkp {
const Feature kItemFinderFeature = {.name = "item_finder", .install = &item_finder::install, .game_frame = &item_finder::game_frame};
}  // namespace nxrt::games::pkp
