// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Bigger Portal Pod (Key::PortalPod): 140 slots on seven pages in place of 80 on four.
//
// Every Portal Pod is container type 0x1b: slots 1308..1387 of the 1509 all towns share. No container type owns slots 1388..1447, so the
// pod takes them in. The game itself loads and saves all 1509 (0x61cd20), so what lies there stays in the save with the mod off, and
// shows again once it is on.
//
// The game asks for a container's slot count in three places that matter to a pod; the hooks change the answer there, not the table:
// in Link Play the game copies a pod of 80 into a fixed space (0x23a14c), so the count has to be 80 again.
//   storage_of  main+0x61aa34, mid: str w9, [x5]; w8 the type, w9 the count
//   slice_of    main+0x31d2f8, mid: str w9, [x3]; w8 the type, w9 the count
//   find_item   main+0x61b4c4, mid: stur w8, [x29, #-0x14]; x28 the type, w8 the count
//   page_count  main+0x1103c24, entry: (panel) -> pages; the game's own answer stops at 4
//
// While an item is held, the screen works on a copy of the container (room for 200 slots, 0xf61980) and writes it back whole, clearing
// every slot past the copy's length (0xf65578). So the count never changes between the two.
#include "mods/pkp_portal_pod.h"

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {
using guest::rd;

constexpr uint64_t kPageCount = M(0x1103c24), kPanelKind = 0xc0, kPanelType = 0xc1;
constexpr uint8_t kPod = 0x1b, kBoxPanel = 1;
constexpr uint32_t kSlots = 140, kPages = 7;   // 20 slots a page

struct Site {
    uint64_t at;
    uint8_t type, count;   // the registers
};
constexpr Site kSites[] = {{M(0x61aa34), 8, 9}, {M(0x31d2f8), 8, 9}, {M(0x61b4c4), 28, 8}};

uint64_t g_base;
bool g_ready, g_on;

int hook_count(::Ctx* c, uint64_t, void* user) {
    const Site& s = *static_cast<const Site*>(user);
    if (g_on && static_cast<uint8_t>(c->x[s.type]) == kPod) c->x[s.count] = kSlots;
    return 0;
}

int hook_page_count(::Ctx* c, uint64_t, void*) {
    const uint64_t panel = c->x[0];
    if (!g_on || rd<uint8_t>(panel + kPanelType) != kPod || rd<uint8_t>(panel + kPanelKind) != kBoxPanel) return 0;
    c->x[0] = kPages;
    return 1;
}

void frame(::Ctx* c) {
    if (!g_ready) return;
    const bool on = settings::live_bool(settings::Key::PortalPod) &&
                    !(guest::call(c, g_base + layout::kIsOnline, 0) & 1);
    if (on == g_on || rd<uint16_t>(g_base + layout::kItemTempFlag)) return;   // one byte per player: an item is held
    g_on = on;
    NXLOG_I("pod", "%s", on ? "140 slots" : "80 slots, as the game has it");
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    g_ready = in.hooks.add_entry(g_base + kPageCount, &hook_page_count);
    for (const Site& s : kSites) g_ready = g_ready && in.hooks.add_mid(g_base + s.at, &hook_count, const_cast<Site*>(&s));
    if (!g_ready) NXLOG_W("pod", "a hook was refused: off");
}
}  // namespace

const Feature kPortalPodFeature = {.name = "portal_pod", .install = &install, .game_frame = &frame};
}  // namespace nxrt::games::pkp
