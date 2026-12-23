// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client write wall (pkp_terminal_wall.h).
#include "world/terminal/pkp_terminal_wall.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/write_watch.h"
#include "ui/pkp_screens.h"
#include "world/client/pkp_world_apply.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_anim.h"
#include "world/shared/pkp_world_placing.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"
#include "world/terminal/pkp_terminal_input.h"

namespace nxrt::games::pkp::world::terminal::wall {
namespace {

namespace L = layout;
namespace ww = nxrt::mem::ww;
using proto::kTag;

constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kAllocGran = 0x10000;
constexpr uint64_t kSaveRootSize = 0x170a3c0;  // single contiguous allocation in 0x22f520

constexpr uint64_t kDigSpotReward = M(0xa4af20);   // non-A1 side effect inside SetBlock (0x137e20)
// F3 Census remaining R writers (all eliminated cleanly -> zero hot-page exclusions!):
constexpr uint64_t kCamPostUpdate = M(0x893a0);    // camera post-step: skip R+0x6cfde0..+0x6cfde8 save-sync, keep vt+0x38 + 0x83d00 + timers
constexpr uint64_t kCamPostCore = M(0x89560);
constexpr uint64_t kMinimapJob = M(0x11619c0);     // m_mapSaveData (R+0x4a5428) background minimap reveal worker (calls 0x1047704)
constexpr uint64_t kMinimapWriter = M(0x1166ba4);  // m_mapSaveData (R+0x4a5428) minimap reveal writer
constexpr uint64_t kArrivalFlagsA = M(0x551940);   // item/dex/tutorial save-flag sync (R+0x94630)
constexpr uint64_t kArrivalFlagsB = M(0x551ea0);   // event/campaign/area flag writer (R+0x6cecb4)
constexpr uint64_t kPartyRestore = M(0x6d29a0);    // party/follower save-restore (R+0x740154)
// Follow-up census leaf R writers (0x300080/vt+0x60/0x1e31c0 + live deck-world joins):
constexpr uint64_t kSaveLeafA = M(0x3509c0);       // R+0x779c5b
constexpr uint64_t kSaveLeafB = M(0x429d88);       // R+0x76766c
constexpr uint64_t kSaveLeafC = M(0x356444);       // R+0x7aa9c0
constexpr uint64_t kSaveLeafD = M(0x2e29a4);       // R+0x7b8279
constexpr uint64_t kSaveLeafE = M(0x2d02c0);       // R+0x7b80f0
constexpr uint64_t kEnvSaveLeaf = M(0x54e3a0);     // R+0x13d3a5a
constexpr uint64_t kStageSaveLeafA = M(0xaa96d8);  // R+0x13e29c0..a80
constexpr uint64_t kStageSaveLeafB = M(0x681fb8);  // R+0xa51590
constexpr uint64_t kPlayerSaveFlag = M(0x308ff0);  // R+0x7416b4 (player status/form save mirror inside 0x2d9b20)
constexpr uint64_t kPlayerSaveTool = M(0x317340);  // R+0x13e0990 (equipped/active tool save mirror inside 0x2d9b20)
constexpr uint64_t kAbilityUseSave = M(0x328880);  // R+0x250c58 / R+0x6d82ec (ability PP/stamina + use-count save writer)

thread_local int g_owner_depth = 0;

struct State {
    uint64_t base = 0;
    Mode mode = Mode::Census;
    uint64_t root = 0;
    ww::Region* region = nullptr;
    uint64_t first_page = 0;      // interior pages [first_page, first_page + armed_pages) avoiding unaligned heap boundary pages
    uint64_t armed_pages = 0;
    void* alias_view = nullptr;   // dual-mapped RW private view when heap_has_section()
    uint64_t alias_base_off = 0;  // heap offset of alias_view[0]
    uint64_t alias_size = 0;
    bool is_armed = false;
    std::atomic<uint64_t> violations{0};
    std::atomic<uint64_t> logic_violations{0};
    std::mutex log_mu;
    std::unordered_map<uint64_t, uint64_t> seen;  // key = (page << 24) ^ (guest_fn & 0xffffff) -> hit count
#if NXRT_TESTTOOLS
    std::vector<ViolationEntry> entries;
#endif
    std::vector<uint64_t> written_scratch;
    std::unordered_map<uint16_t, int64_t> pickup_drop_cd_ms;
    std::unordered_map<uint64_t, int64_t> pickup_part_cd_ms;
    std::unordered_map<uint32_t, int64_t> actor_hit_cd_ms;
    uint64_t cached_own_actor = 0;
    uint16_t cached_own_mov_idx = 0xffffu;
};

State& st() {
    static State s;
    return s;
}

const char* mode_name(Mode m) {
    switch (m) {
        case Mode::Census: return "census (log-only + re-arm)";
        case Mode::HardFail: return "hard-fail (abort)";
        case Mode::DetectLog: return "detect-and-log";
    }
    return "?";
}

const char* domain_of(uint32_t off) {
    for (const L::WorldDomain& d : L::kWorldDomains)
        if (off >= d.from && off < d.to) return d.name;
    if (off >= 0x1400f30u && off < 0x1401df0u) return "m_systemSave";
    return "unmapped";
}

ww::FaultAction on_write_fault(uint64_t addr, uint64_t host_rip, void*) {
    if (g_owner_depth > 0) return ww::FaultAction::Release;
    State& s = st();
    const uint64_t count = s.violations.fetch_add(1, std::memory_order_relaxed) + 1;
    const uint64_t guest_fn = nxrt::guest_function_of(host_rip);
    const uint64_t fn_rel = (guest_fn && s.base && guest_fn >= s.base) ? (guest_fn - s.base) : guest_fn;
    const uint32_t r_off = (s.root && addr >= s.root) ? static_cast<uint32_t>(addr - s.root) : 0;
    const char* dom = domain_of(r_off);

    bool should_log = true;
    uint64_t hits = 1;
    {
        std::lock_guard<std::mutex> lk(s.log_mu);
        const uint64_t key = ((addr >> 12) << 24) ^ (fn_rel & 0xffffffull);
        hits = ++s.seen[key];
#if NXRT_TESTTOOLS
        if (s.entries.size() < 64 && hits == 1)
            s.entries.push_back({false, r_off, fn_rel, hits, dom, ""});
        else {
            for (auto& e : s.entries)
                if (!e.is_logic && (e.r_off >> 12) == (r_off >> 12) && e.fn_rel == fn_rel) { e.hits = hits; break; }
        }
#endif
        if (s.mode == Mode::DetectLog) should_log = (hits == 1);
        else if (s.mode == Mode::Census) should_log = (hits <= 5 || hits % 100 == 0);
    }

    if (should_log) {
        NXLOG_E(kTag, "write-wall VIOLATION #%llu [%s]: write to R+0x%x (%s, addr 0x%llx) from main+0x%llx (host RIP 0x%llx, hit #%llu)",
                static_cast<unsigned long long>(count), mode_name(s.mode), r_off, dom,
                static_cast<unsigned long long>(addr), static_cast<unsigned long long>(fn_rel),
                static_cast<unsigned long long>(host_rip), static_cast<unsigned long long>(hits));
        if (s.mode == Mode::HardFail) {
            nxrt::log_flush();
            std::abort();
        }
    }

    return s.mode == Mode::HardFail ? ww::FaultAction::Abort : ww::FaultAction::Release;
}

// Non-A1 dig-spot/drop/sound trigger inside SetBlock (0x137e20): never run on terminal client.
// Replicated server cell applies run inside OwnerScope (g_owner_depth > 0); only count unauthorized calls outside OwnerScope.
int on_dig_spot_reward(::Ctx*, uint64_t, void*) {
    if (g_owner_depth == 0) record_logic_violation("dig_spot_reward invoked on client", kDigSpotReward);
    return 1;
}

// Wholesale off-R replacements for SetPosition (0x2e3e1c), GetPosition (0x2e4084), SetHeading (0x2e4314),
// and GetHeading (0x2e4420): read/write the actor's off-R transform fields (+kPosition, +kHeading, body +0x70/+0x80/+0xb8)
// directly without touching R or inspecting link registers.
int on_set_position(::Ctx* c, uint64_t, void*) {
    const uint64_t base = st().base;
    const uint64_t actor = c->x[0];
    const uint64_t pos_ptr = c->x[1];
    const uint32_t sync_body = static_cast<uint32_t>(c->x[2]);
    if (!base || !actor || !pos_ptr || !guest::ok(pos_ptr, 16) || !guest::ok(actor + L::kPosition, 16)) return 1;
    float p[4];
    std::memcpy(p, reinterpret_cast<const void*>(pos_ptr), sizeof p);
    const float raw_y = p[1];
    // Native 0x2e3e1c Y-floor clamp when the world global is active.
    if (guest::deref(base + L::kWorld) != 0) {
        const int32_t cell_y = static_cast<int32_t>(std::trunc(raw_y / 100.0f));
        if (static_cast<int16_t>(cell_y & 0xffff) < 1) p[1] = 100.0f;
    }
    // Native 0x2e3e1c early-return guard below the stage floor limit (compares raw input y).
    const uint64_t guard = guest::deref(base + L::kSetPosGuardRoot);
    if (guard && guest::ok(guard + L::kSetPosGuardActive, 1) &&
        guest::rd<uint8_t>(guard + L::kSetPosGuardMode) <= 5 &&
        guest::rd<uint8_t>(guard + L::kSetPosGuardActive) != 0) {
        const uint64_t s0 = guest::deref(guest::deref(base + L::kGotVisCfg));
        const uint64_t s1 = s0 ? guest::deref(s0 + 8) : 0;
        if (s1 && guest::ok(s1 + L::kSetPosLimitOff, 4)) {
            const float limit = static_cast<float>(guest::rd<int32_t>(s1 + L::kSetPosLimitOff)) - 100.0f;
            if (raw_y <= limit) return 1;
        }
    }
    std::memcpy(reinterpret_cast<void*>(actor + L::kPosition), p, sizeof p);
    if (sync_body && guest::ok(actor + L::kPlayerBody, 8)) {
        const uint64_t body = guest::rd<uint64_t>(actor + L::kPlayerBody);
        if (body && guest::ok(body + L::kBodyFlags, 2)) {
            std::memcpy(reinterpret_cast<void*>(body + L::kBodyPos0), p, sizeof p);
            std::memcpy(reinterpret_cast<void*>(body + L::kBodyPos1), p, sizeof p);
            const uint16_t flags = guest::rd<uint16_t>(body + L::kBodyFlags);
            guest::wr<uint16_t>(body + L::kBodyFlags, static_cast<uint16_t>(flags & ~uint16_t{5}));
        }
    }
    return 1;
}

int on_get_position(::Ctx* c, uint64_t, void*) {
    c->x[0] = c->x[0] + L::kPosition;
    return 1;
}

int on_set_heading(::Ctx* c, uint64_t, void*) {
    const uint64_t actor = c->x[0];
    float h = c->v[0].f[0];
    if (!actor || !std::isfinite(h) || !guest::ok(actor + L::kHeading, 4)) return 1;
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    if (h > kPi) h -= kTwoPi;
    else if (h < -kPi) h += kTwoPi;
    guest::wr<float>(actor + L::kHeading, h);
    return 1;
}

int on_get_heading(::Ctx* c, uint64_t, void*) {
    const uint64_t actor = c->x[0];
    std::memset(&c->v[0], 0, sizeof c->v[0]);
    if (actor && guest::ok(actor + L::kHeading, 4)) c->v[0].f[0] = guest::rd<float>(actor + L::kHeading);
    return 1;
}

// Camera post-step (0x83b40): runs vt+0x38 + 0x83d00(cm, dt) + timers without the pure save-sync write to R+0x6cfde0..+0x6cfde8.
int on_cam_post_update(::Ctx* c, uint64_t, void*) {
    const uint64_t base = st().base;
    const uint64_t cm = c->x[0];
    if (!base || !cm || !guest::ok(cm + 0xd4cull, 4)) return 0;
    if (guest::rd<uint8_t>(cm + 0xd0aull) == 0) return 1;
    const float dt = c->v[0].f[0];
    const int8_t idx = static_cast<int8_t>(guest::rd<uint8_t>(cm + 0xd08ull));
    if (idx >= 0 && idx < 16) {
        const uint64_t cam = guest::rd<uint64_t>(cm + 0xc98ull + static_cast<uint64_t>(idx) * 8);
        if (cam && guest::ok(cam, 8)) {
            const uint64_t vt = guest::rd<uint64_t>(cam);
            if (vt && guest::ok(vt + 0x38, 8)) {
                const uint64_t fn = guest::rd<uint64_t>(vt + 0x38);
                if (fn) guest::call(c, fn, cam);
            }
        }
    }
    c->v[0].d[0] = 0;
    c->v[0].d[1] = 0;
    c->v[0].f[0] = dt;
    guest::call(c, base + kCamPostCore, cm);
    guest::wr<uint8_t>(cm + 0xd0bull, 1);
    const float t0 = guest::rd<float>(cm + 0xd44ull);
    if (t0 > 0.0f) guest::wr<float>(cm + 0xd44ull, t0 - dt);
    const float t1 = guest::rd<float>(cm + 0xd48ull);
    if (t1 > 0.0f) guest::wr<float>(cm + 0xd48ull, t1 - dt);
    return 1;
}

int cut_server_writer(::Ctx*, uint64_t, void*) { return 1; }

int cut_outside_owner(::Ctx*, uint64_t, void*) { return g_owner_depth == 0 ? 1 : 0; }

// Native equipped-slot sync (0x2e8678 kSetSlot / 0x2ec198 kBagHotbarSyncB):
// Write u16 bag_slot to R+kSelectedSlot via write_save (zero violations), refresh native item bar, and sync to server.
void apply_selected_slot(::Ctx* c, uint16_t bag_slot) {
    const uint64_t base = st().base;
    const uint64_t root = base ? guest::deref(base + L::kSaveRoot) : 0;
    if (root) write_save(root, static_cast<uint32_t>(L::kSelectedSlot), &bag_slot, sizeof bag_slot);
    if (base) guest::call(c, base + L::kItemBarRefresh, 0, 1, 1);
    input::notify_bar_slot(bag_slot);
}

int on_native_set_slot(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint16_t bag_slot = static_cast<uint16_t>(c->x[1] & 0xffffu);
    apply_selected_slot(c, bag_slot);
    return 1;
}

int on_native_hotbar_sync_b(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint8_t idx = static_cast<uint8_t>(c->x[1] & 0xffu);
    const uint16_t bag_slot = idx <= 9 ? static_cast<uint16_t>(L::kHandySlot0 + idx) : static_cast<uint16_t>(0xffffu);
    apply_selected_slot(c, bag_slot);
    return 1;
}

// Native ability setter (0x2f85f0): update off-R own+kPlayerAbility and native HUD/SFX via 0x2d7440,
// omit R+0x13e09a4 write, and notify recompia-server so server ability stays in sync.
int on_native_ability_set(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint64_t base = st().base;
    const uint64_t actor = c->x[0];
    const uint8_t ab = static_cast<uint8_t>(c->x[1] & 0xffu);
    const uint64_t own = base ? players::in_slot(base, 0) : 0;
    if (own && actor == own && ab <= 60 && guest::ok(own + L::kPlayerAbility, 1)) {
        guest::wr<uint8_t>(own + L::kPlayerAbility, ab);
        guest::call(c, base + L::kAbilityPresent, own);
        input::notify_ability(ab);
    }
    return 1;
}

uint16_t resolve_own_mov_idx(::Ctx* c, State& s) {
    const uint64_t own = players::in_slot(s.base, 0);
    if (!own) {
        s.cached_own_actor = 0;
        s.cached_own_mov_idx = 0xffffu;
        return 0xffffu;
    }
    if (own != s.cached_own_actor || s.cached_own_mov_idx >= L::kMovementCount) {
        s.cached_own_actor = own;
        s.cached_own_mov_idx = anim::movement_index(c, s.base, own);
    }
    return s.cached_own_mov_idx;
}

// Motion-graph local-control query (0x6e25c0(u16 mov_idx)): return 0 for all puppets (non-own mov_idx)
// so 0x6d1540 / 0x6d0f88 skip local zero-velocity transitions and keep server-streamed motions playing.
int on_move_is_local_controlled(::Ctx* c, uint64_t, void*) {
    State& s = st();
    if (!s.base) return 0;
    const uint16_t mov_idx = static_cast<uint16_t>(c->x[0] & 0xffffu);
    const uint16_t own_idx = resolve_own_mov_idx(c, s);
    if (own_idx >= L::kMovementCount || mov_idx == own_idx) return 0;
    c->x[0] = 0;
    return 1;
}

// Per-frame motion-graph transition evaluator (0x6d17b8(motion_ctrl)): in offline mode it checks
// IsOnline (0x257e44) first and bypasses 0x6e25c0, transitioning puppet walk motions back to idle on
// the very next frame. Skip it for all non-own mov_idx to match native Link Play (L_71006d1814).
int on_move_graph_eval(::Ctx* c, uint64_t, void*) {
    State& s = st();
    if (!s.base) return 0;
    const uint64_t motion_ctrl = c->x[0];
    if (!motion_ctrl || !guest::ok(motion_ctrl + 0x08, 8)) return 0;
    const uint64_t hdr = guest::rd<uint64_t>(motion_ctrl + 0x08);
    if (!hdr || !guest::ok(hdr + 0x1c, 4)) return 0;
    const uint16_t mov_idx = static_cast<uint16_t>(guest::rd<uint32_t>(hdr + 0x1c) & 0xffffu);
    const uint16_t own_idx = resolve_own_mov_idx(c, s);
    if (own_idx >= L::kMovementCount || mov_idx == own_idx) return 0;
    return 1;
}

// Ability hitbox hit on actor (0x428ea0): on residents, play pure-visual hit VFX locally and forward
// IntentType::ActorHit to the server so native hit-reaction AI & quest credit run authoritatively.
int on_ability_actor_hit(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    State& s = st();
    if (!s.base || !s.is_armed) return 0;
    const uint64_t target = c->x[2];
    const uint32_t chara = residents::chara_of(s.base, target);
    if (chara >= L::kCharaCount) return 0;
    const uint64_t sp = c->x[31];
    const uint8_t turn_flag = guest::ok(sp + 0x00, 1) ? guest::rd<uint8_t>(sp + 0x00) : 0;
    const uint64_t rec_ptr = guest::ok(sp + 0x08, 8) ? guest::rd<uint64_t>(sp + 0x08) : 0;
    const uint8_t skip_vfx = guest::ok(sp + 0x10, 1) ? guest::rd<uint8_t>(sp + 0x10) : 0;
    const uint8_t w6 = static_cast<uint8_t>(c->x[6] & 0xffu);
    if (!(skip_vfx & 1u)) {
        const uint16_t mov_idx = anim::movement_index(c, s.base, target);
        if (mov_idx < L::kMovementCount) guest::call(c, s.base + L::kAbilityHitVfx, mov_idx, w6);
    }
    const uint32_t ab = static_cast<uint32_t>(c->x[4] & 0xffu);
    const uint32_t key = (chara << 8) | ab;
    const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    auto it = s.actor_hit_cd_ms.find(key);
    if (it != s.actor_hit_cd_ms.end() && (now_ms - it->second) < 150) return 1;
    s.actor_hit_cd_ms[key] = now_ms;
    proto::Intent in;
    in.type = proto::IntentType::ActorHit;
    in.chara = static_cast<uint16_t>(chara);
    for (int k = 3; k <= 7; ++k) in.regs[k] = static_cast<uint32_t>(c->x[k]);
    in.flag = turn_flag;
    in.upper = skip_vfx;
    if (rec_ptr && guest::ok(rec_ptr, sizeof in.hit_rec))
        std::memcpy(in.hit_rec, reinterpret_cast<const void*>(rec_ptr), sizeof in.hit_rec);
    input::queue_intent(in);
    return 1;
}

// Native NPC talk start (0x3180e0): resolve resident chara from *(u16*)x2 and queue IntentType::Talk to server.
int on_native_talk_start(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint64_t base = st().base;
    const uint64_t id_ptr = c->x[2];
    if (base && id_ptr && guest::ok(id_ptr, 2)) {
        const uint16_t actor_id = guest::rd<uint16_t>(id_ptr);
        const uint64_t pm = players::manager(base);
        if (pm && guest::ok(pm + L::kManagerKind2 + L::kManagerKind2Count * 8, 8)) {
            for (unsigned i = 0; i < L::kManagerKind2Count; ++i) {
                const uint64_t a = guest::rd<uint64_t>(pm + L::kManagerKind2 + uint64_t{i} * 8);
                if (!a || !guest::ok(a + L::kPlayerActorId, 2)) continue;
                if (guest::rd<uint16_t>(a + L::kPlayerActorId) != actor_id) continue;
                const uint32_t chara = residents::chara_of(base, a);
                if (chara < L::kCharaCount) {
                    proto::Intent in;
                    in.type = proto::IntentType::Talk;
                    in.chara = static_cast<uint16_t>(chara);
                    in.actor = actor_id;
                    input::queue_intent(in);
                    NXLOG_I(kTag, "write-wall: intercepted native TalkStart (actor 0x%x, resident %u) -> queued server Talk", actor_id, chara);
                }
                break;
            }
        }
    }
    c->x[0] = 0;
    return 1;
}

int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void queue_pickup_drop(uint16_t net) {
    State& s = st();
    const int64_t t = now_ms();
    auto& last = s.pickup_drop_cd_ms[net];
    if (last != 0 && (t - last) < 250) return;
    last = t;
    proto::Intent in;
    in.type = proto::IntentType::Pickup;
    in.net = net;
    input::queue_intent(in);
}

void queue_pickup_part(const int16_t anchor[3], bool auto_inhale) {
    State& s = st();
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint16_t>(anchor[0])) << 32) |
                         (static_cast<uint64_t>(static_cast<uint16_t>(anchor[1])) << 16) |
                         static_cast<uint64_t>(static_cast<uint16_t>(anchor[2]));
    const int64_t t = now_ms();
    auto& last = s.pickup_part_cd_ms[key];
    if (last != 0 && (t - last) < 250) return;
    last = t;
    proto::Intent in;
    in.type = proto::IntentType::PickUpPart;
    in.cell[0] = anchor[0];
    in.cell[1] = anchor[1];
    in.cell[2] = anchor[2];
    in.block = auto_inhale ? 1 : 0;
    input::queue_intent(in);
}

// Native ground-drop pickup (0x9cdba0): never mutate R locally; route exact net slot to server.
int on_native_drop_pickup(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const int net = world::client::apply::net_of(c->x[1]);
    if (net >= 0) queue_pickup_drop(static_cast<uint16_t>(net));
    else input::queue_button(proto::RawButton::Interact, 0);
    c->x[0] = 0;
    return 1;
}

// Native placed-part manual pickup (0x1a921c): never mutate R locally; route exact anchor cell to server.
int on_native_part_pickup(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint64_t base = st().base;
    const uint64_t prec = c->x[0];
    int16_t anchor[3] = {};
    if (base && prec && placing::part_anchor(c, base, prec, anchor)) {
        queue_pickup_part(anchor, false);
    }
    c->x[0] = 0;
    return 1;
}

// Native AOE inhale / walk-over pickup (0x3fb9e0): read the engine's hit-list off-R and route each
// nearby ground drop and suckable placed part to recompia-server without mutating R locally.
int on_native_auto_pickup(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint64_t base = st().base;
    const uint64_t hits = c->x[1];
    const uint64_t own = base ? players::in_slot(base, 0) : 0;
    if (!base || !hits || !own || !guest::ok(own + L::kPlayerPickupStateOff, 1)) return 1;
    const uint8_t pstate = guest::rd<uint8_t>(own + L::kPlayerPickupStateOff);
    if (pstate != 0x26 && pstate != 0x28) return 1;

    // 1. Nearby ground drops (hits + 0xa8, count u16 at hits + 0x1a8)
    if (guest::ok(hits + L::kHitDropsCountOff, 2)) {
        const uint16_t n_drops = std::min<uint16_t>(guest::rd<uint16_t>(hits + L::kHitDropsCountOff), 32);
        if (n_drops > 0 && guest::ok(hits + L::kHitDropsOff, static_cast<size_t>(n_drops) * 8)) {
            for (uint16_t i = 0; i < n_drops; ++i) {
                const uint64_t entry = guest::rd<uint64_t>(hits + L::kHitDropsOff + static_cast<uint64_t>(i) * 8);
                if (!entry) continue;
                const int net = world::client::apply::net_of(entry);
                if (net >= 0) queue_pickup_drop(static_cast<uint16_t>(net));
            }
        }
    }

    // 2. Nearby placed parts (6-byte {s16 x, y, z} cells at *(hits + 8), count u32 at hits + 16)
    if (guest::ok(hits + L::kHitCellsPtrOff, 12)) {
        const uint64_t cells_ptr = guest::rd<uint64_t>(hits + L::kHitCellsPtrOff);
        const uint32_t n_cells = std::min<uint32_t>(guest::rd<uint32_t>(hits + L::kHitCellsCountOff), 64);
        if (cells_ptr && n_cells > 0 && guest::ok(cells_ptr, static_cast<size_t>(n_cells) * 6)) {
            for (uint32_t i = 0; i < n_cells; ++i) {
                const uint64_t cp = cells_ptr + static_cast<uint64_t>(i) * 6;
                const int16_t cx = guest::rd<int16_t>(cp + 0);
                const int16_t cy = guest::rd<int16_t>(cp + 2);
                const int16_t cz = guest::rd<int16_t>(cp + 4);
                const uint64_t prec = placing::part_at(base, cx, cy, cz, false);
                int16_t anchor[3] = {};
                if (prec && placing::part_anchor(c, base, prec, anchor)) {
                    queue_pickup_part(anchor, true);
                }
            }
        }
    }
    return 1;
}

// Native block break leaf (0x9c0810): cut local mutation and route exact cell to server.
int on_native_break_block(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    proto::Intent in;
    in.type = proto::IntentType::Break;
    in.regs[1] = static_cast<uint64_t>(static_cast<int16_t>(c->x[1] & 0xffffu));
    in.regs[2] = static_cast<uint64_t>(c->x[2] & 0xffu);
    in.regs[3] = static_cast<uint64_t>(static_cast<int16_t>(c->x[3] & 0xffffu));
    input::queue_intent(in);
    c->x[0] = 0;
    return 1;
}

// Native placed-part break leaf (0x9c1590): cut local mutation and route exact cell to server.
int on_native_break_part(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    proto::Intent in;
    in.type = proto::IntentType::BreakPart;
    in.regs[1] = static_cast<uint64_t>(static_cast<int16_t>(c->x[1] & 0xffffu));
    in.regs[2] = static_cast<uint64_t>(c->x[2] & 0xffu);
    in.regs[3] = static_cast<uint64_t>(static_cast<int16_t>(c->x[3] & 0xffffu));
    input::queue_intent(in);
    c->x[0] = 0;
    return 1;
}

// Native cell writer (0x137e20): outside OwnerScope (e.g. Water Gun, Leafage, Rototiller, block place),
// cut local cell/R write and forward exact cell + block id + upper state byte to server for authoritative apply.
int on_native_cell_write(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint16_t block = static_cast<uint16_t>(c->x[4] & 0xffffu);
    const uint8_t upper = static_cast<uint8_t>(c->x[5] & 0xffu);
    if (block != 0 || upper != 0) {
        proto::Intent in;
        in.type = proto::IntentType::Place;
        in.cell[0] = static_cast<int16_t>(c->x[1] & 0xffffu);
        in.cell[1] = static_cast<int16_t>(c->x[2] & 0xffu);
        in.cell[2] = static_cast<int16_t>(c->x[3] & 0xffffu);
        in.block = block;
        in.regs[5] = upper;
        const uint64_t base = st().base;
        const uint64_t root = base ? guest::deref(base + L::kSaveRoot) : 0;
        in.item = (root && guest::ok(root + L::kSelectedSlot, 2)) ? guest::rd<uint16_t>(root + L::kSelectedSlot) : 0xffffu;
        input::queue_intent(in);
        static uint32_t cell_logs = 0;
        if (++cell_logs <= 20 || cell_logs % 50 == 0)
            NXLOG_I(kTag, "write-wall: intercepted native cell_write (%d,%d,%d) block=0x%x upper=0x%x slot=%u",
                    in.cell[0], in.cell[1], in.cell[2], block, upper, in.item);
    }
    return 1;
}

// Native placed-part add (0x211de0): outside OwnerScope (item placement OR Leafage grass/flower growth),
// cut local write and forward part record to server.
int on_native_part_add(::Ctx* c, uint64_t, void*) {
    if (g_owner_depth > 0) return 0;
    const uint64_t rec = c->x[1];
    const uint64_t ok_ptr = c->x[2];
    if (ok_ptr && guest::ok(ok_ptr, 1)) guest::wr<uint8_t>(ok_ptr, 0);
    if (rec && guest::ok(rec, proto::kPartRec)) {
        proto::Intent in;
        in.type = proto::IntentType::AddPart;
        std::memcpy(in.part_rec, reinterpret_cast<const void*>(rec), proto::kPartRec);
        const uint64_t desc = c->x[3];
        if (desc && guest::ok(desc, proto::kPartDesc)) {
            in.has_desc = true;
            std::memcpy(in.part_desc, reinterpret_cast<const void*>(desc), proto::kPartDesc);
        }
        const uint64_t base = st().base;
        const uint64_t root = base ? guest::deref(base + L::kSaveRoot) : 0;
        in.item = (root && guest::ok(root + L::kSelectedSlot, 2)) ? guest::rd<uint16_t>(root + L::kSelectedSlot) : 0xffffu;
        input::queue_intent(in);
        uint16_t part_id = 0;
        std::memcpy(&part_id, in.part_rec, sizeof part_id);
        static uint32_t part_logs = 0;
        if (++part_logs <= 20 || part_logs % 50 == 0)
            NXLOG_I(kTag, "write-wall: intercepted native part_add part=%u slot=%u", part_id, in.item);
    }
    c->x[0] = 0;
    return 1;
}

// Native Bag (0x8d) drop intercept (0xe70334 selected-slot drop):
// Never mutate R locally; route the drop command to recompia-server when on native 0x8d Bag with a valid cursor slot.
int on_native_bag_drop(::Ctx* c, uint64_t, void*) {
    const uint64_t base = st().base;
    const uint32_t count = static_cast<uint32_t>(c->x[1] & 0xffffu);
    if (!base || count == 0) {
        c->x[0] = 0;
        return 1;
    }
    const screens::Top t = screens::top(base, 0);
    if (t.cls != L::kClassBag || !t.screen) {
        c->x[0] = 0;
        return 1;
    }
    const uint64_t sel = screens::selector(t.screen, 0);
    const int idx = sel ? screens::selected(sel) : -1;
    if (idx < 0 || idx >= static_cast<int>(proto::kBagSlots)) {
        c->x[0] = 0;
        return 1;
    }
    const uint8_t slot = static_cast<uint8_t>(idx);
    const uint8_t drop_cnt = static_cast<uint8_t>(count > 99u ? 99u : count);
    input::queue_drop(slot, drop_cnt);
    c->x[0] = 1;
    NXLOG_I(kTag, "write-wall: intercepted native Bag drop (slot %u, count %u) -> queued server Drop command", slot, drop_cnt);
    return 1;
}

// Native PC object close (0x7d440c): clear PC interact state (obj+0x4c/0x4e) and release the player's
// interact lock via 0x74fb80(0x10, 0, ...), omitting only the R+0x6cfddc flag writes and local tutorial event 0xbc5.
int on_native_pc_close(::Ctx* c, uint64_t, void*) {
    const uint64_t base = st().base;
    const uint64_t pc = c->x[0];
    const uint32_t skip_unlock = static_cast<uint32_t>(c->x[1] & 1u);
    if (!base || !pc || !guest::ok(pc + 0x50, 1)) return 1;
    uint32_t slot = 0;
    if ((guest::rd<uint16_t>(pc + 0x0a) >> 13) & 1u) {
        if ((guest::call(c, base + L::kPcCloseCheck2p, 0) & 1u) != 0) slot = 1;
    }
    guest::wr<uint8_t>(pc + 0x4c, 0);
    guest::wr<uint16_t>(pc + 0x4e, 0);
    if (!skip_unlock) {
        const uint64_t arg2 = guest::deref(base + L::kGotPcInteractLockArg);
        guest::call(c, base + L::kInteractLockSet, 0x10, 0, arg2, slot, 0);
    }
    NXLOG_I(kTag, "write-wall: PC close (0x7d440c) cleared PC state & released interact lock 0x10 (slot=%u skip=%u)",
            slot, skip_unlock);
    return 1;
}

// Native Shop buy intercept (0xe88868): never mutate R locally; route Buy intent to recompia-server.
int on_native_shop_buy(::Ctx* c, uint64_t, void*) {
    const uint32_t player = static_cast<uint32_t>(c->x[0] & 0xffu);
    const uint32_t entry = static_cast<uint32_t>(c->x[1] & 0xffffu);
    const uint32_t count = static_cast<uint32_t>(c->x[2] & 0xffffu);
    const uint32_t flag = static_cast<uint32_t>(c->x[3] & 0xffu);
    if (!entry || entry > 0x7ffu || !count || count > 999u) {
        c->x[0] = 0;
        return 1;
    }
    proto::Intent in;
    in.type = proto::IntentType::Buy;
    in.menu[0] = player;
    in.menu[1] = entry;
    in.menu[2] = count;
    in.menu[3] = flag;
    input::queue_intent(in);
    c->x[0] = 1;
    NXLOG_I(kTag, "write-wall: intercepted native Shop buy (entry %u x%u, flag %u) -> queued server Buy", entry, count, flag);
    return 1;
}

// Native Challenge claim intercept (0x645c90): never mutate R locally; route Claim intent to recompia-server.
int on_native_challenge_claim(::Ctx* c, uint64_t, void*) {
    const uint32_t id = static_cast<uint32_t>(c->x[1] & 0xffffu);
    if (!id || id > L::kChallengeMax) {
        c->x[0] = 0;
        return 1;
    }
    proto::Intent in;
    in.type = proto::IntentType::Claim;
    in.menu[0] = id;
    input::queue_intent(in);
    c->x[0] = 1;
    NXLOG_I(kTag, "write-wall: intercepted native Challenge claim (id %u) -> queued server Claim", id);
    return 1;
}

// Staged bag capture for native Chest/Container (0x8d) commits (0xe707c0 followed by 0xe709c0).
struct StagedBag {
    uint32_t kind = 0;
    std::vector<proto::BagSlot> slots;
    bool valid = false;
};
StagedBag& staged_bag() {
    static StagedBag sb;
    return sb;
}

bool read_commit_vec(uint64_t vec_ptr, size_t max_slots, std::vector<proto::BagSlot>* out) {
    out->clear();
    if (!vec_ptr || !guest::ok(vec_ptr, 16)) return false;
    const uint64_t data = guest::rd<uint64_t>(vec_ptr);
    const uint64_t len = guest::rd<uint64_t>(vec_ptr + 8);
    if (!data || len == 0 || len > max_slots || !guest::ok(data, len * items::kSlotSize)) return false;
    out->resize(static_cast<size_t>(len));
    for (size_t i = 0; i < len; ++i) {
        const uint64_t payload = guest::rd<uint64_t>(data + i * items::kSlotSize + items::kSlotPayload);
        (*out)[i].item = static_cast<uint32_t>(payload & 0x7fffffffu);
        (*out)[i].count = static_cast<uint8_t>(items::count_of(payload));
    }
    return true;
}

// Native Bag staged commit (0xe707c0): capture staged slots without writing R.
int on_native_bag_commit(::Ctx* c, uint64_t, void*) {
    StagedBag& sb = staged_bag();
    sb.kind = static_cast<uint32_t>(c->x[1] & 0xffu);
    sb.valid = read_commit_vec(c->x[2], proto::kBagSlots, &sb.slots) && sb.slots.size() == proto::kBagSlots;
    c->x[0] = 1;
    return 1;
}

// Native Chest/Container commit (0xe709c0): pair with staged bag and queue server Container intent without writing R.
int on_native_container_commit(::Ctx* c, uint64_t, void*) {
    const uint32_t kind = static_cast<uint32_t>(c->x[1] & 0xffu);
    const uint32_t type = static_cast<uint32_t>(c->x[3] & 0xffu);
    const uint32_t id = static_cast<uint32_t>(c->x[4] & 0xffffu);
    std::vector<proto::BagSlot> cslots;
    StagedBag& sb = staged_bag();
    if (sb.valid && read_commit_vec(c->x[2], proto::kMaxContainerSlots, &cslots)) {
        proto::Intent in;
        in.type = proto::IntentType::Container;
        in.menu[0] = kind;
        in.menu[1] = type;
        in.menu[2] = id;
        in.menu[3] = sb.kind;
        in.bag = sb.slots;
        in.slots = std::move(cslots);
        input::queue_intent(in);
        NXLOG_I(kTag, "write-wall: intercepted native Container commit (kind %u type %u id %u, %zu slots) -> queued server Container",
                kind, type, id, in.slots.size());
    }
    sb.valid = false;
    c->x[0] = 1;
    return 1;
}

// Native Craft execution intercept (0x74df80): never mutate R locally; route Craft intent to recompia-server.
int on_native_craft_execute(::Ctx* c, uint64_t, void*) {
    const uint32_t recipe_id = static_cast<uint32_t>(c->x[1] & 0xffffu);
    const uint32_t count = static_cast<uint32_t>(c->x[2] & 0xffffu);
    const uint32_t consume = static_cast<uint32_t>(c->x[3] & 1u);
    if (!recipe_id || !count || count > 999u) {
        c->x[0] = 0;
        return 1;
    }
    proto::Intent in;
    in.type = proto::IntentType::Craft;
    in.menu[0] = recipe_id;
    in.menu[1] = count;
    in.menu[2] = consume;
    in.menu[3] = 0;
    input::queue_intent(in);
    c->x[0] = 1;
    NXLOG_I(kTag, "write-wall: intercepted native Craft (recipe %u x%u) -> queued server Craft", recipe_id, count);
    return 1;
}

// Native coin setter intercept (0x645ebc): never mutate R+0x7416ac locally; route Stamp Rally (0x127) exchanges to recompia-server.
int on_native_money_set(::Ctx*, uint64_t, void*) {
    const uint64_t base = st().base;
    const uint16_t cls = base ? screens::top(base, 0).cls : 0;
    if (cls == L::kClassStampRally) {
        proto::Intent in;
        in.type = proto::IntentType::StampExchange;
        input::queue_intent(in);
        NXLOG_I(kTag, "write-wall: intercepted native Stamp Rally coin pay (0x645ebc) -> queued server StampExchange");
    } else {
        static uint32_t other_cuts = 0;
        if (++other_cuts <= 5 || other_cuts % 100 == 0)
            NXLOG_I(kTag, "write-wall: cut client coin write 0x645ebc (top cls=0x%x, count=%u)", cls, other_cuts);
    }
    return 1;
}

void tear_down_region() {
    State& s = st();
    if (s.region) {
        ww::set_write_fault_handler(s.region, nullptr, nullptr);
        ww::region_destroy(s.region);
        s.region = nullptr;
    }
    if (s.alias_view) {
        nxrt::mem::heap_private_view_unmap(s.alias_view);
        s.alias_view = nullptr;
        s.alias_base_off = 0;
        s.alias_size = 0;
    }
    s.root = 0;
    s.first_page = 0;
    s.armed_pages = 0;
    s.is_armed = false;
}

void arm_save_root(uint64_t root) {
    State& s = st();
    tear_down_region();
    s.root = root;
    const uint64_t align_rem = root & (kPage - 1);
    const uint64_t end = root + kSaveRootSize;
    const uint64_t end_rem = end & (kPage - 1);

    s.region = ww::region_create(root, kSaveRootSize);
    if (!s.region) {
        NXLOG_W(kTag, "write-wall: region_create(R=0x%llx, size=0x%llx) failed",
                static_cast<unsigned long long>(root), static_cast<unsigned long long>(kSaveRootSize));
        return;
    }
    ww::set_write_fault_handler(s.region, &on_write_fault, nullptr);

    // Map dual-mapped RW alias view on section-backed heaps (Windows/macOS) for zero-churn apply writes.
    if (nxrt::mem::heap_has_section() && root >= nxrt::mem::kHeapBase) {
        nxrt::mem::heap_materialize(root, kSaveRootSize);
        const uint64_t heap_off = root - nxrt::mem::kHeapBase;
        const uint64_t view_off = heap_off & ~(kAllocGran - 1);
        const uint64_t view_end = (heap_off + kSaveRootSize + kAllocGran - 1) & ~(kAllocGran - 1);
        const uint64_t view_sz = view_end - view_off;
        s.alias_view = nxrt::mem::heap_private_view(view_off, view_sz);
        if (s.alias_view) {
            s.alias_base_off = view_off;
            s.alias_size = view_sz;
        }
    }

    // Protect all fully-interior 4 KiB pages of R (skip partial head/tail boundary pages if R is not 4 KiB-aligned).
    const uint64_t reg_base = ww::region_base(s.region);
    const uint64_t first_interior = (root + kPage - 1) & ~(kPage - 1);
    const uint64_t last_interior_end = end & ~(kPage - 1);
    if (last_interior_end > first_interior) {
        s.first_page = (first_interior - reg_base) / kPage;
        s.armed_pages = (last_interior_end - first_interior) / kPage;
        s.is_armed = ww::arm(s.region, s.first_page, s.armed_pages);
    }

    NXLOG_I(kTag, "write-wall: ARMED [%s] on R=0x%llx (R&0xFFF=0x%llx, end&0xFFF=0x%llx, %llu interior pages, alias=%s)",
            mode_name(s.mode), static_cast<unsigned long long>(root), static_cast<unsigned long long>(align_rem),
            static_cast<unsigned long long>(end_rem), static_cast<unsigned long long>(s.armed_pages),
            s.alias_view ? "dual-map RW" : "owner_write fallback");
}

}  // namespace

void install(HookSet& hooks, uint64_t base, Mode mode) {
    State& s = st();
    tear_down_region();
    s.base = base;
    s.mode = mode;
    s.violations.store(0, std::memory_order_relaxed);
    s.logic_violations.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(s.log_mu);
        s.seen.clear();
#if NXRT_TESTTOOLS
        s.entries.clear();
#endif
    }
    s.pickup_drop_cd_ms.clear();
    s.pickup_part_cd_ms.clear();
    s.actor_hit_cd_ms.clear();
    s.cached_own_actor = 0;
    s.cached_own_mov_idx = 0xffffu;
    hooks.add_entry(base + L::kMoveIsLocalControlled, &on_move_is_local_controlled);
    hooks.add_entry(base + L::kMoveGraphEval, &on_move_graph_eval);
    hooks.add_entry(base + L::kAbilityActorHit, &on_ability_actor_hit);
    hooks.add_entry(base + L::kRoomInteriorWrite, &cut_outside_owner);
    hooks.add_entry(base + kDigSpotReward, &on_dig_spot_reward);
    hooks.add_entry(base + L::kPlayerSetPosHook, &on_set_position);
    hooks.add_entry(base + L::kPlayerGetPosHook, &on_get_position);
    hooks.add_entry(base + L::kPlayerSetHeadHook, &on_set_heading);
    hooks.add_entry(base + L::kPlayerGetHeadHook, &on_get_heading);
    hooks.add_entry(base + L::kAbilitySet, &on_native_ability_set);
    hooks.add_entry(base + L::kDropSpawnNotice, &cut_server_writer);
    hooks.add_entry(base + L::kSetSlot, &on_native_set_slot);
    hooks.add_entry(base + L::kBagHotbarSyncB, &on_native_hotbar_sync_b);
    hooks.add_entry(base + L::kTalkStart, &on_native_talk_start);
    hooks.add_entry(base + L::kDropPickup, &on_native_drop_pickup);
    hooks.add_entry(base + L::kPartPickUp, &on_native_part_pickup);
    hooks.add_entry(base + L::kAutoPickup, &on_native_auto_pickup);
    hooks.add_entry(base + L::kBreakLeaf, &on_native_break_block);
    hooks.add_entry(base + L::kBreakPartLeaf, &on_native_break_part);
    hooks.add_entry(base + L::kBreakDrop, &cut_outside_owner);
    hooks.add_entry(base + L::kCellWriter, &on_native_cell_write);
    hooks.add_entry(base + L::kPartAdd, &on_native_part_add);
    hooks.add_entry(base + L::kPartRemove, &cut_outside_owner);
    hooks.add_entry(base + L::kPlacedNotice, &cut_outside_owner);
    hooks.add_entry(base + L::kBagCommit, &on_native_bag_commit);
    hooks.add_entry(base + L::kContainerCommit, &on_native_container_commit);
    hooks.add_entry(base + L::kBagSortR, &cut_server_writer);
    hooks.add_entry(base + L::kBagDrop, &cut_server_writer);
    hooks.add_entry(base + L::kItemHistoryMark, &cut_outside_owner);
    hooks.add_entry(base + L::kItemAcquireNotice, &cut_outside_owner);
    hooks.add_entry(base + L::kBagDropSelected, &on_native_bag_drop);
    hooks.add_entry(base + L::kShopBuy, &on_native_shop_buy);
    hooks.add_entry(base + L::kChallengeClaim, &on_native_challenge_claim);
    hooks.add_entry(base + L::kPcObjCloseR, &on_native_pc_close);
    hooks.add_entry(base + L::kPcTopLevelR, &cut_server_writer);
    hooks.add_entry(base + L::kPcTopPopupA, &cut_server_writer);
    hooks.add_entry(base + L::kPcTopPopupB, &cut_server_writer);
    hooks.add_entry(base + L::kChallengeFavR, &cut_server_writer);
    hooks.add_entry(base + L::kShopSubPaneR, &cut_server_writer);
    hooks.add_entry(base + L::kPcItemsR1, &cut_server_writer);
    hooks.add_entry(base + L::kPcItemsR2, &cut_server_writer);
    hooks.add_entry(base + L::kDexUnreadA, &cut_server_writer);
    hooks.add_entry(base + L::kDexUnreadB, &cut_server_writer);
    hooks.add_entry(base + L::kDexUnreadC, &cut_server_writer);
    hooks.add_entry(base + L::kCraftExecute, &on_native_craft_execute);
    hooks.add_entry(base + L::kMoneySet, &on_native_money_set);
    hooks.add_entry(base + L::kStampCardWriteA, &cut_outside_owner);
    hooks.add_entry(base + L::kStampCardWriteB, &cut_outside_owner);
    hooks.add_entry(base + L::kStampCardWriteC, &cut_outside_owner);
    hooks.add_entry(base + kCamPostUpdate, &on_cam_post_update);
    hooks.add_entry(base + kMinimapJob, &cut_server_writer);
    hooks.add_entry(base + kMinimapWriter, &cut_server_writer);
    hooks.add_entry(base + kArrivalFlagsA, &cut_server_writer);
    hooks.add_entry(base + kArrivalFlagsB, &cut_server_writer);
    hooks.add_entry(base + kPartyRestore, &cut_server_writer);
    hooks.add_entry(base + kSaveLeafA, &cut_server_writer);
    hooks.add_entry(base + kSaveLeafB, &cut_server_writer);
    hooks.add_entry(base + kSaveLeafC, &cut_server_writer);
    hooks.add_entry(base + kSaveLeafD, &cut_server_writer);
    hooks.add_entry(base + kSaveLeafE, &cut_server_writer);
    hooks.add_entry(base + kEnvSaveLeaf, &cut_server_writer);
    hooks.add_entry(base + kStageSaveLeafA, &cut_server_writer);
    hooks.add_entry(base + kStageSaveLeafB, &cut_server_writer);
    hooks.add_entry(base + kPlayerSaveFlag, &cut_server_writer);
    hooks.add_entry(base + kPlayerSaveTool, &cut_server_writer);
    hooks.add_entry(base + kAbilityUseSave, &cut_server_writer);
    hooks.add_entry(base + L::kDailySpawnRefresh, &cut_server_writer);
    NXLOG_I(kTag, "write-wall: installed [%s] (0x980ca0 + off-R pos/head 0x2e3e1c..0x2e4420 + 0x2f85f0 + 0x83b40 + R-writer cuts)", mode_name(mode));
}

void remove() {
    State& s = st();
    const uint64_t v = s.violations.load(std::memory_order_relaxed);
    if (s.base)
        NXLOG_I(kTag, "write-wall: removed (%llu total violations)", static_cast<unsigned long long>(v));
    tear_down_region();
    s.base = 0;
    s.cached_own_actor = 0;
    s.cached_own_mov_idx = 0xffffu;
}

void game_frame(bool stage_up) {
    State& s = st();
    if (!s.base) return;
    const uint64_t root = guest::deref(s.base + L::kSaveRoot);
    if (!stage_up || !root) {
        if (s.region) {
            NXLOG_I(kTag, "write-wall: stage down, disarming R");
            tear_down_region();
        }
        return;
    }
    if (!s.region || s.root != root) {
        arm_save_root(root);
        return;
    }
    if (s.is_armed) {
        s.written_scratch.clear();
        ww::take_written(s.region, s.written_scratch);
        for (uint64_t pg : s.written_scratch) {
            if (pg >= s.first_page && pg < s.first_page + s.armed_pages)
                ww::arm(s.region, pg, 1);
        }
    }
}

OwnerScope::OwnerScope() { ++g_owner_depth; }
OwnerScope::~OwnerScope() { --g_owner_depth; }

bool write_save(uint64_t root, uint32_t off, const void* data, size_t len) {
    State& s = st();
    if (!root || root != s.root || !data || len == 0 || static_cast<uint64_t>(off) + len > kSaveRootSize) return false;
    if (s.alias_view) {
        const uint64_t heap_off = (s.root - nxrt::mem::kHeapBase) + off;
        const uint64_t delta = heap_off - s.alias_base_off;
        if (delta + len <= s.alias_size) {
            std::memcpy(static_cast<uint8_t*>(s.alias_view) + delta, data, len);
            return true;
        }
    }
    if (s.region && s.is_armed) {
        const uint64_t reg_base = ww::region_base(s.region);
        const uint64_t addr = s.root + off;
        const uint64_t p0 = (addr - reg_base) / kPage;
        const uint64_t p1 = (addr + len - 1 - reg_base) / kPage;
        const uint64_t count = p1 - p0 + 1;
        const uint64_t opened = ww::owner_write_begin(s.region, p0, count);
        std::memcpy(reinterpret_cast<void*>(addr), data, len);
        if (opened > 0) ww::owner_write_end(s.region, p0, opened);
        return true;
    }
    std::memcpy(reinterpret_cast<void*>(s.root + off), data, len);
    return true;
}

uint64_t violation_count() { return st().violations.load(std::memory_order_relaxed); }
uint64_t logic_violation_count() { return st().logic_violations.load(std::memory_order_relaxed); }
void record_logic_violation(const char* detail, uint64_t fn_rel) {
    State& s = st();
    const uint64_t n = s.logic_violations.fetch_add(1, std::memory_order_relaxed) + 1;
#if NXRT_TESTTOOLS
    {
        std::lock_guard<std::mutex> lk(s.log_mu);
        if (s.entries.size() < 64)
            s.entries.push_back({true, 0, fn_rel, 1, "logic", detail ? detail : ""});
    }
#endif
    NXLOG_E(kTag, "logic-wall VIOLATION #%llu: %s (main+0x%llx)",
            static_cast<unsigned long long>(n), detail ? detail : "", static_cast<unsigned long long>(fn_rel));
}
#if NXRT_TESTTOOLS
std::vector<ViolationEntry> recent_violations() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.log_mu);
    return s.entries;
}
#endif
bool armed() { return st().is_armed; }

}  // namespace nxrt::games::pkp::world::terminal::wall
