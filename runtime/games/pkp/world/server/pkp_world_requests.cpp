// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the requests and quests watched and listed (pkp_world_requests.h).
#include "world/server/pkp_world_requests.h"

#include <array>
#include <cstdio>
#include <mutex>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_hook_set.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::server::requests {
namespace {

using proto::kTag;
namespace L = layout;

struct General {
    uint8_t state = 0, progress = 0, type = 0, target = 0, reward_count = 0, active = 0;
    uint16_t id = 0, reward = 0;
    bool operator==(const General&) const = default;
};

uint64_t g_base = 0;
std::mutex g_mu;   // the last look, read by lines() on the main thread
bool g_have = false;
std::vector<General> g_general;
std::vector<uint32_t> g_unique;   // the 4-byte records
std::vector<uint16_t> g_quests;   // quest words of ids 1..1000
uint64_t g_frames = 0, g_changes = 0;
std::vector<std::string> g_lines;

uint64_t root() { return g_base ? guest::deref(g_base + L::kSaveRoot) : 0; }

General general(uint64_t r, uint32_t chara) {
    const uint64_t e = r + L::kGeneralRequests + chara * L::kGeneralRequestSize;
    General g;
    g.state = guest::rd<uint8_t>(e + L::kGeneralState);
    g.progress = guest::rd<uint8_t>(e + L::kGeneralProgress);
    g.type = guest::rd<uint8_t>(e + L::kGeneralType);
    g.id = guest::rd<uint16_t>(e + L::kGeneralId);
    g.target = guest::rd<uint8_t>(e + L::kGeneralTarget);
    g.reward = guest::rd<uint16_t>(e + L::kGeneralReward);
    g.reward_count = guest::rd<uint8_t>(e + L::kGeneralRewardCount);
    g.active = guest::rd<uint8_t>(e + L::kGeneralActive);
    return g;
}

std::string general_text(const General& g) {
    char t[160];
    std::snprintf(t, sizeof t, "state %u, active %u, type 0x%x, request %u, progress %u/%u, reward item 0x%x x%u", g.state, g.active, g.type, g.id,
                  g.progress, g.target, g.reward, g.reward_count);
    return t;
}

// The resident a unique request's slot is bound to: chara, or kCharaCount when none (no actor id, or no such resident here).
uint32_t unique_chara(uint32_t id, uint16_t* actor_id) {
    *actor_id = 0;
    const uint64_t mu = guest::deref(g_base + L::kUniqueManager);
    if (!mu || !guest::ok(mu + id * L::kUniqueSlotSize, 2)) return L::kCharaCount;
    *actor_id = guest::rd<uint16_t>(mu + id * L::kUniqueSlotSize);
    if (!*actor_id) return L::kCharaCount;
    const uint64_t a = residents::actor_by_id(g_base, *actor_id);
    return a ? residents::chara_of(g_base, a) : L::kCharaCount;
}

bool read_all(uint64_t r, std::vector<General>* gen, std::vector<uint32_t>* uq, std::vector<uint16_t>* qs) {
    if (!r || !guest::ok(r + L::kGeneralRequests, L::kGeneralRequestCount * L::kGeneralRequestSize) ||
        !guest::ok(r + L::kSaveUniqueRequests, (L::kUniqueRequestCount + 1) * 4) || !guest::ok(r + L::kQuestWords, L::kQuestWordsEnd - L::kQuestWords))
        return false;
    gen->resize(L::kGeneralRequestCount);
    for (uint32_t i = 0; i < L::kGeneralRequestCount; ++i) (*gen)[i] = general(r, i);
    uq->resize(L::kUniqueRequestCount + 1);
    for (uint32_t i = 1; i <= L::kUniqueRequestCount; ++i) (*uq)[i] = guest::rd<uint32_t>(r + L::kSaveUniqueRequests + i * 4);
    qs->resize(L::kQuestWordCount + 1);
    for (uint32_t i = 1; i <= L::kQuestWordCount; ++i) (*qs)[i] = guest::rd<uint16_t>(r + L::quest_word(i));
    return true;
}

std::vector<std::string> build_lines();

// The met checker (game thread): the request tick's own call is skipped and its manager kept; our call from check_in_scope runs.
uint64_t g_checker_mgr = 0;
bool g_checking = false;
uint64_t g_checker_skipped = 0, g_checker_runs = 0;

int on_checker(::Ctx* c, uint64_t, void*) {
    if (!g_base || g_checking) return 0;
    if (g_checker_mgr != c->x[0]) {
        NXLOG_I(kTag, "requests: the general request checker's manager is 0x%llx (was 0x%llx); its per-frame call is skipped here, it runs in "
                      "each acting player's scope",
                static_cast<unsigned long long>(c->x[0]), static_cast<unsigned long long>(g_checker_mgr));
        g_checker_mgr = c->x[0];
    }
    if (++g_checker_skipped == 1 || g_checker_skipped % 36000 == 0)
        NXLOG_I(kTag, "requests: per-frame met checker skipped outside any scope (%llu times, %llu runs in a scope)",
                static_cast<unsigned long long>(g_checker_skipped), static_cast<unsigned long long>(g_checker_runs));
    return 1;
}

std::array<uint8_t, L::kGeneralRequestCount> states(uint64_t r) {
    std::array<uint8_t, L::kGeneralRequestCount> s{};
    if (r && guest::ok(r + L::kGeneralRequests, L::kGeneralRequestCount * L::kGeneralRequestSize))
        for (uint32_t i = 0; i < L::kGeneralRequestCount; ++i) s[i] = guest::rd<uint8_t>(r + L::kGeneralRequests + i * L::kGeneralRequestSize + L::kGeneralState);
    return s;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    g_checker_mgr = 0;
    g_checking = false;
    g_checker_skipped = g_checker_runs = 0;
    hooks.add_entry(base + L::kGeneralChecker, &on_checker);
    NXLOG_I(kTag, "requests: up (general entries, unique records and quest words compared every %d frames; console `requests`; the met "
                  "checker runs in the acting scopes only)", kWatchFrames);
}

void check_in_scope(::Ctx* c, const char* who) {
    if (!g_base || !g_checker_mgr || g_checking) return;
    const uint64_t r = root();
    const auto before = states(r);
    g_checking = true;
    guest::call(c, g_base + L::kGeneralChecker, g_checker_mgr, 0, 0, 0, 0, guest::scratch(c, 0x400));
    g_checking = false;
    if (++g_checker_runs == 1)
        NXLOG_I(kTag, "requests: the met checker ran in %s's scope (first run in a scope; %llu per-frame calls skipped so far)", who,
                static_cast<unsigned long long>(g_checker_skipped));
    const auto after = states(r);
    for (uint32_t i = 0; i < L::kGeneralRequestCount; ++i)
        if (before[i] != after[i])
            NXLOG_I(kTag, "requests: general request of chara %u: state %u -> %u by the met check in %s's scope (that player's bag)", i, before[i],
                    after[i], who);
}

void stop() {
    std::lock_guard<std::mutex> lk(g_mu);
    NXLOG_I(kTag, "requests: stop: %llu changes seen; the met checker ran %llu times in acting scopes, %llu per-frame calls skipped",
            static_cast<unsigned long long>(g_changes), static_cast<unsigned long long>(g_checker_runs),
            static_cast<unsigned long long>(g_checker_skipped));
    g_have = false;
    g_base = 0;
    g_checker_mgr = 0;
}

void game_frame(bool stage_up) {
    if (!g_base || !stage_up || ++g_frames % kWatchFrames) return;
    std::vector<General> gen;
    std::vector<uint32_t> uq;
    std::vector<uint16_t> qs;
    if (!read_all(root(), &gen, &uq, &qs)) return;
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_have) {
        size_t act = 0, open = 0, quests = 0;
        for (const General& g : gen) act += g.active && g.state;
        for (size_t i = 1; i < uq.size(); ++i) open += (uq[i] & 0xff) >= 2 && (uq[i] & 0xff) <= 4;
        for (size_t i = 1; i < qs.size(); ++i) quests += (qs[i] & 0xff) && (qs[i] & 0xff) != 3;
        NXLOG_I(kTag, "requests: first look: %zu general requests active, %zu unique requests offered or open (2..4), %zu quests begun and not "
                      "done", act, open, quests);
    } else {
        for (uint32_t i = 0; i < gen.size(); ++i) {
            if (gen[i] == g_general[i]) continue;
            ++g_changes;
            NXLOG_I(kTag, "requests: general request of chara %u changed: %s -> %s (resident %s)", i, general_text(g_general[i]).c_str(),
                    general_text(gen[i]).c_str(), residents::actor_of(g_base, i) ? "here" : "not here");
        }
        for (uint32_t i = 1; i < uq.size(); ++i) {
            if (uq[i] == g_unique[i]) continue;
            ++g_changes;
            uint16_t aid = 0;
            const uint32_t ch = unique_chara(i, &aid);
            NXLOG_I(kTag, "requests: unique request %u changed: state %u -> %u, progress %u -> %u (record %08x -> %08x; bound actor 0x%x, chara %s)", i,
                    g_unique[i] & 0xff, uq[i] & 0xff, (g_unique[i] >> 16) & 0xff, (uq[i] >> 16) & 0xff, g_unique[i], uq[i], aid,
                    ch < L::kCharaCount ? std::to_string(ch).c_str() : "none");
        }
        for (uint32_t i = 1; i < qs.size(); ++i) {
            if (qs[i] == g_quests[i]) continue;
            ++g_changes;
            NXLOG_I(kTag, "requests: quest %u changed: state %u -> %u, flag %u -> %u (word 0x%04x -> 0x%04x)", i, g_quests[i] & 0xff, qs[i] & 0xff,
                    (g_quests[i] >> 8) & 1, (qs[i] >> 8) & 1, g_quests[i], qs[i]);
        }
    }
    g_general = std::move(gen);
    g_unique = std::move(uq);
    g_quests = std::move(qs);
    g_have = true;
    g_lines = build_lines();
}

namespace {

// Built on the game thread after each look (the resident lookups read the game's actor tables).
std::vector<std::string> build_lines() {
    std::vector<std::string> v;
    for (uint32_t i = 0; i < g_general.size(); ++i) {
        const General& g = g_general[i];
        if (!g.state && !g.active) continue;
        v.push_back("general chara " + std::to_string(i) + ": " + general_text(g) + (residents::actor_of(g_base, i) ? " (here)" : " (not here)"));
    }
    for (uint32_t i = 1; i < g_unique.size(); ++i) {
        const uint8_t st = g_unique[i] & 0xff;
        if (st < 2 || st > 4) continue;
        uint16_t aid = 0;
        const uint32_t ch = unique_chara(i, &aid);
        char t[160];
        std::snprintf(t, sizeof t, "unique %u: state %u, progress %u, flags 0x%02x; bound actor 0x%x, chara %s", i, st, (g_unique[i] >> 16) & 0xff,
                      g_unique[i] >> 24, aid, ch < L::kCharaCount ? std::to_string(ch).c_str() : "none");
        v.push_back(t);
    }
    std::string q;
    for (uint32_t i = 1; i < g_quests.size(); ++i) {
        const uint8_t st = g_quests[i] & 0xff;
        if (!st || st == 3) continue;
        q += (q.empty() ? "" : ", ") + std::to_string(i) + ":" + std::to_string(st) + ((g_quests[i] >> 8) & 1 ? "f" : "");
    }
    v.push_back("quests begun, not done (id:state, f = flag): " + (q.empty() ? std::string("none") : q));
    if (v.size() == 1) v.insert(v.begin(), "no general or unique request open");
    return v;
}

}  // namespace

std::vector<std::string> lines() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_have) return {"requests: not read yet (no world)"};
    return g_lines;
}

}  // namespace nxrt::games::pkp::world::server::requests
