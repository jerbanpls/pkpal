// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer for recompia-world: clean-room terminal client. Registers only port features (display, input, upscalers, audio) and
// kTerminalClientFeature — zero solo gameplay mods, zero legacy world/client/ hacks, zero world/server/ code.
#include "core/pkp_game.h"
#include "core/pkp_feature.h"
#include "core/pkp_job_spin.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_uuid.h"
#include "input/pkp_kbm.h"
#include "input/pkp_play.h"
#include "render/pkp_loading_backdrop.h"
#include "render/pkp_quality.h"
#include "render/pkp_shoulder_camera.h"
#include "render/pkp_taa.h"
#include "world/terminal/pkp_terminal_feature.h"
#if NXRT_TESTTOOLS
#include "test/pkp_test_bridge.h"
#include "test/pkp_test_bridge_probes.h"
#include "world/terminal/pkp_terminal_hud.h"
#include "world/terminal/pkp_terminal_input.h"
#include "world/terminal/pkp_terminal_talk.h"
#include "world/terminal/pkp_terminal_wall.h"
#endif

#include <algorithm>
#include <array>
#include <cstring>

#include "play_game.h"
#include "play_types.h"

namespace nxrt::games::pkp {
namespace {

constexpr const Feature* kFeatures[] = {
    &kSaveUuidFeature,
    &kPlayFeature,
    &kKbmFeature,
    &kLoadingBackdropFeature,
    &kQualityFeature,
    &kJobSpinFeature,
    &kTaaFeature,
    &kShoulderCameraFeature,
    &kTerminalClientFeature,
#if NXRT_TESTTOOLS
    &kTestBridgeFeature,
#endif
};
constexpr size_t kFeatureCount = std::size(kFeatures);

struct Registry {
    HookSet sets[kFeatureCount];
    HookSet tick;
    bool render_installed = false;
    bool installed = false;
};

Registry& reg() {
    static Registry r;
    return r;
}

int hook_game_frame(::Ctx* c, uint64_t, void*) {
    for (const Feature* f : kFeatures)
        if (f->game_frame) f->game_frame(c);
    return 0;
}

void install_render_all(uint64_t base, const play::DisplaySettings& d, int window_w, int window_h) {
    Registry& r = reg();
    if (r.render_installed) return;
    for (size_t i = 0; i < kFeatureCount; ++i)
        if (kFeatures[i]->install_render) kFeatures[i]->install_render(base, d, window_w, window_h, r.sets[i]);
    r.render_installed = true;
}

void install_all(uint64_t base, play::GameHost* host, const play::Settings& s) {
    Registry& r = reg();
    if (r.installed) return;
#if NXRT_TESTTOOLS
    test_bridge::Role br;
    br.name = "world_client";
    br.has_renderer = true;
    br.allow_world_mut = false;
    br.status = [](::Ctx* c, uint64_t b, uint64_t frame, std::string* out) {
        const uint64_t wv = world::terminal::wall::violation_count();
        const uint64_t lv = world::terminal::wall::logic_violation_count();
        *out = "{\"bridge_role\":\"world_client\",\"member\":" + std::to_string(terminal_client_member()) +
               ",\"stage_up\":" + test_bridge::b2s(test_bridge::stage_is_up(b)) +
               ",\"area\":" + std::to_string(test_bridge::current_area(b)) +
               ",\"title_name_missing\":" + test_bridge::b2s(test_bridge::title_name_missing(c, b)) +
               ",\"wall_armed\":" + test_bridge::b2s(world::terminal::wall::armed()) +
               ",\"write_violations\":" + std::to_string(wv) + ",\"logic_violations\":" + std::to_string(lv) +
               ",\"frame\":" + std::to_string(frame) + "}";
        return true;
    };
    br.wall_violations = [](std::string* out) {
        const uint64_t wv = world::terminal::wall::violation_count();
        const uint64_t lv = world::terminal::wall::logic_violation_count();
        const auto entries = world::terminal::wall::recent_violations();
        std::string arr = "[";
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (i > 0) arr += ",";
            arr += "{\"kind\":" + test_bridge::jstr(e.is_logic ? "logic" : "write") +
                   ",\"r_off\":" + std::to_string(e.r_off) + ",\"fn_rel\":" + std::to_string(e.fn_rel) +
                   ",\"hits\":" + std::to_string(e.hits) + ",\"domain\":" + test_bridge::jstr(e.domain) +
                   ",\"detail\":" + test_bridge::jstr(e.detail) + "}";
        }
        arr += "]";
        *out = "{\"armed\":" + std::string(test_bridge::b2s(world::terminal::wall::armed())) +
               ",\"logic_wall_instrumented\":true,\"write_violations\":" + std::to_string(wv) +
               ",\"logic_violations\":" + std::to_string(lv) +
               ",\"total\":" + std::to_string(wv + lv) + ",\"entries\":" + arr + "}";
        return true;
    };
    br.on_logic_violation = [](const char* detail, uint64_t fn_rel) {
        world::terminal::wall::record_logic_violation(detail, fn_rel);
    };
    br.extra_talk = [](std::string* out) {
        const auto snap = world::terminal::talk::snapshot();
        std::string ch = "[";
        for (size_t i = 0; i < snap.choices.size(); ++i) {
            if (i > 0) ch += ",";
            ch += test_bridge::jstr(snap.choices[i]);
        }
        ch += "]";
        *out = "{\"open\":" + std::string(test_bridge::b2s(snap.open)) +
               ",\"is_choices\":" + test_bridge::b2s(snap.is_choices) + ",\"talk_id\":" + std::to_string(snap.talk_id) +
               ",\"chara\":" + std::to_string(snap.chara) +
               ",\"message\":" + test_bridge::jstr(snap.message) + ",\"choices\":" + ch + "}";
        return true;
    };
    br.extra_target = [](std::string* out) {
        float orig[3] = {}, dir[3] = {};
        const bool have_ray = world::terminal::input::camera_ray(orig, dir);
        const auto pr = world::terminal::hud::current_prompt();
        *out = "{\"have_ray\":" + std::string(test_bridge::b2s(have_ray)) + ",\"origin\":[" + test_bridge::jnum(orig[0]) + "," +
               test_bridge::jnum(orig[1]) + "," + test_bridge::jnum(orig[2]) + "],\"dir\":[" + test_bridge::jnum(dir[0]) + "," +
               test_bridge::jnum(dir[1]) + "," + test_bridge::jnum(dir[2]) + "],\"prompt_target\":" +
               std::to_string(static_cast<uint8_t>(pr.target)) + ",\"prompt_label\":" + test_bridge::jstr(pr.label) + "}";
        return true;
    };
    test_bridge::set_role(br);
#endif
    r.tick.add_mid(base + layout::kFrameStep, &hook_game_frame);
    for (size_t i = 0; i < kFeatureCount; ++i)
        if (kFeatures[i]->install) kFeatures[i]->install(FeatureInstall{base, host, s, r.sets[i]});
    r.installed = true;
}

void frame_all(bool in_game, double step_seconds, play::GameFrame* out) {
    for (const Feature* f : kFeatures)
        if (f->frame) f->frame(in_game, step_seconds, out);
}

void settings_changed_all(const play::Settings& s) {
    for (const Feature* f : kFeatures)
        if (f->settings_changed) f->settings_changed(s);
}

void remove_all() {
    Registry& r = reg();
    r.tick.clear();
    for (size_t i = kFeatureCount; i-- > 0;) {
        r.sets[i].clear();
        if (kFeatures[i]->remove) kFeatures[i]->remove();
    }
    r.installed = r.render_installed = false;
}

bool layer_on(const Feature* f) { return f->overlay_active && f->overlay_draw && f->overlay_active(); }
bool overlay_active_all() { return std::any_of(std::begin(kFeatures), std::end(kFeatures), layer_on); }
void overlay_draw_all(gfx::OverlayCanvas& c) {
    for (const Feature* f : kFeatures)
        if (layer_on(f)) f->overlay_draw(c);
}

void status_all(char* buf, size_t n) {
    if (!n) return;
    buf[0] = 0;
    for (const Feature* f : kFeatures) {
        if (!f->status_text) continue;
        const size_t k = std::strlen(buf);
        if (k + 1 < n) f->status_text(buf + k, n - k);
    }
}

const play::GamePlay& game_play() {
    static const play::GamePlay t = [] {
        play::GamePlay p;
        p.frame_update = layout::kFrameUpdate;
        p.display_options = play::kDisplayOptQuality;
        p.quality_preset = &quality_preset;
        p.install_render = &install_render_all;
        p.install = &install_all;
        p.remove = &remove_all;
        p.frame = &frame_all;
        p.settings_changed = &settings_changed_all;
        p.display_live = &play_display_live;
        p.display_hook_calls = &play_display_calls;
        p.status_text = &status_all;
        p.overlay_layer = {&overlay_active_all, &overlay_draw_all};
        return p;
    }();
    return t;
}

}  // namespace

const game::Info& full_info() {
    static const game::Info info = [] {
        game::Info g = core_info();
        g.play = &game_play();
        g.render = &render_info();
        return g;
    }();
    return info;
}

}  // namespace nxrt::games::pkp

void nxrt_register_game_pkp() { nxrt::game::set_current(&nxrt::games::pkp::full_info()); }
