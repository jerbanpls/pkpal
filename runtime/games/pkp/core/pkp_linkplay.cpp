// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Game layer, Link Play "Interact everywhere" (pkp_linkplay.h).
//
// The game keeps what a session's players may do as a 36-bit permission pattern. The function at main+0xba740 builds it in x13 when a
// session starts or a town loads: the normal online pattern in Palette Town, the Spectator pattern (watch only) in every story area. The
// midhook sits on the `movk x13, #1, lsl #32` that adds the online bit once the pattern is chosen, and puts the normal pattern there. When
// the host chose Spectator Mode (x22 bit 0) the choice stands.
#include "core/pkp_linkplay.h"

#include <atomic>
#include <cstring>
#include <string>

#include "core/pkp_settings.h"
#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/services_api.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";
constexpr const char* kName = "Interact everywhere";
constexpr uint8_t kVariant = 1;   // the ldn session variant while the hook is armed; other players' games compare it

constexpr const char* kBuild = "24b7f2793553d9d274609fdd0db4b90f";   // main of 3.0.0: the start of its build id
constexpr uint64_t kSite = 0xba810;
constexpr uint32_t kSiteWord = 0xf2c0002d;        // the movk
constexpr int kPatternReg = 13, kSpectatorReg = 22;
constexpr uint64_t kOnlinePattern = 0x5ffffffe;   // bits 1 to 28 and 30

struct State {
    uint64_t base = 0;
    HookSet* hooks = nullptr;
    uint32_t hook = 0;                 // 0: off, refused or not installed
    bool checked = false;
    std::atomic<bool> armed{false};    // set on the main thread, read by the hook on a game thread
    std::atomic<bool> logged{false};
} g;

void set_variant(uint8_t variant) { services::ldnapi::set_session_variant(variant, kName); }

int on_site(::Ctx* c, uint64_t, void*) {
    uint64_t& pattern = c->x[kPatternReg];
    if (!g.armed.load(std::memory_order_acquire) || (c->x[kSpectatorReg] & 1) || pattern == kOnlinePattern) return 0;
    pattern = kOnlinePattern;
    if (!g.logged.exchange(true, std::memory_order_relaxed)) NXLOG_I(kTag, "%s: this session's players may interact here", kName);
    return 0;
}

void install(const FeatureInstall& in) {
    if (g.hook) return;
    set_variant(0);
    if (!settings::get_bool(settings::Key::LinkInteractEverywhere)) {
        NXLOG_I(kTag, "%s: off ([pkp] link_interact_everywhere)", kName);
        return;
    }
    g.base = in.base;
    g.hooks = &in.hooks;
    g.checked = false;
    g.logged = false;
    g.hook = in.hooks.add_mid(in.base + kSite, &on_site);
}

void remove() {
    g.armed = false;
    g.logged = false;
    g.checked = false;
    g.hook = 0;
    g.hooks = nullptr;
    set_variant(0);
}

// Whether the loaded game is the one the hook was written for; logs why not.
bool game_fits() {
    const Module* main = module_at(g.base);
    if (!main || !main->build_id().starts_with(kBuild)) {
        NXLOG_W(kTag, "%s: stays off, main build %s is not a supported one", kName, main ? main->build_id().c_str() : "(none)");
        return false;
    }
    const uint64_t at = g.base + kSite;
    const auto offset = static_cast<unsigned long long>(kSite);
    if (!fn_lookup(at)) {
        NXLOG_W(kTag, "%s: stays off, the built game has no hook place at main+0x%llx (set the game up again)", kName, offset);
        return false;
    }
    uint32_t word = 0;
    if (mem::is_mapped(at, sizeof word)) std::memcpy(&word, reinterpret_cast<const void*>(at), sizeof word);
    if (word != kSiteWord) NXLOG_W(kTag, "%s: stays off, main+0x%llx holds 0x%08x and not 0x%08x", kName, offset, word, kSiteWord);
    return word == kSiteWord;
}

void frame(bool, double, play::GameFrame*) {
    if (!g.hook || g.checked) return;
    g.checked = true;
    if (game_fits()) {
        set_variant(kVariant);
        g.armed.store(true, std::memory_order_release);
        NXLOG_I(kTag, "%s: on. Every player of a Link Play session needs the same setting", kName);
        return;
    }
    g.hooks->remove(g.hook);
    g.hook = 0;
    set_variant(0);
}

}  // namespace

const Feature kLinkplayFeature = {.name = "linkplay", .install = &install, .remove = &remove, .frame = &frame};

}  // namespace nxrt::games::pkp
