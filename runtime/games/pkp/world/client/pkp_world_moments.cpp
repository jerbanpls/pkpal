// SPDX-License-Identifier: GPL-3.0-or-later
// World client: plays server-forwarded presentation moments (pkp_world_moments.h).
#include "world/client/pkp_world_moments.h"

#include <deque>
#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::client::moments {
namespace {

using proto::kTag;
namespace L = layout;

struct State {
    uint64_t base = 0;
    std::mutex mu;
    std::deque<proto::Moment> queue;
    uint64_t played_dex = 0;
    uint64_t played_recipe = 0;
    uint64_t played_habitat = 0;
};

State& st() {
    static State s;
    return s;
}

void play_one(::Ctx* c, uint64_t base, const proto::Moment& m) {
    State& s = st();
    switch (m.type) {
        case proto::MomentType::DexRegistered: {
            const uint64_t actor = residents::actor_of(base, m.a);   // a = chara: the server's actor id (b) is not this process's
            if (!actor) {
                NXLOG_W(kTag, "moments: DexRegistered seq %u: resident %u (server actor 0x%x) is not on this stage here: scene not played", m.seq,
                        m.a, m.b);
                break;
            }
            const uint16_t id = guest::rd<uint16_t>(actor + L::kPlayerActorId);
            const uint64_t sp = guest::scratch(c, 0x40);
            guest::wr<uint16_t>(sp, id);
            guest::call(c, base + L::kDexScene, 0u, sp);
            ++s.played_dex;
            NXLOG_I(kTag, "moments: played DexRegistered seq %u for resident %u (actor 0x%x here, 0x%x on the server, server slot arg %u)", m.seq,
                    m.a, id, m.b, m.c);
            break;
        }
        case proto::MomentType::RecipeLearned: {
            // 0x2f5480(slot=0, recipe_id, w2, w3, w4, w5, w6=0)
            guest::call_n<7>(c, base + L::kRecipeNotice, {0u, m.a, m.b, m.c, m.d, m.e, 0u});
            ++s.played_recipe;
            NXLOG_I(kTag, "moments: played RecipeLearned seq %u (recipe %u, args %u/%u/%u/%u) on client slot 0",
                    m.seq, m.a, m.b, m.c, m.d, m.e);
            break;
        }
        case proto::MomentType::HabitatFound: {
            // 0x45f2a0(slot=0, habitat, placed, flag)
            guest::call(c, base + L::kHabitatScene, 0u, m.a, m.b, m.c);
            ++s.played_habitat;
            NXLOG_I(kTag, "moments: played HabitatFound seq %u (habitat %u, placed %u, flag %u) on client slot 0",
                    m.seq, m.a, m.b, m.c);
            break;
        }
    }
}

}  // namespace

void start(uint64_t base) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.base = base;
    s.queue.clear();
    s.played_dex = s.played_recipe = s.played_habitat = 0;
    NXLOG_I(kTag, "moments: client playback ready (kind %u)", static_cast<unsigned>(proto::Kind::Moment));
}

void stop() {
    State& s = st();
    uint64_t d = 0, r = 0, h = 0;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        d = s.played_dex;
        r = s.played_recipe;
        h = s.played_habitat;
        s.queue.clear();
        s.base = 0;
    }
    NXLOG_I(kTag, "moments: client off (%llu dex, %llu recipe, %llu habitat played)",
            static_cast<unsigned long long>(d), static_cast<unsigned long long>(r),
            static_cast<unsigned long long>(h));
}

void on_moment(const proto::Moment& m) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.base) return;
    NXLOG_I(kTag, "moments: received %s seq %u from server (a=%u b=%u c=%u)",
            proto::moment_type_name(m.type), m.seq, m.a, m.b, m.c);
    s.queue.push_back(m);
}

void game_frame(::Ctx* c, bool stage_up) {
    State& s = st();
    if (!s.base || !stage_up) return;
    std::deque<proto::Moment> work;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.queue.empty()) return;
        work.swap(s.queue);
    }
    for (const proto::Moment& m : work) play_one(c, s.base, m);
}

}  // namespace nxrt::games::pkp::world::client::moments
