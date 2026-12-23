// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client pure puppet & slot-0 render/animation pipeline (pkp_terminal_puppets.h).
#include "world/terminal/pkp_terminal_puppets.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::terminal::puppets {
namespace {

namespace L = layout;
using proto::kTag;

constexpr uint64_t kSummaryTicks = 600;   // 3.0.0 pipeline summary line every ~10 s of world frames (PROJECT.md 6.8)

// 3.0.0 budget port counters (vis_budget), per summary window; first_* make the one-time lines.
struct BudgetStats {
    uint64_t runs = 0, gated = 0, gate_flips = 0, refreshes = 0, requests = 0;
    uint64_t skip_owner = 0, skip_cap = 0, skip_cooldown = 0, waiting = 0, cleared = 0, rearmed = 0, other_state = 0;
    uint64_t bad_ids = 0, clamped = 0;
    int32_t inflight = 0, cap = 0, list = 0, ids = 0;
    bool last_open = false, first_logged = false;
};

// The module's state: only the 3.0.0 logs read it (rate limit and counts); the pipeline itself is stateless.
struct State {
    uint64_t ticks = 0;
    unsigned kind5_seen = 0;
    BudgetStats budget;
};
State g_state;

void set_s0(::Ctx* c, float dt) {
    c->v[0].d[0] = 0;
    c->v[0].d[1] = 0;
    c->v[0].f[0] = dt;
}

void call_vt(::Ctx* c, uint64_t actor, uint64_t vt_off, float dt, bool with_dt) {
    if (!actor || !guest::ok(actor, 8)) return;
    const uint64_t vt = guest::rd<uint64_t>(actor);
    if (!vt || !guest::ok(vt + vt_off, 8)) return;
    const uint64_t fn = guest::rd<uint64_t>(vt + vt_off);
    if (!fn) return;
    if (with_dt) set_s0(c, dt);
    guest::call(c, fn, actor);
}

// Pure puppet pre-step: wholesale replacement of actor vt+0x58 (0x265780) for non-local actors.
// Runs model/motion-pack loader FSM (0x268a80), render-handle alpha submit (0x109ca4), and all visual
// sub-components; omits OOB respawn warp (0x265844), online-session fade (0x26590c), and deferred warp
// FSM (0x268490 -> 0x275760) which read/write R.
void puppet_pre_step(::Ctx* c, uint64_t base, uint64_t pm, uint64_t gm, uint64_t actor, float dt) {
    if (!actor || !guest::ok(actor + L::kActorOffExtraTimer + 4, 4)) return;

    // 1. Fade-out timer countdown (actor + 0x2438)
    float fade_t = guest::rd<float>(actor + L::kActorOffFadeTimer);
    if (fade_t > 0.0f) {
        fade_t -= dt;
        guest::wr<float>(actor + L::kActorOffFadeTimer, fade_t);
        if (fade_t <= 0.0f) {
            set_s0(c, 0.25f);
            guest::call(c, base + L::kActorFadeSet, actor, 0xd, 0);
            guest::wr<float>(actor + L::kActorOffFadeTimer, 0.0f);
        }
    }

    // 2. Visual / attachment / transform sub-components
    guest::call(c, base + L::kActorPreStepA, actor + L::kActorOffPreA);
    guest::call(c, base + L::kActorPreStepB, actor + L::kActorOffPreB);

    set_s0(c, dt);
    guest::call(c, base + L::kActorSubAnimA, actor + L::kActorOffSubAnim);
    guest::call(c, base + L::kActorSubAnimB, actor + L::kActorOffSubAnim);
    set_s0(c, dt);
    guest::call(c, base + L::kActorSubAnimC, actor + L::kActorOffSubAnim);
    guest::call(c, base + L::kActorSubVisA, actor + L::kActorOffSubVisA);
    guest::call(c, base + L::kActorSubVisB, actor + L::kActorOffSubVisB);
    set_s0(c, dt);
    guest::call(c, base + L::kActorXformStep, actor + L::kActorOffXformStep);
    guest::call(c, base + L::kActorVisStep, actor + L::kActorOffVisStep);

    // 3. Occlusion dither fade + render-manager handle submit (0x109ca4)
    const uint16_t dither_id = guest::rd<uint16_t>(actor + L::kActorOffDitherTarget);
    guest::wr<uint32_t>(actor + L::kActorOffRenderClearA, 0);
    guest::wr<uint16_t>(actor + L::kActorOffRenderClearB, 0);
    if (pm) {
        const uint64_t sp = guest::scratch(c, 0x40);
        guest::wr<uint16_t>(sp, dither_id);
        const uint64_t target = guest::call(c, base + L::kActorFind, pm, sp, 0, 0, 0, sp + 0x20);
        if (target) {
            const bool occ = (guest::call(c, base + L::kActorDitherQuery, target) & 1u) != 0;
            const float want = occ ? 1.0f : 0.0f;
            float alpha = guest::rd<float>(actor + L::kActorDrawAlpha);
            if (std::fabs(alpha - want) > 1e-5f) {
                alpha += occ ? (dt * 10.0f) : (-dt * 10.0f);
                alpha = std::clamp(alpha, 0.0f, 1.0f);
                guest::wr<float>(actor + L::kActorDrawAlpha, alpha);
            }
        }
    }
    if (const uint64_t world = guest::deref(guest::deref(base + L::kGotRenderRoot))) {
        const uint64_t rmgr = world + L::kRenderMgrFromWorld;
        const uint32_t handle = guest::rd<uint32_t>(actor + L::kActorRenderHandle);
        const float alpha = guest::rd<float>(actor + L::kActorDrawAlpha);
        set_s0(c, alpha);
        guest::call(c, base + L::kActorRenderSubmit, rmgr, handle);
    }

    // 4. Countdown extra timer (actor + 0x246c); intentionally OMIT deferred warp 0x268490.
    const float extra_t = guest::rd<float>(actor + L::kActorOffExtraTimer);
    if (extra_t > 0.0f) guest::wr<float>(actor + L::kActorOffExtraTimer, extra_t - dt);

    // 5. Edge-detected visibility flag bits 4/5 on actor + 0x245e, then 4-state model loader FSM (0x268a80)
    uint32_t fl = guest::rd<uint32_t>(actor + L::kActorOffEdgeFlags);
    const uint32_t b4 = (fl >> 4) & 1u;
    const uint32_t b5 = (fl >> 5) & 1u;
    if (b4 != b5) {
        set_s0(c, 0.25f);
        guest::call(c, base + L::kActorFadeSet, actor, 0xe, b4);
        fl = guest::rd<uint32_t>(actor + L::kActorOffEdgeFlags);
        const uint32_t b4_now = (fl >> 4) & 1u;
        const uint8_t vb = guest::rd<uint8_t>(actor + L::kActorOffVisBit);
        guest::wr<uint8_t>(actor + L::kActorOffVisBit, static_cast<uint8_t>((vb & ~2u) | (b4_now << 1)));
        guest::call(c, base + L::kActorFlagSync, actor, 2, b4_now);
        fl = guest::rd<uint32_t>(actor + L::kActorOffEdgeFlags);
    }
    const uint32_t b4_final = (fl >> 4) & 1u;
    guest::wr<uint32_t>(actor + L::kActorOffEdgeFlags, (fl & ~0x30u) | (b4_final << 5));

    guest::call(c, base + L::kActorModelFsm, actor);

    // 6. Post-model attachment & visual updates
    const uint8_t draw_flag = guest::rd<uint8_t>(actor + L::kActorDrawFlag);
    const uint8_t model_flag = guest::rd<uint8_t>(actor + L::kActorModelFlag);
    if (model_flag != 0) {
        call_vt(c, actor, L::kActorVtGetPos, 0.0f, false);
        set_s0(c, dt);
        guest::call(c, base + L::kActorAttachStep, actor + L::kActorOffAttach0);
        if (const uint64_t amgr = guest::deref(guest::deref(base + L::kGotAttachMgr))) {
            const uint8_t ab = guest::rd<uint8_t>(actor + L::kActorOffAttachByte);
            guest::call(c, base + L::kActorAttachNotify, amgr, ab);
        }
    }
    const uint32_t extra_slots = static_cast<uint32_t>(guest::call(c, base + L::kActorAttachSlotCount, 0));
    for (uint32_t i = 0; i < extra_slots && i < 16; ++i) {
        const uint64_t slot = actor + L::kActorOffAttachN + uint64_t{i} * L::kActorAttachSlotStride;
        if (!guest::ok(slot + L::kActorAttachSlotActiveOff, 1) || guest::rd<uint8_t>(slot + L::kActorAttachSlotActiveOff) == 0) continue;
        call_vt(c, actor, L::kActorVtGetPos, 0.0f, false);
        set_s0(c, dt);
        guest::call(c, base + L::kActorAttachStep, slot);
    }
    // Visual model visibility channel 2 from tail of 0x26944c (L_7100269720..L_7100269784);
    // omits 0x26944c's carry/emote/Link Play logic (-> 0x6cb830 -> 0x276950 -> R writes).
    {
        float fade_sec = 0.25f;
        if (const uint64_t cfg_root = guest::deref(guest::deref(base + L::kGotVisCfg))) {
            if (guest::ok(cfg_root + L::kVisCfgPtrOff, 8)) {
                const uint64_t cfg = guest::rd<uint64_t>(cfg_root + L::kVisCfgPtrOff);
                if (cfg && guest::ok(cfg + L::kActorVisFadeMsOff, 4))
                    fade_sec = static_cast<float>(guest::rd<int32_t>(cfg + L::kActorVisFadeMsOff)) / 1000.0f;
            }
        }
        const uint32_t vis_val = ((guest::rd<uint32_t>(actor + L::kActorOffEdgeFlags) >> 7) & 1u) ? 0u : 1u;
        set_s0(c, fade_sec);
        guest::call(c, base + L::kActorFadeSet, actor, 2, vis_val);
    }
    if (draw_flag != 0 && guest::rd<uint8_t>(actor + L::kActorOffModelReadyFlag) != 0) {
        call_vt(c, actor, L::kActorVtModelReady, 0.0f, false);
        guest::wr<uint8_t>(actor + L::kActorOffModelReadyFlag, 0);
    }
    if (draw_flag != 0 && (!gm || !guest::ok(gm + L::kGmFlagsOff, 1) || (guest::rd<uint8_t>(gm + L::kGmFlagsOff) & L::kGmActiveBit))) {
        set_s0(c, dt);
        guest::call(c, base + L::kActorModelPostB, actor + L::kActorOffModelPostB, actor);
        set_s0(c, dt);
        guest::call(c, base + L::kActorModelPostC, actor + L::kActorOffModelPostC, actor);
    }
    if (guest::rd<uint32_t>(actor + L::kActorOffModelPostDGate) == 0 && model_flag != 0) {
        guest::call(c, base + L::kActorModelPostD, actor + L::kActorOffAnimPlay, actor);
    }
    // Intentionally OMIT 0x26a81c (actor + 0x1eb0 gameplay action/behavior component -> 0x276950/0x275760/0x3ee8fc/0x2b7a7c)
    // and 0x26ae58 (action transition/Link Play callback) on puppets.
}

// Wholesale replacement of 0x26b0f0 (actor animation/visual step):
// Runs all visual/animation sub-steps; runs vt+0x108 ONLY on own player (slot 0 locomotion);
// omits 0x26d944 (unstuck warp -> 0x275760 -> writes R) for ALL actors on the client.
void actor_anim_step(::Ctx* c, uint64_t base, uint64_t actor, float dt, bool is_own) {
    if (!actor || !guest::ok(actor + L::kActorOffAnimFlagByte + 1, 1)) return;

    guest::call(c, base + L::kActorAnimPre, actor + L::kActorOffAnimPre);
    set_s0(c, dt);
    guest::call(c, base + L::kActorAnimPlay, actor + L::kActorOffAnimPlay, actor);
    set_s0(c, dt);
    guest::call(c, base + L::kActorAnimFace, actor + L::kActorOffAnimFace, actor);

    // Scale interpolation timer (actor + 0x1f70..0x1f7c -> actor + 0x1f80 + 0xe4)
    float scale_t = guest::rd<float>(actor + L::kActorOffScaleTimer);
    if (scale_t > 0.0f) {
        scale_t = std::max(0.0f, scale_t - dt);
        guest::wr<float>(actor + L::kActorOffScaleTimer, scale_t);
        const float dur = guest::rd<float>(actor + L::kActorOffScaleTimer + 4);
        const float v0 = guest::rd<float>(actor + L::kActorOffScaleTimer + 8);
        const float v1 = guest::rd<float>(actor + L::kActorOffScaleTimer + 12);
        if (dur > 0.0f) {
            const float f = (dur - scale_t) / dur;
            guest::wr<float>(actor + L::kActorOffAnimScale + L::kActorAnimScaleValOff, v0 + f * (v1 - v0));
        }
    }
    guest::call(c, base + L::kActorAnimScale, actor + L::kActorOffAnimScale, actor);

    guest::call(c, base + L::kActorAnimGroundA, actor);
    if (guest::rd<uint32_t>(actor + L::kActorOffAnimFlagSrc) != 0) {
        const uint8_t b = guest::rd<uint8_t>(actor + L::kActorOffAnimFlagByte);
        guest::wr<uint8_t>(actor + L::kActorOffAnimFlagByte, static_cast<uint8_t>(b & 0xfe));
    }
    guest::call(c, base + L::kActorAnimGroundB, actor);

    // Slot 0 own player keeps vt+0x108 (0x2d9b20) for A2 locomotion; puppets NEVER call vt+0x108 (0x298b20 / remote 0x2d9b20).
    if (is_own) call_vt(c, actor, L::kActorVtLogic, dt, true);

    guest::call(c, base + L::kActorAnimPostA, actor);

    // Local move-target sync + kActorAnimPostB (0x26cc3c -> kStartBaseLocomotion) run ONLY on the own player;
    // on puppets they restart base locomotion when local velocity == 0 and override remote_anim::play_motion back to idle (53).
    if (is_own) {
        const uint64_t vt = guest::rd<uint64_t>(actor);
        bool gate = false;
        if (vt && guest::ok(vt + L::kActorVtMoveGate, 8)) {
            if (const uint64_t fn = guest::rd<uint64_t>(vt + L::kActorVtMoveGate))
                gate = (guest::call(c, fn, actor) & 1u) != 0;
        }
        if (!gate) gate = static_cast<uint32_t>(guest::call(c, base + L::kActorMoveGateCheck, 0xffff)) != 0;
        if (gate) {
            const uint64_t ref_ptr = guest::deref(base + L::kGotMoveRef);
            const float ref = (ref_ptr && guest::ok(ref_ptr, 4)) ? guest::rd<float>(ref_ptr) : 0.0f;
            const float v0 = guest::rd<float>(actor + L::kActorOffMoveSrcA);
            constexpr float kEps = 1.1920929e-5f;
            const uint64_t src = (std::fabs(v0 - ref) > kEps) ? (actor + L::kActorOffMoveSrcA) : (actor + L::kActorOffMoveSrcB);
            guest::wr<uint32_t>(actor + L::kActorOffMoveDst, guest::rd<uint32_t>(src));
            guest::wr<uint16_t>(actor + L::kActorOffMoveDst + 4, guest::rd<uint16_t>(src + 4));
        }
        set_s0(c, dt);
        guest::call(c, base + L::kActorAnimPostB, actor);
    }
    // Intentionally OMIT 0x26d020 and 0x26d1b8 (IsOnline Link Play net replication -> 0x3c0200 -> 0x275760).
    guest::call(c, base + L::kActorAnimPostE, actor);
    // Intentionally OMIT tail-call 0x26d944 (unstuck warp -> 0x275760 -> R+0x7aa9b4 / 0x373380 -> R+0x23c6d8).
}

// Wholesale visual-only replacement of 0x273abc + vt+0x60 (0x273a44) for puppets:
// Runs draw-flag pos sync (sets kActorXformFlag), 0x27451c(6,1)/(9,0), vt+0x438, visual post-bone
// (0x3fab00 directly for remote player puppets; vt+0x110 0x29d0b8 for residents), clears +0x515,
// and commits skeleton 0x3e731c; omits 0x276950 (carry/detach R writes), Player 0x258b78, and vt+0x68.
void puppet_post_step(::Ctx* c, uint64_t base, uint64_t actor, float dt, bool is_player) {
    if (!actor || !guest::ok(actor + L::kActorOffXformSkip + 1, 1)) return;
    if (guest::rd<uint8_t>(actor + L::kActorDrawFlag) != 0) {
        const uint64_t vt = guest::rd<uint64_t>(actor);
        if (vt && guest::ok(vt + L::kActorVtGetPos, 8)) {
            if (const uint64_t get_pos = guest::rd<uint64_t>(vt + L::kActorVtGetPos)) {
                const uint64_t pos_ptr = guest::call(c, get_pos, actor);
                if (pos_ptr && guest::ok(pos_ptr, 16) && guest::ok(base + L::kActorXformBias, 16)) {
                    float p[4] = {}, b[4] = {};
                    guest::read(pos_ptr, p, sizeof p);
                    guest::read(base + L::kActorXformBias, b, sizeof b);
                    for (unsigned i = 0; i < 4; ++i) p[i] += b[i];
                    guest::wr<uint8_t>(actor + L::kActorXformFlag, 1);
                    for (unsigned i = 0; i < 4; ++i) guest::wr<float>(actor + L::kActorOffXformPos + uint64_t{i} * 4, p[i]);
                }
            }
        }
    }
    if (guest::rd<uint8_t>(actor + L::kActorOffXformSkip) != 0) {
        guest::wr<uint8_t>(actor + L::kActorOffXformSkip, 0);
    } else {
        guest::call(c, base + L::kActorAttachSnap, actor, actor + L::kActorOffXformVecA, 6, 1);
    }
    guest::call(c, base + L::kActorAttachSnap, actor, actor + L::kActorOffXformVecB, 9, 0);
    call_vt(c, actor, L::kActorVtXformPost, dt, true);

    if (is_player) {
        if (guest::ok(actor + L::kActorOffPlayerPostBone, 8))
            guest::call(c, base + L::kActorPlayerPostBone, actor + L::kActorOffPlayerPostBone, actor);
    } else {
        call_vt(c, actor, L::kActorVtPostBone, 0.0f, false);
    }
    guest::wr<uint8_t>(actor + L::kActorOffPostDirty, 0);
    set_s0(c, dt);
    guest::call(c, base + L::kActorSkelCommit, actor + L::kActorOffSkel);
}

struct ActorEntry {
    uint64_t actor;
    bool is_own;
    bool is_player;
};

void collect_actors(uint64_t pm, std::vector<ActorEntry>& out) {
    out.clear();
    if (!pm || !guest::ok(pm + L::kManagerKind4 + L::kManagerKind4Count * 8, 8)) return;
    for (unsigned i = 0; i < L::kManagerPlayers; ++i) {
        const uint64_t a = guest::rd<uint64_t>(pm + L::kManagerPlayer + uint64_t{i} * 8);
        if (a && guest::ok(a, 8)) out.push_back({a, i == 0, true});
    }
    for (unsigned i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::rd<uint64_t>(pm + L::kManagerKind2 + uint64_t{i} * 8);
        if (!a || !guest::ok(a + L::kActorRemovedStateOff + 1, 1)) continue;
        if (guest::rd<uint8_t>(a + L::kActorRemovedStateOff) == 8) continue;
        out.push_back({a, false, false});
    }
    for (unsigned i = 0; i < L::kManagerKind3Count; ++i) {
        const uint64_t a = guest::rd<uint64_t>(pm + L::kManagerKind3 + uint64_t{i} * 8);
        if (a && guest::ok(a, 8)) out.push_back({a, false, false});
    }
    for (unsigned i = 0; i < L::kManagerKind4Count; ++i) {
        const uint64_t a = guest::rd<uint64_t>(pm + L::kManagerKind4 + uint64_t{i} * 8);
        if (a && guest::ok(a, 8)) out.push_back({a, false, false});
    }
    // The kind-5 group 3.0.0 added (PM + 0x490, 4 slots) every phase of the game's PM update runs (0x2affa0 / 0x2b01a0 /
    // 0x2b0680 / 0x2b09a0 after the kind-4 slots).
    if (!guest::ok(pm + L::kManagerKind5 + L::kManagerKind5Count * 8, 8)) return;
    unsigned seen = 0;
    for (unsigned i = 0; i < L::kManagerKind5Count; ++i) {
        const uint64_t a = guest::rd<uint64_t>(pm + L::kManagerKind5 + uint64_t{i} * 8);
        if (!a || !guest::ok(a, 8)) continue;
        out.push_back({a, false, false});
        ++seen;
    }
    if (seen != g_state.kind5_seen) {
        const uint64_t a0 = guest::rd<uint64_t>(pm + L::kManagerKind5);
        const uint64_t vt0 = (a0 && guest::ok(a0, 8)) ? guest::rd<uint64_t>(a0) : 0;
        NXLOG_I(kTag, "puppets: kind-5 actors %u -> %u (slot 0 actor 0x%llx vt 0x%llx); run as puppets like kind 3/4",
                g_state.kind5_seen, seen, static_cast<unsigned long long>(a0), static_cast<unsigned long long>(vt0));
        g_state.kind5_seen = seen;
    }
}

// (PM, actor id) -> actor or 0, through the game's lookup 0x2a8384 [0x281360]. The id sits above the call's stack.
uint64_t find_actor(::Ctx* c, uint64_t base, uint64_t pm, uint16_t id) {
    const uint64_t sp = guest::scratch(c, 0x40);
    guest::wr<uint16_t>(sp + 0x30, id);
    return guest::call(c, base + L::kActorFind, pm, sp + 0x30, 0, 0, 0, sp + 0x20);
}

// 3.0.0 visibility / motion-pack budget: a port of the PM update's tail 0x2b0ba0..0x2b0dd0 (2.0.1a called it as 0x288e80), with the
// game's own helpers. The client never runs 0x2b09a0 (kGmPostFrame is cut), so this is the only place the budget runs. Steps:
// gate, the 1 s refresh 0x2b3ca0 (zeroes kPmVisTimer itself), the in-flight count over the id list at kPmVisCount, then the walk of
// kPmVisList: state 1 waits for the model and clears (re-arming the extra timer when edge-flags bit 7 is set), state 2 requests a
// motion pack through 0x2b0dfc while fewer than the cap are in flight. Differences from the game: unresolved ids are skipped (the game
// has no null check) and the id count is clamped to the list's 128 slots; both are counted in the log.
void vis_budget(::Ctx* c, uint64_t base, uint64_t pm, float dt) {
    BudgetStats& st = g_state.budget;
    ++st.runs;

    const uint64_t cm = guest::deref(guest::deref(base + L::kCharaManagerRoot));
    const bool cm_on = cm && guest::ok(cm + L::kVisGateCmByte, 1) && guest::rd<uint8_t>(cm + L::kVisGateCmByte) != 0;
    const uint64_t isl = guest::deref(guest::deref(base + L::kIslandRoot));
    const bool have_phase = isl && guest::ok(isl + L::kIslandPhase, 4);
    const uint32_t phase = have_phase ? guest::rd<uint32_t>(isl + L::kIslandPhase) : 0xffffffffu;
    const uint64_t gm = guest::deref(guest::deref(base + L::kGameManagerGot));
    const uint8_t gm_flags = (gm && guest::ok(gm + L::kGmFlagsOff, 1)) ? guest::rd<uint8_t>(gm + L::kGmFlagsOff) : 0;
    // 0x2b0bb0..0x2b0bd4: chara byte set and phase - 15 not in [-12, -1]; else 0x2b0bd8..0x2b0bf4: GM present with 0x80 | 0x20.
    const bool open = (cm_on && have_phase && !(phase >= 3 && phase <= 14)) ||
                      (gm && (gm_flags & L::kVisGateGmBits) == L::kVisGateGmBits);
    if (!st.first_logged || open != st.last_open) {
        if (st.first_logged) ++st.gate_flips;
        if (!st.first_logged || st.gate_flips <= 8)
            NXLOG_I(kTag, "puppets: 3.0.0 budget gate %s (chara byte %d, island phase %d/%u, gm 0x%llx flags 0x%02x)%s",
                    open ? "open" : "closed", cm_on ? 1 : 0, have_phase ? 1 : 0, phase, static_cast<unsigned long long>(gm),
                    gm_flags, st.gate_flips == 8 ? "; further flips only counted" : "");
        st.first_logged = true;
        st.last_open = open;
    }
    if (!open) {
        ++st.gated;
        return;
    }

    // 0x2b0bf8..0x2b0c1c: not a Link Play visitor -> sum dt, refresh once it reaches 1 s.
    if ((guest::call(c, base + L::kIsVisitor, 0) & 1u) == 0 && guest::ok(pm + L::kPmVisTimer, 4)) {
        const float t = guest::rd<float>(pm + L::kPmVisTimer) + dt;
        guest::wr<float>(pm + L::kPmVisTimer, t);
        if (!(t < 1.0f)) {
            guest::call(c, base + L::kVisBudgetRefresh, pm);
            ++st.refreshes;
        }
    }

    // 0x2b0c20..0x2b0ca8: in flight = sum over the id list of (edge-flags bit 7 ? 1 : kActorVisInflight).
    constexpr int32_t kIdSlots = 128;
    const uint64_t ids = pm + L::kPmVisCount;
    int32_t inflight = 0;
    int32_t n_ids = guest::ok(ids, 4 + 2 * kIdSlots + 2) ? guest::rd<int32_t>(ids) : 0;
    if (n_ids > kIdSlots) {
        ++st.clamped;
        n_ids = kIdSlots;
    }
    for (int32_t i = 0; i < n_ids; ++i) {
        const uint64_t slot = (i < guest::rd<int32_t>(ids)) ? ids + 4 + 2 * uint64_t(i) : ids + 4 + 2 * uint64_t(kIdSlots);
        const uint64_t a = find_actor(c, base, pm, guest::rd<uint16_t>(slot));
        if (!a || !guest::ok(a + L::kActorVisInflight, 1)) {
            ++st.bad_ids;
            continue;
        }
        inflight += (guest::rd<uint8_t>(a + L::kActorOffEdgeFlags) & 0x80u) ? 1 : guest::rd<uint8_t>(a + L::kActorVisInflight);
    }
    st.ids = n_ids;

    // 0x2b0cac..0x2b0db4: walk the list; the pointer and count are re-read after each actor, as the game does.
    int32_t cap = 0;
    if (const uint64_t cfg = guest::deref(guest::deref(guest::deref(base + L::kGotVisCfg))); cfg && guest::ok(cfg + L::kVisBudgetCapOff, 4))
        cap = guest::rd<int32_t>(cfg + L::kVisBudgetCapOff);
    st.cap = cap;
    st.list = 0;
    for (int32_t i = 0;; ++i) {
        if (!guest::ok(pm + L::kPmVisListCount, 4)) break;
        const uint64_t list = guest::rd<uint64_t>(pm + L::kPmVisList);
        const int32_t n = guest::rd<int32_t>(pm + L::kPmVisListCount);
        if (!list || i >= n || !guest::ok(list + 2 * uint64_t(i), 2)) break;
        st.list = n;
        const uint64_t a = find_actor(c, base, pm, guest::rd<uint16_t>(list + 2 * uint64_t(i)));
        if (!a || !guest::ok(a, 8) || !guest::ok(a + L::kActorVisInflight, 1)) {
            ++st.bad_ids;
            continue;
        }
        const uint8_t state = guest::rd<uint8_t>(a + L::kActorVisState);
        if (state == 2) {
            const uint64_t vt = guest::rd<uint64_t>(a);
            const uint64_t fn = (vt && guest::ok(vt + L::kActorVtVisOwner, 8)) ? guest::rd<uint64_t>(vt + L::kActorVtVisOwner) : 0;
            const uint64_t owner = fn ? guest::call(c, fn, a) : 0;
            if (!owner || !guest::ok(owner + L::kVisOwnerCooldown, 4)) {
                ++st.skip_owner;
            } else if (inflight >= cap) {
                ++st.skip_cap;
            } else if (!(guest::rd<float>(owner + L::kVisOwnerCooldown) <= 0.0f)) {
                ++st.skip_cooldown;
            } else {
                const bool asked = (guest::call(c, base + L::kActorMotionRequest, a) & 1u) != 0;
                inflight += asked ? 1 : 0;
                st.requests += asked ? 1 : 0;
            }
        } else if (state == 1) {
            const uint8_t ph = guest::rd<uint8_t>(a + L::kActorModelPhase);
            const bool loaded = ph > 3 || (ph == 2 && guest::rd<uint8_t>(a + L::kActorModelFlag) != 0);
            if (!loaded || guest::rd<float>(a + L::kActorOffExtraTimer) > 0.0f) {
                ++st.waiting;
                continue;
            }
            if (guest::rd<uint8_t>(a + L::kActorOffEdgeFlags) & 0x80u) {
                guest::wr<uint8_t>(a + L::kActorVisRearm, static_cast<uint8_t>(guest::rd<uint8_t>(a + L::kActorVisRearm) | 2u));
                guest::wr<float>(a + L::kActorOffExtraTimer, 1.0f);
                ++st.rearmed;
            }
            guest::wr<uint8_t>(a + L::kActorVisState, 0);
            ++st.cleared;
        } else if (state != 0) {
            ++st.other_state;
        }
    }
    st.inflight = inflight;
}

// 3.0.0: one rate-limited line with the window's counts, enough to tell from a tester log whether puppets get their motion packs.
void log_summary(const std::vector<ActorEntry>& actors) {
    if (++g_state.ticks % kSummaryTicks != 0) return;
    unsigned drawn = 0, modeled = 0, edge7 = 0, players = 0;
    for (const ActorEntry& e : actors) {
        if (e.is_player) ++players;
        if (!guest::ok(e.actor + L::kActorVisInflight, 1)) continue;
        drawn += guest::rd<uint8_t>(e.actor + L::kActorDrawFlag) != 0;
        modeled += guest::rd<uint8_t>(e.actor + L::kActorModelFlag) != 0;
        edge7 += (guest::rd<uint8_t>(e.actor + L::kActorOffEdgeFlags) & 0x80u) != 0;
    }
    BudgetStats& st = g_state.budget;
    NXLOG_I(kTag,
            "puppets: %llu ticks, %zu actors (%u players, %u kind-5), drawn %u, model %u, edge bit7 %u; budget %llu runs, %llu gated "
            "(%llu flips), %llu refreshes, ids %d in flight %d cap %d list %d, requests %llu, skipped owner %llu cap %llu "
            "cooldown %llu, state1 waiting %llu cleared %llu rearmed %llu, other states %llu, bad ids %llu, clamped %llu",
            static_cast<unsigned long long>(g_state.ticks), actors.size(), players, g_state.kind5_seen, drawn, modeled, edge7,
            static_cast<unsigned long long>(st.runs), static_cast<unsigned long long>(st.gated),
            static_cast<unsigned long long>(st.gate_flips), static_cast<unsigned long long>(st.refreshes), st.ids, st.inflight, st.cap,
            st.list, static_cast<unsigned long long>(st.requests), static_cast<unsigned long long>(st.skip_owner),
            static_cast<unsigned long long>(st.skip_cap), static_cast<unsigned long long>(st.skip_cooldown),
            static_cast<unsigned long long>(st.waiting), static_cast<unsigned long long>(st.cleared),
            static_cast<unsigned long long>(st.rearmed), static_cast<unsigned long long>(st.other_state),
            static_cast<unsigned long long>(st.bad_ids), static_cast<unsigned long long>(st.clamped));
    const bool first_logged = st.first_logged, last_open = st.last_open;
    const uint64_t flips = st.gate_flips;
    st = BudgetStats{};
    st.first_logged = first_logged;
    st.last_open = last_open;
    st.gate_flips = flips;
}

}  // namespace

void tick(::Ctx* c, uint64_t base, uint64_t gm, float dt) {
    const uint64_t pm = guest::deref(base + L::kPlayerManager);
    if (!pm) return;
    std::vector<ActorEntry> actors;
    actors.reserve(80);
    collect_actors(pm, actors);

    // 3.0.0 [2.0.1a] game phases: 0x2afed0 [0x288574] -> 0x2affa0 [0x288640], 0x2b01a0 [0x2887e0], 0x2b0680 [0x2889c0], then
    // 0x2b09a0 [0x288c80] from kGmPostFrame. The client runs none of them (both frames are replaced, kGmPostFrame is cut), so the
    // per-actor jobs 0x2b01a0 registers (0xb1224 / 0xb1284, all run and waited inside it) never run either.
    // Phase 1 (replaces 0x288640): own player runs vt+0x58 (0x2faca0); puppets run pure puppet_pre_step (includes 0x268a80 model loader FSM).
    // Remote player puppets also tick kLookApply (0x2d81f4) so their async outfit/hair/skin build finishes once the model is ready.
    // 3.0.0's resident vt+0x58 (0x28b6e0) adds two sub-steps after the render submit, 0x28e480(actor + 0x2528) and
    // 0x28e7e8(actor + 0x2580); they read save data by creature id and are left out like the other logic sub-steps.
    for (const ActorEntry& e : actors) {
        if (e.is_own) {
            call_vt(c, e.actor, L::kActorVtPreStep, dt, true);
        } else {
            puppet_pre_step(c, base, pm, gm, e.actor, dt);
            if (e.is_player && guest::ok(e.actor + L::kPlayerLook, 0x110))
                guest::call(c, base + L::kLookApply, e.actor + L::kPlayerLook);
        }
    }

    // Phase 2 (replaces 0x2887e0 / 0x26b0f0): anim/visual step (vt+0x108 only on own player; 0x26d020/0x26d1b8/0x26d944 omitted on all).
    // 3.0.0 split 0x26b0f0 into 0x2916bc (to kActorAnimGroundB) and 0x291898 (from kActorAnimPostA, tail 0x293e48 = 0x26d944) and
    // hoisted vt+0x108 into 0x2b01a0. Residents run as three jobs: 0x2bdb9c = 0x2916bc + 0x2bdc38 (kResidentUpdate), 0x2bdbdc =
    // 0x2c5d60 [0x29c820], 0x2bdbf8 = 0x2be324 + 0x291898. 0x2bdc38, 0x2c5d60 and 0x2be324 are the three pieces of 2.0.1a's resident
    // vt+0x108 body 0x298b20 (its vt slot is now a bare ret), so leaving them out keeps 2.0.1a's puppet behaviour.
    for (const ActorEntry& e : actors) {
        actor_anim_step(c, base, e.actor, dt, e.is_own);
    }

    // Phase 3 (replaces 0x2889c0): post-update 0x26da4c(actor, 0, dt).
    for (const ActorEntry& e : actors) {
        set_s0(c, dt);
        guest::call(c, base + L::kActorPostSync, e.actor, 0);
    }

    // Phase 4 (replaces 0x288c80): visual skeleton/transform commit (omitting 0x276950/0x258b78/vt+0x68 on puppets) + 0x288e80 visibility/LOD budget owner
    // (3.0.0: the budget is inlined in 0x2b09a0, ported as vis_budget).
    for (const ActorEntry& e : actors) {
        if (e.is_own) call_vt(c, e.actor, L::kActorVtPostStep, dt, true);
        else puppet_post_step(c, base, e.actor, dt, e.is_player);
    }
    vis_budget(c, base, pm, dt);
    log_summary(actors);
}

}  // namespace nxrt::games::pkp::world::terminal::puppets
