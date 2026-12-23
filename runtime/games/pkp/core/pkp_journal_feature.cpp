// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the journal feature (pkp_journal_feature.h): installs the journal's crash section and every watcher's sites
// (pkp_journal_watch.h), checks each site once main is loaded and runs the watchers' polls once a frame. Part of running the game
// (a port() row): always on, the log level ([log] level) is the player's switch.
#include "core/pkp_journal_feature.h"

#include <atomic>
#include <vector>

#include "core/pkp_journal.h"
#include "core/pkp_journal_watch.h"
#include "nxrt/log.h"
#include "nxrt/qpc.h"

namespace nxrt::games::pkp {

namespace {

using journal::Watcher;
using journal::WatchSite;

constexpr const Watcher* kWatchers[] = {
    &journal::kEventsWatcher, &journal::kTalkWatcher,  &journal::kRolesWatcher,    &journal::kQuestsWatcher,
    &journal::kItemsWatcher,  &journal::kTravelWatcher, &journal::kServicesWatcher, &journal::kInteractWatcher,
    &journal::kPlayerWatcher, &journal::kRoomsWatcher,
};

struct Armed {
    const WatchSite* site;
    std::atomic<bool> on{false};
    std::atomic<uint64_t> calls{0}, ticks{0};   // since the last cost line (cost_line)
};

struct State {
    uint64_t base = 0;
    std::vector<Armed*> sites;       // one per registered site (the hook's user), never moved while hooked
    std::atomic<bool> checked{false};
    std::atomic<bool> in_game{false};   // play mode's, from its frame (main thread) for the game-frame polls
    double cost_since = 0;              // game thread (game_frame)
};
State& st() {
    static State s;
    return s;
}

int hook(::Ctx* c, uint64_t, void* user) {
    Armed* a = static_cast<Armed*>(user);
    if (!a->on.load(std::memory_order_acquire)) return 0;
    const uint64_t t0 = qpc::ticks();
    a->site->fn(c);
    a->ticks.fetch_add(qpc::ticks() - t0, std::memory_order_relaxed);
    a->calls.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

// What the watchers' hooks cost, at most every 10 s and only past 2 ms in that time: some sites run once per row of a list build (the
// shop's ~2000 rows on each PC menu tile move), where a slow read in a hook became a visible freeze (PC menu lag, 0.17..0.22.4).
void cost_line() {
    constexpr double kEvery = 10.0, kWorthMs = 2.0;
    State& s = st();
    const double now = qpc::seconds();
    if (s.cost_since == 0) s.cost_since = now;
    if (now - s.cost_since < kEvery) return;
    const double span = now - s.cost_since;
    s.cost_since = now;
    uint64_t calls = 0, ticks = 0;
    const Armed* top[3] = {};
    uint64_t top_ticks[3] = {}, top_calls[3] = {};
    for (Armed* a : s.sites) {
        const uint64_t n = a->calls.exchange(0, std::memory_order_relaxed), t = a->ticks.exchange(0, std::memory_order_relaxed);
        calls += n;
        ticks += t;
        for (int i = 0; i < 3; ++i)
            if (t > top_ticks[i]) {
                for (int j = 2; j > i; --j) top[j] = top[j - 1], top_ticks[j] = top_ticks[j - 1], top_calls[j] = top_calls[j - 1];
                top[i] = a, top_ticks[i] = t, top_calls[i] = n;
                break;
            }
    }
    const double ms = static_cast<double>(ticks) * 1000.0 / static_cast<double>(qpc::freq());
    if (ms < kWorthMs) return;
    auto site_ms = [](uint64_t t) { return static_cast<double>(t) * 1000.0 / static_cast<double>(qpc::freq()); };
    std::string most;
    for (int i = 0; i < 3 && top[i]; ++i)
        most += journal::fmt("%s%s %.1f ms / %llu calls (%.2f us each)", i ? ", " : "", top[i]->site->name, site_ms(top_ticks[i]),
                             static_cast<unsigned long long>(top_calls[i]), site_ms(top_ticks[i]) * 1000.0 / static_cast<double>(top_calls[i] ? top_calls[i] : 1));
    NXLOG_I("pkp", "Journal: hooks took %.1f ms in %llu calls over %.1f s; most: %s", ms, static_cast<unsigned long long>(calls), span,
            most.c_str());
}

void install(const FeatureInstall& in) {
    State& s = st();
    journal::install();
    if (!s.sites.empty()) return;
    s.base = in.base;
    for (const Watcher* w : kWatchers)
        for (size_t i = 0; i < w->count; ++i) {
            Armed* a = new Armed;
            a->site = &w->sites[i];
            s.sites.push_back(a);
            const uint64_t at = in.base + a->site->at.site;
            if (a->site->at.entry) in.hooks.add_entry(at, &hook, a);
            else in.hooks.add_mid(at, &hook, a);
        }
    NXLOG_I("pkp", "Journal: %zu sites of %zu watchers, checked once the game runs", s.sites.size(), sizeof kWatchers / sizeof kWatchers[0]);
}

// Play mode's frame: the first call checks every site on its own and arms the ones that hold their word.
void frame(bool in_game, double, play::GameFrame*) {
    State& s = st();
    s.in_game.store(in_game, std::memory_order_relaxed);
    if (s.sites.empty() || s.checked.exchange(true)) return;
    size_t on = 0;
    for (Armed* a : s.sites) {
        uint32_t word = 0;
        if (first_bad_site(s.base, &a->site->at, 1, &word)) {
            NXLOG_W("pkp", "Journal: site %s (main+0x%llx) skipped: word %08x, expected %08x%s", a->site->name,
                    static_cast<unsigned long long>(a->site->at.site), word, a->site->at.word,
                    site_missing_from_lift(a->site->at, word) ? " (the lift has no hook site there: Set up again)" : "");
            continue;
        }
        a->on.store(true, std::memory_order_release);
        ++on;
    }
    NXLOG_I("pkp", "Journal: armed %zu of %zu sites", on, s.sites.size());
}

void game_frame(::Ctx* c) {
    State& s = st();
    if (!s.checked.load(std::memory_order_acquire)) return;
    const bool in_game = s.in_game.load(std::memory_order_relaxed);
    for (const Watcher* w : kWatchers)
        if (w->game_frame) w->game_frame(c, in_game);
    cost_line();
}

void remove() {   // the registry has removed the hooks
    State& s = st();
    for (Armed* a : s.sites) delete a;
    s.sites.clear();
    s.checked.store(false);
    s.in_game.store(false);
    s.base = 0;
    s.cost_since = 0;
    for (const Watcher* w : kWatchers)
        if (w->reset) w->reset();
}

}  // namespace

namespace journal {
uint64_t base() { return st().base; }
}  // namespace journal

const Feature kJournalFeature = {
    .name = "journal",
    .install = &install,
    .remove = &remove,
    .frame = &frame,
    .game_frame = &game_frame,
};

}  // namespace nxrt::games::pkp
