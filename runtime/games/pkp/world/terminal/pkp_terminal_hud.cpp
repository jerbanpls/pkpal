// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client native HUD sync (pkp_terminal_hud.h).
#include "world/terminal/pkp_terminal_hud.h"

#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::terminal::hud {
namespace {

namespace L = layout;
using proto::kTag;

struct State {
    std::mutex mu;
    proto::Prompt prompt;
    bool have_ability = false;
    uint8_t pending_ability = 0;
};

State& st() {
    static State s;
    return s;
}

}  // namespace

void clear() {
    std::lock_guard<std::mutex> lk(st().mu);
    st().prompt = {};
    st().have_ability = false;
    st().pending_ability = 0;
}

void on_prompt(const proto::Prompt& p) {
    std::lock_guard<std::mutex> lk(st().mu);
    st().prompt = p;
}

void on_cue(const proto::Cue& c) {
    std::lock_guard<std::mutex> lk(st().mu);
    if (c.kind == proto::CueKind::AbilitySync) {
        st().pending_ability = static_cast<uint8_t>(c.id);
        st().have_ability = true;
    }
    if (!c.text.empty()) NXLOG_I(kTag, "terminal cue: %s", c.text.c_str());
}

void game_frame(::Ctx* c, uint64_t base, bool stage_up) {
    if (!c || !base || !stage_up) return;
    bool apply_ab = false;
    uint8_t ab = 0;
    {
        State& s = st();
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.have_ability) {
            apply_ab = true;
            ab = s.pending_ability;
            s.have_ability = false;
        }
    }

    // Apply authoritative server ability to off-R actor field and refresh native HUD/SFX via 0x2d7440 (zero R writes).
    if (apply_ab) {
        const uint64_t own = players::in_slot(base, 0);
        if (own && guest::ok(own + L::kPlayerAbility, 1)) {
            guest::wr<uint8_t>(own + L::kPlayerAbility, ab);
            guest::call(c, base + L::kAbilityPresent, own);
            NXLOG_I(kTag, "terminal hud: applied server ability %u via 0x2d7440", ab);
        }
    }
}

#if NXRT_TESTTOOLS
proto::Prompt current_prompt() {
    std::lock_guard<std::mutex> lk(st().mu);
    return st().prompt;
}
#endif

}  // namespace nxrt::games::pkp::world::terminal::hud
