// SPDX-License-Identifier: GPL-3.0-or-later
// Zero-up client frame for recompia-world (pkp_terminal_frame.h).
#include "world/terminal/pkp_terminal_frame.h"

#include <atomic>
#include <cstdint>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_drops.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_trip.h"
#include "world/terminal/pkp_terminal_puppets.h"
#include "world/terminal/pkp_terminal_wall.h"

namespace nxrt::games::pkp::world::terminal::frame {
namespace {

namespace L = layout;
using proto::kTag;

constexpr uint64_t kFadeFallbackFrames = 600;   // 10 s safety fallback if StageBringUp bit 0 never sets

uint64_t g_base = 0;
std::atomic<uint64_t> g_zero_frames{0};
bool g_fade_lifted = false;
bool g_fade_wait_logged = false;

void call_f(::Ctx* c, uint64_t fn_rel, uint64_t x0, float dt) {
    if (!x0) return;
    c->v[0].d[0] = 0;
    c->v[0].d[1] = 0;
    c->v[0].f[0] = dt;
    guest::call(c, g_base + fn_rel, x0);
}

void tick_camera(::Ctx* c, uint64_t gm, float dt) {
    if (!gm || !guest::ok(gm + L::kGmFlagsOff, 1) || !(guest::rd<uint8_t>(gm + L::kGmFlagsOff) & L::kGmActiveBit)) return;
    const uint64_t cm = guest::deref(guest::deref(g_base + L::kGotCameraMgr));
    if (!cm || !guest::ok(cm + 0xd0aull, 1) || guest::rd<uint8_t>(cm + 0xd0aull) == 0) return;
    const int8_t idx = static_cast<int8_t>(guest::rd<uint8_t>(cm + 0xd08ull));
    if (idx < 0 || idx >= 16) return;
    const uint64_t cam = guest::rd<uint64_t>(cm + 0xc98ull + static_cast<uint64_t>(idx) * 8);
    if (!cam || !guest::ok(cam, 8)) return;
    const uint64_t vt = guest::rd<uint64_t>(cam);
    if (!vt || !guest::ok(vt + 0x30, 8)) return;
    const uint64_t fn = guest::rd<uint64_t>(vt + 0x30);
    if (!fn) return;
    c->v[0].d[0] = 0;
    c->v[0].d[1] = 0;
    c->v[0].f[0] = dt;
    guest::call(c, fn, cam);
}

void mark_ready_table(uint64_t got_rel) {
    const uint64_t obj = guest::deref(guest::deref(g_base + got_rel));
    if (!obj || !guest::ok(obj + 0x1808, 8)) return;
    if (guest::rd<uint32_t>(obj + 0x14) != 0) return;
    const uint32_t count = guest::rd<uint32_t>(obj + 0x1800);
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t e = guest::rd<uint64_t>(obj + 0x1808 + uint64_t{i} * 8);
        if (!e || !guest::ok(e + 0x18, 8)) continue;
        if (guest::rd<uint32_t>(e + 8) == 0) continue;
        const uint64_t p = guest::rd<uint64_t>(e + 0x10);
        if (!p || !guest::ok(p + 0x28, 1) || guest::rd<uint8_t>(p + 0x28) == 0) return;
    }
    guest::wr<uint32_t>(obj + 0x14, 1);
}

// Wholesale replacement of 0x1f829c (weather visual flush inside 0xbb244) with zero R writes:
// Applies pure visual weather sky/fog/rain uniforms via 0x1d88b8 whenever kSetWeather flags dirty.
void apply_weather_visual(::Ctx* c, uint64_t world) {
    const uint64_t env = guest::deref(g_base + L::kEnvironment);
    if (!env || !guest::ok(env + L::kEnvWeatherActiveOff + 1, 1)) return;
    if (guest::rd<uint8_t>(env + L::kEnvWeatherActiveOff) == 0) return;

    const uint64_t w = env + L::kEnvWeather;
    if (guest::ok(w + L::kEnvWeatherDirtyOff + 1, 1) && guest::rd<uint8_t>(w + L::kEnvWeatherDirtyOff) != 0) {
        const float timer = guest::rd<float>(w + L::kEnvWeatherTimerOff);
        const bool hold = guest::ok(env + L::kEnvWeatherHoldOff + 1, 1) && guest::rd<uint8_t>(env + L::kEnvWeatherHoldOff) != 0;
        if (!(timer > 0.0f && hold)) {
            const uint32_t instant = timer <= 0.0f ? 1u : 0u;
            const bool indoor = world && guest::ok(world + L::kWorldIndoorFlagOff + 1, 1) &&
                                guest::rd<uint8_t>(world + L::kWorldIndoorFlagOff) != 0;
            const uint64_t root = guest::deref(g_base + L::kSaveRoot);
            if (!indoor && root && guest::ok(root + L::kWeatherId + 1, 1)) {
                if (const uint64_t wvis = guest::deref(guest::deref(g_base + L::kGotWeatherVisual))) {
                    const uint8_t wid = guest::rd<uint8_t>(root + L::kWeatherId);
                    c->v[0].d[0] = 0;
                    c->v[0].d[1] = 0;
                    c->v[0].f[0] = -1.0f;
                    guest::call(c, g_base + L::kWeatherVisualApply, wvis, wid, instant);
                }
            }
            guest::wr<uint8_t>(w + L::kEnvWeatherDirtyOff, 0);
            guest::wr<float>(w + L::kEnvWeatherTimerOff, 10.0f);
        }
    }
    if (guest::ok(env + L::kEnvWeatherHoldOff + 1, 1)) guest::wr<uint8_t>(env + L::kEnvWeatherHoldOff, 0);
}

void tick_env_render(::Ctx* c, float dt) {
    const uint64_t env = guest::deref(guest::deref(g_base + L::kGotEnvRender));
    if (!env) return;
    c->v[0].d[0] = 0;
    c->v[0].d[1] = 0;
    c->v[0].f[0] = dt;
    guest::call(c, g_base + L::kEnvRender, env, 0, 1);

    const uint64_t sw = guest::deref(guest::deref(g_base + L::kGotTwoPlayerSwitch));
    const bool two_p = sw && guest::ok(sw + L::kTwoPlayerFlagOff, 1) && guest::rd<uint8_t>(sw + L::kTwoPlayerFlagOff) != 0;
    if (two_p) {
        c->v[0].d[0] = 0;
        c->v[0].d[1] = 0;
        c->v[0].f[0] = dt;
        guest::call(c, g_base + L::kEnvRender, env, 1, 1);
    } else if (guest::ok(env + L::kEnvRender2pFlag + 1, 1) && guest::rd<uint8_t>(env + L::kEnvRender2pFlag) != 0) {
        guest::wr<uint8_t>(env + L::kEnvRender2pFlag, 0);
        guest::wr<uint32_t>(env + L::kEnvRender2pClearA, 0);
        guest::wr<uint32_t>(env + L::kEnvRender2pClearB, 0);
        guest::wr<uint32_t>(env + L::kEnvRender2pClearC, 0);
    }
}

int on_zero_up_frame(::Ctx* c, uint64_t, void*) {
    if (!g_base || !stage_ready(g_base)) {
        g_fade_lifted = false;
        g_fade_wait_logged = false;
        return 0;
    }
    const uint64_t gm = c->x[0];
    const float dt = c->v[0].f[0];
    const uint64_t n = g_zero_frames.fetch_add(1, std::memory_order_relaxed) + 1;
    const uint64_t sbu = guest::deref(guest::deref(g_base + L::kGotStageBringUp));
    const uint64_t world = guest::deref(guest::deref(g_base + L::kGotChunkMesh));
    if (n == 1) {
        const uint32_t sbu_st = (sbu && guest::ok(sbu + L::kSbuStateOff + 4, 4)) ? guest::rd<uint32_t>(sbu + L::kSbuStateOff) : 0xffffffffu;
        const uint32_t sbu_fl = (sbu && guest::ok(sbu + L::kSbuFlagsOff + 4, 4)) ? guest::rd<uint32_t>(sbu + L::kSbuFlagsOff) : 0u;
        const int sbu_step = (sbu && guest::ok(sbu + L::kSbuStepOff + 1, 1)) ? static_cast<int>(guest::rd<int8_t>(sbu + L::kSbuStepOff)) : -1;
        float pos[4] = {};
        if (const uint64_t own = world::players::in_slot(g_base, 0)) world::players::position(own, pos);
        NXLOG_I(kTag, "zero-up frame: active (0xb8400/0xb8180 replaced; sbu state=%u flags=0x%x step=%d pos=%.1f,%.1f,%.1f)",
                sbu_st, sbu_fl, sbu_step, pos[0], pos[1], pos[2]);
    }

    // 1. A1: Stage bring-up / sky-sun lighting FSM (0xb93fc)
    call_f(c, L::kStageBringUp, sbu, dt);
    // 2. A6: Cosmetic wind & shader time (0xb99c0)
    call_f(c, L::kWindAndShader, guest::deref(guest::deref(g_base + L::kGotWind)), dt);
    // 2a. A1: World render dirty-flag reset & 3 s temp list decay (0xb9e80; zero R writes)
    call_f(c, L::kWorldDirtyReset, world, dt);
    // 2b. A2: Slot-0 own-player input component + locomotion controller ONLY
    // (replaces 0x300080: omits 0x300360 AI manager and resident CreatureAI 0x31bc10 loop at slots 4..67)
    if (gm && guest::ok(gm + L::kGmPlayerCtrlOff, 8)) {
        const uint64_t pctrl = guest::rd<uint64_t>(gm + L::kGmPlayerCtrlOff);
        const uint64_t gate_obj = guest::deref(guest::deref(g_base + L::kGotPauseGate));
        const bool paused = gate_obj && ((guest::call(c, g_base + L::kPauseGateQuery, gate_obj) & 1u) != 0);
        if (pctrl && !paused) {
            if (guest::ok(pctrl + 0x18, 8)) {
                const uint64_t in0 = guest::rd<uint64_t>(pctrl + 0x18);
                if (in0 && guest::ok(in0, 8)) {
                    const uint64_t vt = guest::rd<uint64_t>(in0);
                    const uint64_t tick_fn = (vt && guest::ok(vt + L::kPlayerCtrlVtTick, 8)) ? guest::rd<uint64_t>(vt + L::kPlayerCtrlVtTick) : 0;
                    if (tick_fn) call_f(c, tick_fn - g_base, in0, dt);
                }
            }
            if (guest::ok(pctrl + L::kPlayerCtrlSlot0Off + 8, 8)) {
                const uint64_t ctrl0 = guest::rd<uint64_t>(pctrl + L::kPlayerCtrlSlot0Off);
                if (ctrl0 && guest::ok(ctrl0 + L::kPlayerCtrlActiveOff + 1, 1) && guest::rd<uint8_t>(ctrl0 + L::kPlayerCtrlActiveOff) != 0) {
                    const uint64_t vt = guest::rd<uint64_t>(ctrl0);
                    const uint64_t tick_fn = (vt && guest::ok(vt + L::kPlayerCtrlVtTick, 8)) ? guest::rd<uint64_t>(vt + L::kPlayerCtrlVtTick) : 0;
                    if (tick_fn) {
                        c->v[0].d[0] = 0;
                        c->v[0].d[1] = 0;
                        c->v[0].f[0] = dt;
                        guest::call(c, tick_fn, ctrl0);
                    }
                }
            }
        }
    }
    // 3. A2: Slot-0 movement components (0x69f160)
    call_f(c, L::kMovementMgr, guest::deref(guest::deref(g_base + L::kGotMovement)), dt);
    // 3b. A2: Own-player action timeline & terrain-ability effect manager (*(GM + 0xa8) -> 0x584760 on own slot + 0x590320/0x5906a0),
    // placed-object/gimmick manager (0x76ccc0), ability hitboxes/interact sensor (*(GM + 0xb0) -> 0x426420),
    // and action-lock clearer (GM + 0xe0 -> 0x4305a0) so Water Gun/Leafage/Rock Smash/Cut execute and finish cleanly,
    // PC/Chest/Workbench/Door/Bed open on A, and casts never lock out.
    if (gm && guest::ok(gm + L::kGmActionTimelineOff, 8)) {
        const uint64_t atm = guest::rd<uint64_t>(gm + L::kGmActionTimelineOff);
        const uint64_t gate_obj = guest::deref(guest::deref(g_base + L::kGotPauseGate));
        const bool paused = gate_obj && ((guest::call(c, g_base + L::kPauseGateQuery, gate_obj) & 1u) != 0);
        if (atm && !paused) {
            if (const uint64_t own = world::players::in_slot(g_base, 0)) {
                for (uint32_t i = 0; i < L::kActionTimelineSlotCount; ++i) {
                    const uint64_t slot = atm + L::kActionTimelineSlotBase + uint64_t{i} * L::kActionTimelineSlotStride;
                    if (!guest::ok(slot + L::kActionTimelineActorOff + 8, 8)) break;
                    if (guest::rd<uint64_t>(slot + L::kActionTimelineActorOff) == own) {
                        call_f(c, L::kActionTimelineSlotTick, slot, dt);
                        break;
                    }
                }
            }
            call_f(c, L::kActionEffectTickA, atm + 0x10, dt);
            call_f(c, L::kActionEffectTickB, atm + 0x10, dt);
        }
    }
    // The client does not run kCharacterManagerFrame's comfort tally pass (the server owns it), so clear kComfortPassBusy
    // before ObjectMgrTick so PC open (0x7d41f4 -> 0xa88490) does not wait forever on it.
    if (const uint64_t cm = guest::deref(guest::deref(g_base + L::kCharaManagerRoot))) {
        const uint64_t busy = cm + L::kCharaManagerOffset + L::kComfortPassBusy;
        if (guest::ok(busy, 1) && guest::rd<uint8_t>(busy) != 0) guest::wr<uint8_t>(busy, 0);
    }
    call_f(c, L::kObjectMgrTick, guest::deref(guest::deref(g_base + L::kGotObjectMgr)), dt);
    if (gm && guest::ok(gm + L::kGmAbilityHitboxOff, 8))
        call_f(c, L::kAbilityHitboxTick, guest::rd<uint64_t>(gm + L::kGmAbilityHitboxOff), dt);
    if (gm)
        call_f(c, L::kActionLockTick, gm + L::kGmActionLockOff, dt);
    // 4. A2: Active camera update
    tick_camera(c, gm, dt);
    // 5. A1/A2: Pure puppet & slot-0 render/anim/skeleton/visibility pipeline (replaces 0x288574/0x26b0f0 + 0x288c80)
    puppets::tick(c, g_base, gm, dt);
    // 6. A1: Local resource-ready flags
    mark_ready_table(L::kGotReadyA);
    mark_ready_table(L::kGotReadyB);
    // 7. A6: Env/sky/lighting render uniforms (0x1e31c0 eye 0 + conditional eye 1 / clear)
    tick_env_render(c, dt);
    // 7b. A6: Weather visual flush (0x1d88b8; clean replacement of 0x1f829c without rain R writes)
    apply_weather_visual(c, world);
    // 8. A1: Focus pos + chunk/terrain mesh updater (0xbada0 -> 0x2015a0)
    call_f(c, L::kChunkMeshStep, world, dt);
    // 9. A1: Dig-spot glow visual draw passes (skips 0x97d920 generation/table logic)
    if (const uint64_t fm = guest::deref(g_base + L::kDigSpotRoot)) {
        const uint64_t rm = fm + L::kDigSpotManager;
        if (guest::ok(rm, 0x20)) {
            guest::call(c, g_base + L::kGlowDraw1, rm);
            guest::call(c, g_base + L::kGlowDraw2, rm);
            guest::call(c, g_base + L::kGlowDraw3, rm);
        }
    }
    // 9b. A1: Pure-visual ground-drop sync (0x3f4d74 + 0x3f6934 from 0x9cd380, omitting local despawn 0x52d0ec/0x9cb680; zero R writes)
    if (const uint64_t dmgr = world::drops::manager(g_base)) {
        const uint64_t cam_root = guest::deref(g_base + L::kDropCamRefRoot);
        if (cam_root) {
            const uint64_t cam_ref = cam_root + L::kDropCamRefOff;
            const struct { uint64_t off; uint32_t count; } pools[3] = {
                {L::kDropImportant, L::kDropImportantCount},
                {L::kDropNormal, L::kDropNormalCount},
                {L::kDropThird, L::kDropThirdCount},
            };
            for (const auto& pool : pools) {
                if (!guest::ok(dmgr + pool.off, pool.count * L::kDropEntrySize)) continue;
                for (uint32_t i = 0; i < pool.count; ++i) {
                    const uint64_t slot = dmgr + pool.off + static_cast<uint64_t>(i) * L::kDropEntrySize;
                    const uint64_t rec = guest::rd<uint64_t>(slot);
                    if (!rec || !guest::ok(rec, L::kDropElemPos + 0x10)) continue;
                    const uint32_t item_id = guest::rd<uint32_t>(rec + L::kDropElemItem) & items::kIdMask;
                    const uint8_t cnt = guest::rd<uint8_t>(rec + L::kDropElemCount);
                    if (item_id < 1 || item_id > 0x176fu || !cnt) continue;
                    const uint64_t vis = slot + L::kDropVisOff;
                    guest::call(c, g_base + L::kDropVisPos, vis, rec + L::kDropElemPos, cam_ref);
                    guest::call_nf<1, 1>(c, g_base + L::kDropVisTick, {vis}, {dt});
                }
            }
        }
    }
    // 10. A1: Stage-change FSM (for server-commanded travel) + RoomManager enter/exit transition FSM (0x960260; zero R writes)
    if (gm) call_f(c, L::kStageChangeFsm, gm + L::kGmStageChangeOff, dt);
    call_f(c, L::kRoomManagerTick, guest::deref(g_base + L::kRoomManager), dt);
    // 11. A1: Lift black fade curtain ONCE after StageBringUp (0xb93fc) finishes sky/env init (flags bit 0), avoiding white-void exposure.
    // Never re-lift after g_fade_lifted is true so intentional cutscene / gate / home / travel fade-outs are not aborted.
    if (!g_fade_lifted && world::trip::phase(g_base) >= L::kTripRecordReady) {
        const bool sbu_ready = !sbu || !guest::ok(sbu + L::kSbuFlagsOff + 4, 4) ||
                               ((guest::rd<uint32_t>(sbu + L::kSbuFlagsOff) & 1u) != 0);
        const bool out = guest::call(c, g_base + L::kFadeIsOut, 0) != 0;
        const bool busy = guest::call(c, g_base + L::kFadeBusy, 0) != 0;
        if (out && !busy) {
            if (sbu_ready || n >= kFadeFallbackFrames) {
                const uint32_t sbu_st = (sbu && guest::ok(sbu + L::kSbuStateOff + 4, 4)) ? guest::rd<uint32_t>(sbu + L::kSbuStateOff) : 0xffffffffu;
                const uint32_t sbu_fl = (sbu && guest::ok(sbu + L::kSbuFlagsOff + 4, 4)) ? guest::rd<uint32_t>(sbu + L::kSbuFlagsOff) : 0u;
                guest::call_nf<5, 1>(c, g_base + L::kFadeIn, {0, 0, 0, 0, 0}, {0.3f});
                guest::call_nf<1, 1>(c, g_base + L::kSlotHoldRelease, {0}, {-1.0f});
                g_fade_lifted = true;
                NXLOG_I(kTag, "zero-up frame: lifted black fade curtain at frame %llu (sbu_ready=%d state=%u flags=0x%x)",
                        static_cast<unsigned long long>(n), sbu_ready ? 1 : 0, sbu_st, sbu_fl);
            } else if (!g_fade_wait_logged) {
                const uint32_t sbu_st = guest::rd<uint32_t>(sbu + L::kSbuStateOff);
                const uint32_t sbu_fl = guest::rd<uint32_t>(sbu + L::kSbuFlagsOff);
                g_fade_wait_logged = true;
                NXLOG_I(kTag, "zero-up frame: holding black fade curtain until StageBringUp ready (state=%u flags=0x%x)", sbu_st, sbu_fl);
            }
        } else if (!out) {
            g_fade_lifted = true;
        }
        if (const uint64_t own = world::players::in_slot(g_base, 0)) {
            if (guest::ok(own + L::kInputLock, 1)) {
                const uint8_t f = guest::rd<uint8_t>(own + L::kInputLock);
                if (f & L::kInputLockBit) guest::wr<uint8_t>(own + L::kInputLock, static_cast<uint8_t>(f & ~L::kInputLockBit));
            }
        }
        // Clear any stale local stage-entry event queued on slot 0 ONCE on frame 1 (stage entry);
        // server-forwarded presentation moments (RecipeLearned, DexRegistered, HabitatFound) run via the slot-0 runner below.
        if (n == 1) {
            if (const uint64_t evq = guest::deref(guest::deref(g_base + L::kGotEventQueueMgr))) {
                if (guest::ok(evq + L::kEventQueueSlot0Count, 4) && guest::rd<uint32_t>(evq + L::kEventQueueSlot0Count) != 0) {
                    const uint32_t dropped = guest::rd<uint32_t>(evq + L::kEventQueueSlot0Count);
                    guest::wr<uint32_t>(evq + L::kEventQueueSlot0Count, 0);
                    NXLOG_I(kTag, "zero-up frame: cleared %u stale stage-entry event-queue entries on slot 0", dropped);
                }
            }
        }
    }
    // 12. A1: Tick slot-0 event queue/runner ONLY when a server-forwarded moment (e.g. RecipeLearned, DexRegistered,
    // HabitatFound) is pending or active on slot 0 so its native animation + UI popup plays and releases the player cleanly.
    {
        const uint64_t evq = guest::deref(g_base + L::kEventQueue);
        const uint64_t r0 = guest::deref(g_base + L::kEventRunners);
        if (evq && r0 && guest::ok(evq + L::kEventQueueSlot0Count, 4) && guest::ok(r0 + L::kRunnerNext, 4)) {
            const uint32_t pending = guest::rd<uint32_t>(evq + L::kEventQueueSlot0Count);
            const uint32_t rnow = guest::rd<uint32_t>(r0 + L::kRunnerNow);
            const uint32_t rnext = guest::rd<uint32_t>(r0 + L::kRunnerNext);
            if (pending != 0 || rnow < L::kRunnerIdleFrom || rnext < L::kRunnerIdleFrom) {
                guest::call(c, g_base + L::kQueueDispatch, evq, 0);
                guest::call(c, g_base + L::kRunnerTick, r0);
            }
        }
    }

    return 1;
}

// Native target scan (0x2de8d4): runs ability target shapes (0x4050a4: Rock Smash/Cut outlines, Water Gun/Leafage
// cross-section) and held-item placement ghost (0x405240), omitting only local tutorial popups (0x406e14). Zero R writes.
int on_target_scan(::Ctx* c, uint64_t, void*) {
    if (!g_base || !stage_ready(g_base)) return 0;
    const uint64_t ctx = c->x[0];
    const uint64_t player = c->x[1];
    const float dt = c->v[0].f[0];
    if (!ctx || !player || !guest::ok(player, 8)) return 1;
    const uint64_t active_obj = guest::deref(guest::deref(g_base + L::kGotTargetActive));
    if (!active_obj || !guest::ok(active_obj + 0x10, 1) || !(guest::rd<uint8_t>(active_obj + 0x10) & 0x20u)) return 1;
    const uint64_t vt = guest::rd<uint64_t>(player);
    if (!vt || !guest::ok(vt + 0x220ull, 8)) return 1;
    const uint64_t slot_fn = guest::rd<uint64_t>(vt + 0x220ull);
    const int8_t slot = slot_fn ? static_cast<int8_t>(guest::call(c, slot_fn, player) & 0xffu) : 0;
    bool suppressed = false;
    if (const uint64_t gate = guest::deref(guest::deref(g_base + L::kGotTargetUiGate))) {
        const uint64_t g = gate + static_cast<int64_t>(slot);
        if (guest::ok(g + 0xd08ull, 5)) {
            const uint8_t s1 = guest::rd<uint8_t>(g + 0xd0cull);
            const uint8_t s2 = guest::rd<uint8_t>(g + 0xd08ull);
            suppressed = (s1 != 0) || (s2 == 5) || (s2 == 6);
        }
    }
    if (suppressed) {
        if (guest::ok(ctx + 0xaf4, 4)) guest::wr<uint32_t>(ctx + 0xaf4, 0);
        if (guest::ok(ctx + 0xbf2, 1)) guest::wr<uint8_t>(ctx + 0xbf2, 0);
        if (const uint64_t oroot = guest::deref(guest::deref(g_base + L::kGotTargetOutlineRoot))) {
            const uint64_t omgr = oroot + L::kOutlineMgrOff;
            const uint64_t uslot = static_cast<uint64_t>(static_cast<uint32_t>(static_cast<int32_t>(slot)));
            guest::call(c, g_base + L::kOutlineClear, omgr, uslot);
            guest::call(c, g_base + L::kOutlineGroundClear, omgr, uslot);
        }
        return 1;
    }
    c->v[0].d[0] = 0; c->v[0].d[1] = 0; c->v[0].f[0] = dt;
    guest::call(c, g_base + L::kTargetAbilityShape, ctx, player);
    c->v[0].d[0] = 0; c->v[0].d[1] = 0; c->v[0].f[0] = dt;
    guest::call(c, g_base + L::kTargetPlaceGhost, ctx, player);
    c->v[0].d[0] = 0; c->v[0].d[1] = 0; c->v[0].f[0] = dt;
    guest::call(c, g_base + L::kTargetFollowPrompt, ctx, player);
    return 1;
}

int cut_void(::Ctx*, uint64_t, void*) { return (g_base && stage_ready(g_base)) ? 1 : 0; }

// Logic-wall tripwire on resident AI (0x298b20): cut during stage bring-up too, and count any invocation once stage_ready is active.
int on_resident_ai(::Ctx*, uint64_t, void*) {
    if (!g_base || !world::players::world_up(g_base)) return 0;
    if (stage_ready(g_base)) wall::record_logic_violation("resident_ai (0x298b20) invoked on client", L::kResidentUpdate);
    return 1;
}

// Player vt+0x108 (0x2d9b20): allow ONLY on own player (PM slot 0) for A2 locomotion state machine;
// cut remote player puppets during bring-up and count any invocation once stage_ready is active.
int cut_remote_player_logic(::Ctx* c, uint64_t, void*) {
    if (!g_base || !world::players::world_up(g_base)) return 0;
    const uint64_t own = world::players::in_slot(g_base, 0);
    if (own && c->x[0] == own) return 0;
    if (stage_ready(g_base)) wall::record_logic_violation("remote_player_logic (0x2d9b20) invoked on client", L::kPlayerLogic);
    return 1;
}

}  // namespace

bool stage_ready(uint64_t base) {
    if (!base || !world::players::world_up(base)) return false;
    const uint64_t gs = guest::deref(base + L::kGameState);
    if (!gs || !guest::ok(gs, L::kStateSaveReady + 1)) return false;
    const bool save_ready = guest::rd<uint8_t>(gs + L::kStateSaveReady) != 0;
    const bool loading = (guest::rd<uint8_t>(gs + L::kPadGateFlags) & L::kPadGateBit) != 0;
    return save_ready && !loading;
}

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    g_zero_frames.store(0, std::memory_order_relaxed);
    g_fade_lifted = false;
    g_fade_wait_logged = false;
    hooks.add_entry(base + L::kFrameInWorld, &on_zero_up_frame);
    hooks.add_entry(base + L::kFrameAltArm, &on_zero_up_frame);
    hooks.add_entry(base + L::kGmPostFrame, &cut_void);
    hooks.add_entry(base + L::kTargetScan, &on_target_scan);
    hooks.add_entry(base + L::kResidentUpdate, &on_resident_ai);
    hooks.add_entry(base + L::kPlayerLogic, &cut_remote_player_logic);
    NXLOG_I(kTag, "zero-up frame: installed (0xb8400/0xb8180 + pure puppet pipeline + native target shapes + logic-wall tripwires)");
}

void remove() {
    if (g_base)
        NXLOG_I(kTag, "zero-up frame: removed (%llu frames run)",
                static_cast<unsigned long long>(g_zero_frames.load(std::memory_order_relaxed)));
    g_base = 0;
    g_fade_lifted = false;
    g_fade_wait_logged = false;
}

}  // namespace nxrt::games::pkp::world::terminal::frame
