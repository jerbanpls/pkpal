// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch input: the touch mode (pkp_touch_mode.h). Logs under the tag "touch", Info: the first decision "touch mode: <m>
// (setting <s>, pads <n>, touch <0|1>)", a change "touch mode: <old> -> <new> (...)", the own controls going or coming with the mode
// unchanged "touch mode: <m> stays, own controls on|off (...)"; a setting saved with no mode change logs nothing
// and is still sent to the app (its overlay keys the pad-disconnect rule on auto). The app's menu picks the setting too (what 1 from the
// app, the setting's index): saved like the game's own Settings row, "touch mode: the app picked <s>". Its Edit layout (what 4) opens the
// layout editor (input/pkp_touch_edit.h).
#include "input/pkp_touch_mode.h"
#include "core/pkp_settings.h"
#include "input/pkp_touch_edit.h"

#include <atomic>
#include <cstdio>
#include <string>

#include "nxrt/log.h"
#include "nxrt/notices.h"

namespace nxrt::games::pkp::touch_mode {
namespace {

constexpr const char* kTag = "touch";
constexpr uint32_t kAppTouchMode = 1;                   // GameHost::app_message what: 0x8101
constexpr uint32_t kAppEditLayout = 4;                  // GameHost::app_inbox what: 0x8104, the value the app's Snap switch
constexpr uint64_t kPadGoneNs = 1000ull * 1000000ull;   // auto: the pad count at 0 this long before Surfaces turns Full
constexpr uint64_t kInboxNs = 250ull * 1000000ull;      // the app's messages are polled this often (a JNI round trip each)
constexpr const char* kSettingNames[] = {"auto", "hybrid", "full", "off"};   // in Setting order: the Spec's choices

struct State {
    std::atomic<Mode> mode{Mode::Off};
    std::atomic<uint32_t> swaps{0};
    std::atomic<bool> touch{false}, visuals{false};
    // main thread
    bool started = false, warned = false;
    uint32_t epoch = 0, gen = 0;
    Setting setting = Setting::Off;
    uint64_t due_ns = 0;   // a pad-gone change waits until then (0: none waits)
    uint64_t inbox_ns = 0;   // the app's messages were last polled
};
State g;

Setting read_setting() {
    const std::string v = settings::get_str(settings::Key::TouchMode);
    for (int i = 0; i < 4; ++i)
        if (v == kSettingNames[i]) return static_cast<Setting>(i);
    if (!g.warned) NXLOG_W(kTag, "touch mode: [pkp] touch_mode '%s' is none of auto hybrid full off: off", v.c_str());
    g.warned = true;
    return Setting::Off;
}

Mode decide(Setting s, const play::InputDevices& d) {
    if (!d.touch) return Mode::Off;
    switch (s) {
        case Setting::Auto: return d.pads > 0 ? Mode::Surfaces : Mode::Full;
        case Setting::Hybrid: return Mode::Surfaces;
        case Setting::Full: return Mode::Full;
        case Setting::Off: break;
    }
    return Mode::Off;
}

// The app's menu: Edit layout, or a setting picked (GameHost::app_inbox, what kAppTouchMode, the value a Setting): saved as the game's
// Settings row saves it, so the generation moves and this update decides with it.
void take_app_pick(play::GameHost* host, uint64_t now_ns) {
    if (now_ns - g.inbox_ns < kInboxNs) return;
    g.inbox_ns = now_ns;
    uint32_t what = 0;
    int32_t v = 0;
    while (host->app_inbox(&what, &v)) {
        if (what == kAppEditLayout) touch_edit::begin(host, v != 0, now_ns);
        if (what != kAppTouchMode || v < 0 || v > 3) continue;
        const bool saved = settings::set_str(settings::Key::TouchMode, kSettingNames[v]);
        NXLOG_I(kTag, "touch mode: the app picked %s (%s)", kSettingNames[v], saved ? "saved" : "in force until the game closes");
    }
}

}  // namespace

Mode now() { return g.mode.load(std::memory_order_relaxed); }
bool visuals() { return g.visuals.load(std::memory_order_relaxed); }
Setting setting() { return g.setting; }
bool touch_known() { return g.touch.load(std::memory_order_relaxed); }
uint32_t swaps() { return g.swaps.load(std::memory_order_relaxed); }

const char* name(Mode m) {
    static const char* const kNames[] = {"off", "surfaces", "full"};
    return kNames[static_cast<int>(m)];
}
const char* name(Setting s) { return kSettingNames[static_cast<int>(s)]; }

bool update(play::GameHost* host, uint64_t now_ns) {
    take_app_pick(host, now_ns);
    const play::InputDevices d = host->input_devices();
    const uint32_t gen = settings::generation();
    const bool moved = !g.started || d.epoch != g.epoch || gen != g.gen;
    if (!moved && !(g.due_ns && now_ns >= g.due_ns)) return false;
    const Setting before = g.setting;
    if (!g.started || gen != g.gen) g.setting = read_setting();
    g.epoch = d.epoch;
    g.gen = gen;
    g.touch.store(d.touch, std::memory_order_relaxed);
    const Mode cur = now(), want = decide(g.setting, d);
    const bool setting_moved = g.started && g.setting != before;
    const int value = static_cast<int>(want) | static_cast<int>(g.setting) << 4;
    // the pad count fell to 0 in auto (the setting unchanged): wait from the update that first saw it
    if (g.started && !setting_moved && g.setting == Setting::Auto && cur == Mode::Surfaces && want == Mode::Full) {
        if (!g.due_ns) g.due_ns = now_ns + kPadGoneNs;
        if (now_ns < g.due_ns) return false;
    }
    g.due_ns = 0;
    // a pad attached or removed with the mode unchanged (forced Full) moves it too: set in every branch below
    const bool vis = g.setting == Setting::Full && want == Mode::Full && d.pads == 0;   // mode 2: the setting full only, never auto
    const bool vis_was = g.visuals.exchange(vis, std::memory_order_relaxed);
    char facts[64];
    std::snprintf(facts, sizeof facts, "setting %s, pads %u, touch %d", name(g.setting), static_cast<unsigned>(d.pads),
                  d.touch ? 1 : 0);
    static const char* const kNotice[] = {"Touch: off", "Touch: hybrid", "Touch: full"};
    const char* const notice = vis ? "Touch: Full (Experimental)" : kNotice[static_cast<int>(want)];   // experimental: mode 2 only
    if (g.started && want == cur && vis != vis_was) {   // Full stays: auto <-> full, or a pad came or went (the own controls go or come)
        NXLOG_I(kTag, "touch mode: %s stays, own controls %s (%s)", name(cur), vis ? "on" : "off", facts);
        if (g.setting == Setting::Full) notices::post("touch", notice, 1.0);   // full -> auto: no notice, as upstream (no mode moved)
    }
    if (!g.started) {
        g.started = true;
        g.mode.store(want, std::memory_order_relaxed);
        NXLOG_I(kTag, "touch mode: %s (%s)", name(want), facts);
        host->app_message(kAppTouchMode, value);
        return false;
    }
    if (want == cur) {
        if (setting_moved) host->app_message(kAppTouchMode, value);
        return false;
    }
    g.mode.store(want, std::memory_order_relaxed);
    g.swaps.fetch_add(1, std::memory_order_relaxed);
    NXLOG_I(kTag, "touch mode: %s -> %s (%s)", name(cur), name(want), facts);
    notices::post("touch", notice, 1.0);
    host->app_message(kAppTouchMode, value);
    return true;
}

}  // namespace nxrt::games::pkp::touch_mode
