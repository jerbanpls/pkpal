// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the graphics memory pools for render sizes above the console's (pkp_gfx_heap.h). Addresses are offsets in `main` of the
// 2.0.1 update; the sites are in recomp/games/pkp/main.sites.
//
// The game's graphics init (0x1793db0, x1 = a config) creates its NVN memory pools from a fixed config that 0x112ec80 builds on its stack
// and passes at 0x112f008 (x1 = sp+8): the general pool (flags 0x22) u64 at sp+0x40 = 0x14c00000 (332 MiB), the render-target pool
// (flags 0xa2) at sp+0xa0 = 0xdac00000 (3500 MiB), the shader pool at sp+0xd0. Pool storage comes from a game heap whose size the
// memory-config callback 0x112fae4 sets: u64 0x137c07008 at [x3+0x48] (exactly the five pools, 332 + 3500 + 256 + 500 + 400 MiB, plus
// 0x7008) before it branches on at 0x112fb08 (x3 still the struct). Per-pixel buffers of the render size live in the general pool (at 3840x2160
// twelve 1D buffers of 0x40bf00 x 4 B, among others): with play mode's targets about 3800x2140 and up it was ~1 MB short, an allocation failed, the game backed
// out of its init and its teardown unmounted "save" twice (svcBreak, fs 2002-6905; fork #49).
// High-water marks at boot (render size: general / RT): 1920x1080 223.7 / 937.6 MiB, 2560x1440 262.9 / 1179.3, 3712x2088 330.6 / 1788.8:
// the general pool grows ~17-24 B per pixel, the RT pool ~150. Start-up is all those marks cover: the first world load (after the loading
// jumping loading screen) needs more of both pools, by an amount nobody has measured. With the first plan (general +28 B per pixel, the RT
// pool grown only past 937.6 MiB + 160 B per extra pixel + 1 GiB, so left at 3500 MiB at 4K) a 3840x2160 render size started up, then the
// world load never finished (#164: a 1920x1080 window at 200%) or crashed on a null pointer right after its first world frame (#119: a 4K
// window; the general pool already past 384 of its 499 MiB). 2560x1440 runs, and a window on a 4K monitor renders a little below
// 3840x2160 (its client area is smaller), so it runs too. Neither log tells which pool ran out, so both now grow with margin:
//   general  +56 B per pixel above 1920x1080 (twice the start-up rate: +332 MiB at 4K);
//   RT       +160 B per pixel, so it keeps the console's headroom above start-up, up to the 4 GiB cap (+595 MiB at 4K).
// The arena grows by the sum (a pool grown alone fails its storage allocation): +928 MiB at 4K, within the +937 MiB that the clamped 8K
// size used before (larger sizes now need more). At 1920x1080 and below nothing is hooked. Pools stay under 4 GiB: a
// render size whose start-up RT use plus 1 GiB would not fit is clamped to the largest that fits.
// The cap leaves the RT pool at 3840x2160 555 MiB short of the console's headroom (3.0.0: 3700 + 950 MiB wanted, 4095 given), and towns
// then stop loading. The game does not need the cap: its allocator, the allocator's callers and the NVN calls keep 64-bit offsets and
// sizes. What may is the machine, so the pool goes past 4 GiB only where full_rt_refused() finds nothing against it.
// Game targets are also held to 3840x2160 pixels, the largest size known to load the world. Above it the start-up rate no longer holds:
// a 4K window at 133% (5088x2862) and at 200% (clamped to 5312x2988) both filled the 4095 MiB RT pool to 99% on the title screen (the
// estimate was ~2.7 GiB), and the world load then waited on the loading screen for good. Larger render scales are clamped to the
// same pixel count (the back end still scales the picture to the window).
#include "render/pkp_gfx_heap.h"
#include "core/pkp_game_version.h"
#include "core/pkp_guest.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/svc.h"

namespace nxrt::games::pkp {

namespace {

constexpr const char* kTag = "pkp";

constexpr uint64_t kPassConfig = M(0x12754d8);     // mid: 0x112ec80 calling the graphics init 0x1793db0 (x1 = sp+8, the config)
constexpr uint64_t kArenaConfig = M(0x1275fd8);    // mid: the memory-config callback 0x112fae4 branching on (x3 = the struct)
constexpr uint64_t kGeneralOff = 0x40, kRtOff = 0xa0;   // from sp at kPassConfig
constexpr uint64_t kArenaOff = 0x48;                    // from x3 at kArenaConfig

constexpr uint64_t kMiB = 1ull << 20;
// The game sets its heap to the told memory less this (every SetHeapSize log line on a phone shows it)
constexpr uint64_t kGameHeapKept = 144 * kMiB;
// 3.0.0 grew the render-target pool to 3700 MiB (`mov w9, #0xe7400000` at 0x1275400) and the arena by the same 200 MiB
// (0x144407008 at 0x1275fb4..0x1275fcc); the general pool is unchanged.
constexpr uint64_t kGeneralPool = 0x14c00000ull, kRtPool = 0xe7400000, kArena = 0x144407008;
constexpr uint64_t kPoolCap = 0xfff00000ull;
// The full render-target pool: a card sold with 8 GB reports a little less, and beside the arena the game's heap keeps at least what the
// console's has (9 GiB for a game, less kGameHeapKept and the arena).
constexpr uint64_t kFullRtVram = 7680 * kMiB;
constexpr uint64_t kHeapBesideArena = 9216 * kMiB - kGameHeapKept - kArena;
constexpr int64_t kConsolePixels = 1920ll * 1080;
constexpr int64_t kMaxPixels = 3840ll * 2160;       // the largest game target size known to load the world (see the top of this file)
constexpr uint64_t kGeneralPerPixel = 56;
constexpr uint64_t kRtPerPixel = 160, kRtAt1080 = 9376ull * kMiB / 10, kRtMargin = 1024 * kMiB;

uint64_t round_up_mib(uint64_t v) { return (v + kMiB - 1) / kMiB * kMiB; }

GfxHeapPlan plan_for(int w, int h) {
    GfxHeapPlan p;
    p.w = w;
    p.h = h;
    const uint64_t dpx = static_cast<uint64_t>(std::max<int64_t>(0, static_cast<int64_t>(w) * h - kConsolePixels));
    p.extra_general = round_up_mib(kGeneralPerPixel * dpx);
    // the console's headroom kept (3500 MiB + the extra targets), up to the cap; never less than start-up use + 1 GiB (fits() checks that)
    p.rt_full = kRtPool + round_up_mib(kRtPerPixel * dpx);
    const uint64_t rt_want = std::min(p.rt_full, kPoolCap);
    const uint64_t rt_need = round_up_mib(kRtAt1080 + kRtPerPixel * dpx + kRtMargin);
    const uint64_t rt = std::max(rt_want, rt_need);
    p.extra_rt = rt > kRtPool ? rt - kRtPool : 0;
    p.general = kGeneralPool + p.extra_general;
    p.rt = kRtPool + p.extra_rt;
    p.arena = kArena + p.extra_general + p.extra_rt;
    return p;
}

bool fits(const GfxHeapPlan& p) {
    return p.general <= kPoolCap && p.rt <= kPoolCap && static_cast<int64_t>(p.w) * p.h <= kMaxPixels;
}

// Why this machine keeps the render-target pool under 4 GiB; empty: it may have p.rt_full.
std::string full_rt_refused(const GfxHeapPlan& p) {
    const nvn::PoolOutlook o = nvn::pool_outlook(p.rt_full);
    if (!o.discrete) return "not a discrete graphics card";
    if (o.vram_bytes < kFullRtVram) return "the card has " + std::to_string(o.vram_bytes / kMiB) + " MiB, less than 8 GB";
    if (!o.in_parts) return "the pool would be imported as one piece";
    // the heap the game will set (gfx_heap_install); memory added for the grown arena is not counted
    const uint64_t told = svc_total_memory(), section = mem::heap_planned();
    const uint64_t heap = std::min(told > kGameHeapKept ? told - kGameHeapKept : 0, section);
    const uint64_t need = p.arena - p.rt + p.rt_full + kHeapBesideArena;
    if (heap < need) return "the game's heap has " + std::to_string(heap / kMiB) + " MiB, it takes " + std::to_string(need / kMiB);
    return {};
}

struct Heap {
    GfxHeapPlan plan;                           // fixed before the guest boots; both hooks read it
    std::atomic<bool> warned_cfg{false}, warned_arena{false};
    std::atomic<uint64_t> cfg_calls{0}, arena_calls{0};
};
Heap& heap() {
    static Heap h;
    return h;
}

using guest::rd;
using guest::wr;

int hook_pass_config(::Ctx* c, uint64_t, void*) {
    Heap& hp = heap();
    const uint64_t sp = c->x[31];
    if (!mem::is_mapped(sp + kGeneralOff, kRtOff - kGeneralOff + 8)) return 0;
    const uint64_t g = rd<uint64_t>(sp + kGeneralOff), rt = rd<uint64_t>(sp + kRtOff);
    if (g != kGeneralPool || rt != kRtPool) {
        if (!hp.warned_cfg.exchange(true))
            NXLOG_W(kTag, "graphics pools: unexpected config (general 0x%llx, render targets 0x%llx), left alone", static_cast<unsigned long long>(g),
                    static_cast<unsigned long long>(rt));
        return 0;
    }
    wr<uint64_t>(sp + kGeneralOff, hp.plan.general);
    wr<uint64_t>(sp + kRtOff, hp.plan.rt);
    if (hp.cfg_calls.fetch_add(1) == 0)
        NXLOG_I(kTag, "graphics pools: general %llu MiB, render targets %llu MiB", static_cast<unsigned long long>(hp.plan.general / kMiB),
                static_cast<unsigned long long>(hp.plan.rt / kMiB));
    return 0;
}

int hook_arena_config(::Ctx* c, uint64_t, void*) {
    Heap& hp = heap();
    const uint64_t a = c->x[3] + kArenaOff;
    if (!c->x[3] || !mem::is_mapped(a, 8)) return 0;
    const uint64_t v = rd<uint64_t>(a);
    if (v != kArena) {
        if (!hp.warned_arena.exchange(true))
            NXLOG_W(kTag, "graphics arena: unexpected size 0x%llx, left alone", static_cast<unsigned long long>(v));
        return 0;
    }
    wr<uint64_t>(a, hp.plan.arena);
    if (hp.arena_calls.fetch_add(1) == 0)   // #1289: the game's init fails when the arena does not fit the heap it set from the told memory
        NXLOG_I(kTag, "graphics arena: 0x%llx bytes (game heap %llu MiB, told memory %llu MiB)", static_cast<unsigned long long>(hp.plan.arena),
                static_cast<unsigned long long>(svc_current_heap_size() >> 20), static_cast<unsigned long long>(svc_total_memory() >> 20));
    if (hp.arena_calls.load() == 1) {   // the five regions main+0x249600 allocates in turn (size, alignment at +0x18 steps); the first that fails ends init
        for (uint64_t i = 0; i < 5; ++i) {
            const uint64_t r = c->x[3] + i * 0x18;
            if (!mem::is_mapped(r, 16)) break;
            NXLOG_I(kTag, "graphics arena: region %llu: %llu MiB (0x%llx), alignment 0x%llx", static_cast<unsigned long long>(i),
                    static_cast<unsigned long long>(rd<uint64_t>(r) >> 20), static_cast<unsigned long long>(rd<uint64_t>(r)),
                    static_cast<unsigned long long>(rd<uint64_t>(r + 8)));
        }
    }
    return 0;
}

// Where the game writes all the time (mem::heap_busy_parts). Its heap is the told memory less kGameHeapKept, in 2 MiB steps, and the
// arena is the end of it, the general pool first: that pool takes about two thirds of all writes (buffers of every frame), the
// render-target pool behind it next to none. The rest is spread over the objects before the arena: kBusy, MiB from the arena's start,
// holds two thirds of that. Measured on 3.0.0 with the kernel's soft-dirty bits in three runs with two heap sizes: the places kept.
// A wrong place costs nothing but the gain.
constexpr int kBusy[][2] = {{-2784, -2751}, {-2656, -2591}, {-2432, -2399}, {-1888, -1855}, {-1760, -1727}, {-1696, -1663}, {-1152, -1023},
                            {-992, -959}, {-928, -895}, {-768, -735}, {-480, -415}, {-384, -351}, {-128, -95}};

void tell_busy_parts(const GfxHeapPlan& plan) {
    const uint64_t told = svc_total_memory(), step = 2 * kMiB;
    const uint64_t heap = std::min(told > kGameHeapKept ? told - kGameHeapKept : 0, mem::heap_planned()) / step * step;
    if (heap <= plan.arena) return;
    const int64_t arena = static_cast<int64_t>((heap - plan.arena) / kMiB);
    std::vector<std::pair<uint64_t, uint64_t>> parts;
    for (const auto& [first, second] : kBusy)
        if (arena + first >= 0) parts.emplace_back((arena + first) * kMiB, (arena + second) * kMiB);
    parts.emplace_back(arena * kMiB, (arena + 1) * kMiB + plan.general);
    mem::heap_busy_parts(std::move(parts));
}

}  // namespace

GfxHeapPlan gfx_heap_plan(int w, int h) {
    GfxHeapPlan p = plan_for(w, h);
    if (fits(p) || w <= 0 || h <= 0) return p;
    // the largest size of the same shape that fits: a 16:9 size in whole 32x18 steps (as pick_size makes them), any other in even sides
    const bool s169 = static_cast<int64_t>(w) * 9 == static_cast<int64_t>(h) * 16 && h % 18 == 0;
    const int step = s169 ? 18 : 2;
    for (int ch = h / step * step; ch >= step; ch -= step) {
        const int cw = s169 ? ch * 16 / 9 : static_cast<int>(std::lround(static_cast<double>(ch) * w / h)) & ~1;
        GfxHeapPlan q = plan_for(cw, ch);
        if (fits(q)) {
            q.clamped = true;
            return q;
        }
    }
    return plan_for(1920, 1080);   // not reached: any shape at 1080 lines fits
}

void gfx_heap_install(uint64_t base, const GfxHeapPlan& capped, HookSet& hooks) {
    GfxHeapPlan plan = capped;
    if (plan.rt_full > plan.rt) {
        const uint64_t more = plan.rt_full - plan.rt;
        const std::string why = full_rt_refused(plan);
        if (why.empty()) {
            plan.extra_rt += more;
            plan.rt += more;
            plan.arena += more;
            NXLOG_I(kTag, "graphics pools: the render-target pool gets its full %llu MiB, past 4 GiB", static_cast<unsigned long long>(plan.rt / kMiB));
        } else {
            NXLOG_I(kTag, "graphics pools: the render-target pool stays at %llu MiB, %llu MiB under its full size: %s",
                    static_cast<unsigned long long>(plan.rt / kMiB), static_cast<unsigned long long>(more / kMiB), why.c_str());
        }
    }
    Heap& hp = heap();
    hp.plan = plan;
    if (plan.extra_general == 0 && plan.extra_rt == 0) {
        NXLOG_I(kTag, "graphics pools: the console's (game targets %dx%d), not hooked", plan.w, plan.h);
        tell_busy_parts(plan);
        return;
    }
    hooks.add_mid(base + kPassConfig, &hook_pass_config);
    hooks.add_mid(base + kArenaConfig, &hook_arena_config);
    // #1289: the arena comes out of the heap the game sets from the told memory; a told memory sized for the console's arena
    // (phones' app_memory_mb) left the init's last region short and the game quit at boot, so the told memory grows with the arena.
    // The game sets its heap to the told memory less kGameHeapKept, and SetHeapSize fails past the heap section: the growth stops there
    // (an app_memory_mb raised by hand, the #1289 workaround, keeps booting as before).
    const uint64_t told = svc_total_memory(), section = mem::heap_planned(), grow = plan.extra_general + plan.extra_rt;
    const uint64_t room = !section ? grow : section + kGameHeapKept > told ? section + kGameHeapKept - told : 0;
    if (grow > room)
        NXLOG_W(kTag, "told memory: +%llu MiB of the +%llu MiB the arena needs fit the %llu MiB heap section; raise [memory] heap_gb",
                static_cast<unsigned long long>(room / kMiB), static_cast<unsigned long long>(grow / kMiB),
                static_cast<unsigned long long>(section / kMiB));
    svc_add_total_memory(std::min(grow, room), "the grown graphics arena");
    tell_busy_parts(plan);
    NXLOG_I(kTag, "graphics pools for %dx%d game targets: general +%llu MiB (%llu MiB), render targets +%llu MiB (%llu MiB), arena 0x%llx (+%llu MiB)",
            plan.w, plan.h, static_cast<unsigned long long>(plan.extra_general / kMiB), static_cast<unsigned long long>(plan.general / kMiB),
            static_cast<unsigned long long>(plan.extra_rt / kMiB), static_cast<unsigned long long>(plan.rt / kMiB),
            static_cast<unsigned long long>(plan.arena), static_cast<unsigned long long>((plan.extra_general + plan.extra_rt) / kMiB));
}

}  // namespace nxrt::games::pkp
