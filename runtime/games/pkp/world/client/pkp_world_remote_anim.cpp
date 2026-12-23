// SPDX-License-Identifier: GPL-3.0-or-later
// World client: the server's animation state on this client's bodies (pkp_world_remote_anim.h).
#include "world/client/pkp_world_remote_anim.h"

#include <array>
#include <cstdio>
#include <map>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_anim.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::client::remote_anim {
namespace {

using proto::kTag;
namespace L = layout;

struct ResAnim {
    uint16_t want = 0;
    int tries = 0;
    double asked_s = 0;
    uint16_t motion = 0;
    double motion_s = 0;
};
struct BodyAnim {
    uint16_t form = 0, pack = 0, motion = 0, server_motion = 0;
    int form_tries = 0;
    double form_s = 0, motion_s = 0, form_since = 0;
    uint64_t plays = 0, refused = 0, overridden = 0;
    bool logged = false;
};

uint64_t g_base = 0;
std::map<uint16_t, ResAnim> g_res;   // chara -> the server action last tried
std::array<BodyAnim, players::kSlots> g_body{};
uint64_t g_act_started = 0, g_act_refused = 0, g_act_logged = 0;
uint64_t g_res_motion_plays = 0, g_res_motion_refused = 0;

}  // namespace

void start(uint64_t base) {
    g_base = base;
    g_res.clear();
    g_body.fill(BodyAnim{});
    g_act_started = g_act_refused = g_act_logged = 0;
    g_res_motion_plays = g_res_motion_refused = 0;
}

void area_load() {
    g_res.clear();
    g_body.fill(BodyAnim{});
}

void resident(::Ctx* c, uint16_t chara, uint64_t a, const proto::Anim& want, double t) {
    if (!g_base) return;
    ResAnim& r = g_res[chara];
    if (!want.motion) return;
    if (anim::motion_index(c, g_base, a) == want.motion) {
        r.motion = want.motion;
        return;
    }
    const bool fresh = want.motion != r.motion;
    if (!fresh && t - r.motion_s < kMotionReplaySeconds) return;
    r.motion = want.motion;
    r.motion_s = t;
    uint16_t chara_num = chara;
    if (guest::ok(a, 8)) {
        const uint64_t vt = guest::rd<uint64_t>(a);
        if (vt && guest::ok(vt + L::kActorCharaNumber, 8)) {
            if (const uint64_t fn = guest::rd<uint64_t>(vt + L::kActorCharaNumber))
                chara_num = static_cast<uint16_t>(guest::call(c, fn, a) & 0xffff);
        }
    }
    const uint16_t have_m = anim::motion_index(c, g_base, a);
    const bool ok = anim::play_motion(c, g_base, a, chara_num, want.motion);
    ++(ok ? g_res_motion_plays : g_res_motion_refused);
    if (g_res_motion_plays + g_res_motion_refused <= 20 || (g_res_motion_plays + g_res_motion_refused) % 500 == 0)
        NXLOG_I(kTag, "remote anim: resident %u (chara_num %u) action %u motion %u -> %u: %s (now %u)",
                chara, chara_num, anim::action(a), have_m, want.motion, ok ? "played" : "refused", anim::motion_index(c, g_base, a));
}

void player(::Ctx* c, unsigned slot, uint16_t member, uint64_t ch, const proto::Anim& want, double t) {
    if (!g_base || slot >= players::kSlots) return;
    BodyAnim& b = g_body[slot];
    b.server_motion = want.motion;
    if (!b.logged) {
        b.logged = true;
        NXLOG_I(kTag, "remote anim: player member %u body 0x%llx (PM slot %u): movement index %u, motion now %u, form %u (wanted %u); server form "
                      "%u motion %u action %u",
                member, static_cast<unsigned long long>(ch), slot, anim::movement_index(c, g_base, ch), anim::motion_index(c, g_base, ch),
                guest::rd<uint16_t>(ch + L::kPlayerForm), guest::rd<uint16_t>(ch + L::kPlayerWantedForm), want.form, want.motion, want.action);
    }
    const uint16_t form_now = guest::rd<uint16_t>(ch + L::kPlayerForm);
    if (want.form && want.form != b.form) {   // a new form from the server: the old pack goes back, the tries start over
        NXLOG_I(kTag, "remote anim: player member %u form %u -> %u (its own client's; here %u)", member, b.form, want.form, form_now);
        anim::release_pack(c, g_base, b.pack);
        b.form = want.form;
        b.pack = 0;
        b.form_tries = 0;
        b.form_s = 0;
        b.form_since = t;
    }
    if (want.form && form_now != want.form) {
        if (b.form_tries < kFormTries && t - b.form_s >= kFormRetrySeconds) {
            b.form_s = t;
            ++b.form_tries;
            const anim::FormStep st = anim::set_form(c, g_base, ch, want.form, &b.pack);
            NXLOG_I(kTag, "remote anim: player member %u form %u -> %u (try %d/%d): %s; form now %u, wanted %u, pack %u", member, form_now, want.form,
                    b.form_tries, kFormTries, anim::form_step_name(st), guest::rd<uint16_t>(ch + L::kPlayerForm),
                    guest::rd<uint16_t>(ch + L::kPlayerWantedForm), b.pack);
            if (b.form_tries == kFormTries)
                NXLOG_W(kTag, "remote anim: player member %u did not take form %u in %d tries (%.1f s): left in form %u", member, want.form, kFormTries,
                        t - b.form_since, guest::rd<uint16_t>(ch + L::kPlayerForm));
        }
    } else if (want.form && b.form_tries) {
        NXLOG_I(kTag, "remote anim: player member %u is in form %u after %d tries / %.1f s", member, want.form, b.form_tries, t - b.form_since);
        b.form_tries = 0;
    }
    if (!want.motion) return;
    const uint16_t form = want.form ? want.form : form_now;
    if (anim::motion_index(c, g_base, ch) == want.motion) {
        b.motion = want.motion;
        return;
    }
    const bool fresh = want.motion != b.motion;
    if (!fresh) {
        ++b.overridden;   // played, and the game has another one on now
        if (t - b.motion_s < kMotionReplaySeconds) return;
    }
    b.motion = want.motion;
    b.motion_s = t;
    const bool ok = anim::play_motion(c, g_base, ch, form, want.motion);
    ++(ok ? b.plays : b.refused);
    if (!ok && (b.refused == 1 || b.refused % 500 == 0))
        NXLOG_W(kTag, "remote anim: player member %u: motion %u of form %u refused (%llu; the body's form %u, movement index %u)", member, want.motion,
                form, static_cast<unsigned long long>(b.refused), guest::rd<uint16_t>(ch + L::kPlayerForm), anim::movement_index(c, g_base, ch));
}

void removed(::Ctx* c, unsigned slot) {
    if (slot >= players::kSlots) return;
    anim::release_pack(c, g_base, g_body[slot].pack);
    g_body[slot] = BodyAnim{};
}

std::string line(::Ctx* c, unsigned slot, uint64_t ch) {
    if (slot >= players::kSlots || !ch) return "no body";
    const BodyAnim& b = g_body[slot];
    char t[224];
    std::snprintf(t, sizeof t, "form %u (wanted %u, server %u), motion %u (server %u), action %u; motion plays %llu, refused %llu, overridden %llu",
                  guest::rd<uint16_t>(ch + L::kPlayerForm), guest::rd<uint16_t>(ch + L::kPlayerWantedForm), b.form, anim::motion_index(c, g_base, ch),
                  b.server_motion, anim::action(ch), static_cast<unsigned long long>(b.plays), static_cast<unsigned long long>(b.refused),
                  static_cast<unsigned long long>(b.overridden));
    return t;
}

std::string totals() {
    char t[160];
    std::snprintf(t, sizeof t, "resident actions started %llu, refused %llu; resident motions played %llu, refused %llu",
                  static_cast<unsigned long long>(g_act_started), static_cast<unsigned long long>(g_act_refused),
                  static_cast<unsigned long long>(g_res_motion_plays), static_cast<unsigned long long>(g_res_motion_refused));
    return t;
}

}  // namespace nxrt::games::pkp::world::client::remote_anim
