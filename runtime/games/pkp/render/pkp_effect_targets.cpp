// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: an effect part that is started again keeps the render targets it already made.
//
// The game starts an effect by starting its parts in list order. When a part answers "not ready" the whole list runs again from the top
// (seen once in a probe; not known to be behind every burst). A part that has started must then do nothing, and one class does not: its
// start makes five targets, writes them over the last five and answers "done". Each extra run leaks a set (14 MiB at 2400x1080) for good.
// In a counted bad start on a phone there were 94 extra sets (1325 MiB); about 1 start in 25 there had extra ones. The render-target pool
// (pkp_gfx_heap.h), which the world's textures share, was then full before the world had loaded. With 70 forced extra runs the game
// stayed on a black loading screen in 10 of 10 starts; with the fix below it loaded in 6 of 6.
//
// A function of ours takes the place of that start: no hook site in the lifted code, and nothing to set up again. It goes in when the
// graphics init runs (a site the pools' hook already has), before the game has made any effect. Ours answers "done" without making
// targets only when all five are there, with the sizes the game's start would give them now. It still starts the base class first, as the
// game's does. In every other case (first start, after a free, a failed target, a new render size) the game's start runs as it is.
#include "render/pkp_effect_targets.h"
#include "core/pkp_game_version.h"
#include "core/pkp_guest.h"
#include "core/pkp_site_check.h"

#include <array>
#include <atomic>
#include <cstdio>

#include "nxrt/log.h"

namespace nxrt::games::pkp {

namespace {

using guest::ok;
using guest::rd;
using guest::wr;

constexpr const char* kTag = "pkp";

constexpr uint64_t kGraphicsInit = M(0x12754d8);   // mid: the call of the graphics init (pkp_gfx_heap.cpp hooks it too; both return 0)
constexpr uint64_t kStartSlot = M(0x33f13c8);      // the one place the class's start is called through
constexpr uint64_t kStart = M(0x966d9c);           // what it holds: start(part, x1, frame, failed flag) -> done
constexpr uint64_t kBaseStart = M(0x271dfe0);      // the base class's start, the first call in kStart
constexpr uint64_t kBaseCall = 0x1c;               // ... at kStart + this

// The part: its five targets. A target: its width and height, two u16. (Not the kind of object kStart reads the full size from.)
constexpr uint64_t kTargets = 0x260;
constexpr int kTargetCount = 5;
constexpr uint64_t kTargetSize = 0x40;
constexpr uint64_t kBoundSize = 0x58;   // of the bound target: two u32
// The frame's render context, its device, the device's passes (the one being recorded and its bound target) and the context's own size:
// kStart takes the full size from the bound target, and from the context when none is bound.
constexpr uint64_t kFrameContext = 0xf0, kContextDevice = 0x18, kContextW = 0x658;
constexpr uint64_t kDevicePasses = 0x2958, kDevicePass = 0x2964, kPassSize = 0x268, kPassTarget = 0x10;

struct Size {
    uint32_t w = 0, h = 0;
    bool operator==(const Size&) const = default;
};
// kStart's 40% of a side: half of it in whole pixels, times 0.8, cut to whole pixels.
constexpr uint32_t part_of(uint32_t side) { return static_cast<uint32_t>(static_cast<float>(side >> 1) * 0.8f); }
static_assert(part_of(2400) == 960 && part_of(1080) == 432);   // the sizes a census of the pool showed at 2400x1080

struct State {
    uint64_t base = 0, thunk = 0;
    std::atomic<bool> tried{false}, on{false};
    std::atomic<uint64_t> kept{0}, logged{0}, remade{0};
};
State& st() {
    static State s;
    return s;
}

// The full size kStart would use now; {0, 0} when a pointer on the way is not one.
Size full_size(uint64_t frame) {
    uint64_t context = 0, device = 0, passes = 0;
    int32_t pass = -1;
    if (!guest::read(frame + kFrameContext, context) || !guest::read(context + kContextDevice, device) || !guest::read(device + kDevicePass, pass) ||
        !guest::read(device + kDevicePasses, passes))
        return {};
    Size s;
    if (pass >= 0 && passes) {
        const uint64_t p = passes + static_cast<uint64_t>(pass) * kPassSize;
        if (!ok(p, kPassTarget + 8)) return {};
        const uint64_t target = rd<int32_t>(p) >= 1 ? rd<uint64_t>(p + kPassTarget) : 0;
        if (target) return guest::read(target + kBoundSize, s) ? s : Size{};
    }
    return guest::read(context + kContextW, s) ? s : Size{};
}

// Whether all five targets of the part are there with the sizes kStart would make now. *any: at least one is there.
bool has_its_targets(uint64_t part, uint64_t frame, bool* any) {
    uint64_t t[kTargetCount] = {};
    if (!guest::read(part + kTargets, t)) return false;
    int n = 0;
    for (const uint64_t p : t) n += p != 0;
    *any = n != 0;
    if (n != kTargetCount) return false;
    const Size full = full_size(frame);
    if (!full.w || !full.h) return false;
    const Size small{part_of(full.w), part_of(full.h)};
    const Size want[kTargetCount] = {{4, 4}, full, small, {full.w, small.h}, small};
    for (int i = 0; i < kTargetCount; ++i) {
        std::array<uint16_t, 2> is{};
        if (!guest::read(t[i] + kTargetSize, is) || Size{is[0], is[1]} != want[i]) return false;
    }
    return true;
}

// The class's start, in its place.
void start_part(::Ctx* c) {
    State& s = st();
    const std::array<uint64_t, 4> args = {c->x[0], c->x[1], c->x[2], c->x[3]};
    bool any = false;
    if (has_its_targets(args[0], args[2], &any)) {
        guest::call_n<4>(c, s.base + kBaseStart, args);   // its answer does not count in the game's start either
        s.kept.fetch_add(1, std::memory_order_relaxed);
        c->x[0] = 1;
        return;
    }
    if (any && s.remade.fetch_add(1, std::memory_order_relaxed) < 8)
        NXLOG_I(kTag, "effect targets: a part is started again with other targets than it needs now (a new size, or one is missing): made again");
    c->x[0] = guest::call_n<4>(c, s.base + kStart, args);
}

// Puts `to` in the slot when it holds `from`. The page may be read-only.
bool swap_slot(uint64_t slot, uint64_t from, uint64_t to) {
    if (!ok(slot, 8) || rd<uint64_t>(slot) != from) return false;
    const uint64_t page = slot & ~(mem::kPage - 1);
    const bool read_only = !(mem::map_at(slot).perm & 2u);
    if (read_only && !mem::protect(page, mem::kPage, mem::Prot::RW)) return false;
    wr<uint64_t>(slot, to);
    if (read_only) mem::protect(page, mem::kPage, mem::Prot::R);
    return true;
}

int hook_graphics_init(::Ctx*, uint64_t, void*) {
    State& s = st();
    if (s.tried.exchange(true)) return 0;
    const uint64_t start = s.base + kStart, call = start + kBaseCall;
    if (!ok(call, 4) || rd<uint32_t>(start) != kPacibsp || !is_bl_to(rd<uint32_t>(call), kStart + kBaseCall, kBaseStart)) {
        NXLOG_W(kTag, "effect targets: off: main+0x%llx is not the expected function", static_cast<unsigned long long>(kStart));
        return 0;
    }
    s.thunk = hle_register("pkp_effect_part_start", &start_part);
    s.on = s.thunk && swap_slot(s.base + kStartSlot, start, s.thunk);
    if (s.on) NXLOG_I(kTag, "effect targets: a part that is started again keeps its targets");
    else NXLOG_W(kTag, "effect targets: off: main+0x%llx could not be set", static_cast<unsigned long long>(kStartSlot));
    return 0;
}

void install(const FeatureInstall& in) {
    State& s = st();
    s.base = in.base;
    in.hooks.add_mid(in.base + kGraphicsInit, &hook_graphics_init);
}

void remove() {
    State& s = st();
    if (s.on.exchange(false)) swap_slot(s.base + kStartSlot, s.thunk, s.base + kStart);
    s.tried = false;
}

// The repeats come in one burst at a load: one line per burst, a frame later, and a limit for the whole session.
void frame(bool, double, play::GameFrame*) {
    State& s = st();
    const uint64_t kept = s.kept.load(std::memory_order_relaxed), logged = s.logged.load(std::memory_order_relaxed);
    if (kept == logged) return;
    s.logged.store(kept, std::memory_order_relaxed);
    static int lines = 0;
    if (lines++ < 16)
        NXLOG_I(kTag, "effect targets: %llu repeated starts kept their targets (%llu so far)", static_cast<unsigned long long>(kept - logged),
                static_cast<unsigned long long>(kept));
}

void status_text(char* buf, size_t n) {
    const uint64_t kept = st().kept.load(std::memory_order_relaxed);
    if (kept) std::snprintf(buf, n, " effect_kept=%llu", static_cast<unsigned long long>(kept));
}

}  // namespace

const Feature kEffectTargetsFeature = {
    .name = "effect_targets",
    .install = &install,
    .remove = &remove,
    .frame = &frame,
    .status_text = &status_text,
};

}  // namespace nxrt::games::pkp
