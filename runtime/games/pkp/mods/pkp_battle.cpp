// SPDX-License-Identifier: GPL-3.0-or-later
// Resident Battle (Key::ResidentBattle, a button in the game's Settings): the two residents nearest to the player have a friendly match.
//
// The game has no fight between residents. The match is made of single gestures, each one played by the game's own behavior 13: turn to
// a place, play one gesture, go back to daily life (enter 0x37ab38, tick 0x37b178, end 0x37b048). It is started as the game does it
// (0x36c624): kStartBehavior (ai, &u8 behavior, &GestureAsk, 0, 0), which copies the request and says 0 when the resident is busy.
//   kAiTicked  main+0x34d028, mid: in a resident's own update 0x34cb80, right after its behavior ran; x19 = the ai, s8 = the frame's seconds
// A turn begins once both are done with the one before. Each resident only writes its own Fighter, so two threads would do no harm.
// The mod writes nothing in the game's memory itself, and behavior 13 has no friendship or mood step. The running behavior's number is
// part of a resident's record, as with any other behavior. A resident that is busy is not interrupted (kMayReact, the game's own
// question before a resident answers an emote).
// Link Play: off, host and visitor.
#include "mods/pkp_battle.h"

#include <atomic>
#include <utility>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"

namespace nxrt::games::pkp::battle {
namespace {
using guest::ok;
using guest::rd;

constexpr uint64_t kAiTicked = M(0x34d028), kStartBehavior = M(0x2cd7ac), kMayReact = M(0x35d94c);
constexpr uint64_t kGestureAskVtable = M(0x33c8330);   // its first function says 13 (0x37abb8 asks)
constexpr uint64_t kNoActor = M(0x3653fa8);            // the u16 id that means no one
constexpr uint64_t kAiActor = 0x08, kActorAi = 0x3cc0, kActorChara = 0x2a4c;
constexpr uint64_t kStateBehavior = 0x08, kStateStatus = 0x0a;   // of the AIState record; status 1: awake and free
constexpr uint8_t kPlayGesture = 13, kAnswerEmote = 0x14;

// What behavior 13 reads (0x37abc8 to 0x37ac68).
struct GestureAsk {
    uint64_t vtable;
    uint64_t part_08;
    uint16_t gesture;
    uint8_t part_12[14];
    uint32_t turn_first;
    uint8_t part_24[12];
    float face[4];          // the place to turn to
    float delay, limit;     // seconds; limit below 0: until the gesture ends
    uint8_t part_48[6];
    uint16_t to_actor;
    uint8_t part_50[4];
    uint8_t part_54;        // 1, as 0x36c624 passes it
    uint8_t part_55[11];
};
static_assert(offsetof(GestureAsk, face) == 0x30 && offsetof(GestureAsk, to_actor) == 0x4e && sizeof(GestureAsk) == 0x60);

enum Gesture : uint16_t { kPose = 0xd4, kStrike = 0x19e, kStruck = 0x7b, kCelebrate = 0xb5, kApplaud = 0xb7 };
constexpr int kTurns = 5;              // pose, three strikes (the winner has the first and the last), the end
constexpr float kStruckDelay = 0.6f;   // the other one is hit a moment after the strike began
constexpr float kReach = 1000.0f;      // from the player: 10 blocks
constexpr float kMaxSeconds = 60.0f;   // a match that hangs ends here

struct Fighter {
    uint64_t ai;
    uint32_t chara;
    float seconds;
    int begun;
    std::atomic<int> done;
    float at[4];
};

uint64_t g_base;
Fighter g_fighters[2];   // the winner first
std::atomic<bool> g_on;

bool online(::Ctx* c) { return guest::call(c, g_base + layout::kIsOnline, 0) & 1; }

uint64_t ai_state(uint32_t chara) {
    const uint64_t root = guest::deref(guest::deref(g_base + layout::kCharaStatusRoot));
    const uint64_t state = root + layout::kAiState + chara * layout::kAiStateSize;
    return root && chara < layout::kCharaCount && ok(state, layout::kAiStateSize) ? state : 0;
}

bool is_free(::Ctx* c, uint64_t ai, uint64_t state) {
    return rd<uint8_t>(state + kStateStatus) == 1 && guest::call(c, g_base + kMayReact, ai, kAnswerEmote) & 1;
}

bool play(::Ctx* c, uint64_t ai, Gesture gesture, const float* face, float delay) {
    const uint64_t sp = guest::scratch(c, 0x100), behavior = sp + 0x10, ask = sp + 0x20;
    GestureAsk a{};
    a.vtable = g_base + kGestureAskVtable;
    a.gesture = gesture;
    a.turn_first = 1;
    std::memcpy(a.face, face, sizeof a.face);
    a.delay = delay;
    a.limit = -1.0f;
    a.to_actor = rd<uint16_t>(g_base + kNoActor);
    a.part_54 = 1;
    guest::wr(behavior, kPlayGesture);
    guest::wr(ask, a);
    return guest::call(c, g_base + kStartBehavior, ai, behavior, ask, 0, 0, sp) & 0xffffffff;
}

void end(const char* how) {
    if (g_on.exchange(false))
        NXLOG_I("battle", "%s: %u against %u, turns done %d and %d of %d", how, g_fighters[0].chara, g_fighters[1].chara,
                g_fighters[0].done.load(), g_fighters[1].done.load(), kTurns);
}

int hook_ai_ticked(::Ctx* c, uint64_t, void*) {
    if (!g_on.load(std::memory_order_acquire)) return 0;
    const uint64_t ai = c->x[19];
    const int who = ai == g_fighters[0].ai ? 0 : 1;
    Fighter &me = g_fighters[who], &other = g_fighters[1 - who];
    if (ai != me.ai) return 0;
    const uint64_t actor = rd<uint64_t>(ai + kAiActor), state = ai_state(me.chara);
    me.seconds += c->v[8].f[0];
    if (!state || rd<uint32_t>(actor + kActorChara) != me.chara || me.seconds > kMaxSeconds) return end("stopped"), 0;
    if (rd<uint8_t>(state + kStateBehavior) == kPlayGesture) return 0;
    me.done = me.begun;
    if (other.done < me.begun) return 0;
    if (me.begun == kTurns) return end("over, the first won"), 0;
    if (!settings::live_bool(settings::Key::ResidentBattle) || online(c)) return end("stopped"), 0;
    if (!is_free(c, ai, state)) return 0;
    guest::read(actor + layout::kPosition, me.at, 12);   // it may have walked since the last turn
    const int turn = me.begun;
    const bool strikes = who == (turn & 1 ? 0 : 1);
    const Gesture gesture = turn == 0 ? kPose : turn == kTurns - 1 ? (who == 0 ? kCelebrate : kApplaud) : strikes ? kStrike : kStruck;
    if (play(c, ai, gesture, other.at, gesture == kStruck ? kStruckDelay : 0.0f)) me.begun = turn + 1;
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    if (!in.hooks.add_mid(g_base + kAiTicked, &hook_ai_ticked)) {
        NXLOG_W("battle", "the hook was refused: off");
        g_base = 0;
    }
}
}  // namespace

bool start(::Ctx* c) {
    if (!g_base || !settings::live_bool(settings::Key::ResidentBattle) || online(c)) return false;
    const uint64_t pm = guest::deref(g_base + layout::kPlayerManager), player = pm ? guest::deref(pm + layout::kManagerPlayer) : 0;
    float here[3];
    if (!player || !guest::read(player + layout::kPosition, here) || !ok(pm + layout::kManagerKind2, layout::kManagerKind2Count * 8)) return false;
    end("stopped");
    struct { uint64_t ai, actor; float far; } near[2] = {{0, 0, kReach * kReach}, {0, 0, kReach * kReach}};
    for (uint32_t slot = 0; slot < layout::kManagerKind2Count; ++slot) {
        const uint64_t actor = rd<uint64_t>(pm + layout::kManagerKind2 + slot * 8);
        if (!actor || rd<uint8_t>(actor + layout::kActorRemovedStateOff) == 8) continue;   // 8: it is leaving
        const uint64_t ai = rd<uint64_t>(actor + kActorAi), state = ai_state(rd<uint32_t>(actor + kActorChara));
        if (!ai || !state || rd<uint64_t>(ai + kAiActor) != actor) continue;
        float far = 0;
        for (int i = 0; i < 3; ++i) {
            const float d = rd<float>(actor + layout::kPosition + i * 4) - here[i];
            far += d * d;
        }
        if (!(far < near[1].far) || !is_free(c, ai, state)) continue;
        near[1] = {ai, actor, far};
        if (far < near[0].far) std::swap(near[0], near[1]);
    }
    if (!near[1].ai) {
        NXLOG_I("battle", "not two free residents within 10 blocks");
        return false;
    }
    const int winner = static_cast<int>(services::timetravel::real_now() & 1);   // an odd or an even second
    for (int i = 0; i < 2; ++i) {
        const auto& from = near[i ^ winner];
        Fighter& f = g_fighters[i];
        f.ai = from.ai;
        f.chara = rd<uint32_t>(from.actor + kActorChara);
        f.seconds = 0;
        f.begun = 0;
        f.done = 0;
        std::memcpy(f.at, reinterpret_cast<const void*>(from.actor + layout::kPosition), 12);
        f.at[3] = 1.0f;
    }
    NXLOG_I("battle", "begins: %u against %u", g_fighters[0].chara, g_fighters[1].chara);
    g_on.store(true, std::memory_order_release);
    return true;
}

const Feature kBattleFeature = {.name = "battle", .install = &install};
}  // namespace nxrt::games::pkp::battle
