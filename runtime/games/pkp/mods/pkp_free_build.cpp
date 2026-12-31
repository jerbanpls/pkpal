// SPDX-License-Identifier: GPL-3.0-or-later
// Free Building (Key::FreeBuild): a building order needs no materials and one helper, the builder.
//
// The kit's screen keeps two lists: the materials (written once as it opens, 0x1168d60) and the helpers (0x11693e0, right after it and
// again when a helper joins). Start is allowed when every material in the list is there and as many helpers are chosen as the screen
// asks for (0xfe45f0; the last check 0x1168a80 wants exactly that many). So the lists are cut short at the end of 0x11693e0:
//   kHelpersListed  main+0x116c5b4, mid: the one way out of 0x11693e0, x19 = the screen
//
// What is in the bag stays there; what was put in the kit before is used up as always. A kit that asks for one certain character keeps
// all its helpers. While no builder is near, the game's own helper list stays, as the screen has to say who is missing.
//
// The save's record of an order (0x66e888) has the builder, the start and the progress, but no materials and no number of helpers, and
// nothing after Start counts them again. So an order begun with this on goes on as any other with it off.
// Link Play: off, host and visitor.
#include "mods/pkp_free_build.h"

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {
using guest::ok;
using guest::rd;
using guest::wr;

constexpr uint64_t kHelpersListed = M(0x116c5b4);

// The screen: u8 order type, the two lists (pointer, u64 count), u32 helpers asked for.
constexpr uint64_t kOrderType = 0x05, kMaterialCount = 0x20, kHelpers = 0x210, kHelperCount = 0x218, kHelpersAsked = 0x1228;
constexpr uint32_t kMaterialOrders = 0x18f;   // the order types that ask for materials (0xba4fb0): 0..3, 7, 8

struct Helper {
    uint16_t id;
    uint8_t part_02[2];
    uint16_t certain;     // not 0: this place is for one certain character
    uint8_t part_06[8];
    uint8_t builder;      // the character here leads the work
    uint8_t part_0f[5];
};
static_assert(sizeof(Helper) == 0x14);

uint64_t g_base;

// Leaves the builder's place as the only one. False: the list stays as the game made it.
bool only_builder(uint64_t screen) {
    const uint64_t list = rd<uint64_t>(screen + kHelpers), count = rd<uint64_t>(screen + kHelperCount);
    if (count < 2 || count > 100 || !ok(list, count * sizeof(Helper))) return false;   // 100: the list's room
    uint64_t builder = count;
    for (uint64_t i = count; i-- > 0;) {
        const Helper h = rd<Helper>(list + i * sizeof(Helper));
        if (h.certain) return false;
        if (h.builder) builder = i;
    }
    if (builder == count) return false;
    wr(list, rd<Helper>(list + builder * sizeof(Helper)));
    wr<uint64_t>(screen + kHelperCount, 1);
    wr<uint32_t>(screen + kHelpersAsked, 1);
    return true;
}

int hook_helpers_listed(::Ctx* c, uint64_t, void*) {
    if (!settings::live_bool(settings::Key::FreeBuild) || guest::call(c, g_base + layout::kIsOnline, 0) & 1) return 0;
    const uint64_t screen = c->x[19];
    if (!ok(screen, kHelpersAsked + 4)) return 0;
    const uint8_t type = rd<uint8_t>(screen + kOrderType);
    if (type > 8 || !(kMaterialOrders >> type & 1)) return 0;
    const uint64_t materials = rd<uint64_t>(screen + kMaterialCount);
    const uint32_t asked = rd<uint32_t>(screen + kHelpersAsked);
    wr<uint64_t>(screen + kMaterialCount, 0);
    const bool one = only_builder(screen);
    NXLOG_I("build", "order type %u: %u materials left out, helpers %u -> %u", type, static_cast<unsigned>(materials), asked, one ? 1 : asked);
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    if (!in.hooks.add_mid(g_base + kHelpersListed, &hook_helpers_listed)) NXLOG_W("build", "the hook was refused: off");
}
}  // namespace

const Feature kFreeBuildFeature = {.name = "free_build", .install = &install};
}  // namespace nxrt::games::pkp
