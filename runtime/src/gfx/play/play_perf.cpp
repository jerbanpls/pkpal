// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode: the performance report's settings line (nxrt/perf_report.h): what the player set that changes the frame rate, with the sizes
// the NVN back end presented last. Called on the hitch monitor's thread every summary; it copies the display settings under st.mu and
// reads the rest from atomics (gfx::tuning(), the limiter, the extras' live upscale fields). Where the back end publishes the live 3D resolution
// (gfx::Tuning::res_*, a phone today: its game layer's resolution, dynamic resolution and scene upscaler replace [display] render_scale, [upscale]
// scene_scale and the upscaler), the line says that, as the frame rate counter does; the shadow scale is the one shadow maps were last made at.
#include "play_state.h"

#include <string>

#include "nxrt/gfx_tuning.h"
#include "nxrt/perf_report.h"

namespace nxrt::play {
namespace detail {
namespace {

const char* upscale_name(extras::UpscaleMode m) {
    switch (m) {
        case extras::UpscaleMode::Off: return "off";
        case extras::UpscaleMode::Fsr1: return "fsr1";
        case extras::UpscaleMode::Fsr3: return "fsr3";
        case extras::UpscaleMode::Dlss: return "dlss";
        case extras::UpscaleMode::Xess: return "xess";
        case extras::UpscaleMode::Nis: return "nis";
        case extras::UpscaleMode::Dlaa: return "dlaa";
        case extras::UpscaleMode::Nearest: return "nearest";
        case extras::UpscaleMode::Sgsr2: return "sgsr2";
    }
    return "?";
}

const char* aa_name(extras::AaMode m) {
    switch (m) {
        case extras::AaMode::Off: return "off";
        case extras::AaMode::SmaaLow: return "smaa low";
        case extras::AaMode::SmaaMedium: return "smaa medium";
        case extras::AaMode::SmaaHigh: return "smaa high";
        case extras::AaMode::SmaaUltra: return "smaa ultra";
    }
    return "?";
}

std::string describe() {
    G& st = g();
    DisplaySettings d;
    {
        std::lock_guard<std::mutex> lk(st.mu);
        d = st.settings.display;
    }
    const gfx::Tuning& tu = gfx::tuning();
    const int res_pct = tu.res_pct.load(std::memory_order_relaxed);
    const uint32_t res_scene = tu.res_scene_px.load(std::memory_order_relaxed), res_out = tu.res_out_px.load(std::memory_order_relaxed);
    const bool dynamic = res_pct > 0 ? tu.res_dynamic.load(std::memory_order_relaxed) : d.dynamic_resolution;
    std::string render_set, scene;
    if (res_pct > 0) render_set = "resolution " + std::to_string(res_pct) + "% of the screen, max " + std::to_string(tu.res_cap.load(std::memory_order_relaxed)) + "%";
    else if (d.render_width > 0 && d.render_height > 0) render_set = "fixed " + std::to_string(d.render_width) + "x" + std::to_string(d.render_height);
    else if (d.render_scale > 0) render_set = "render_scale " + std::to_string(d.render_scale) + "%";
    else render_set = "auto, render_mode " + d.render_mode;
    if (res_pct > 0 && res_scene && res_out)
        scene = "scene " + std::to_string(res_scene >> 16) + "x" + std::to_string(res_scene & 0xffff) + " -> " + std::to_string(res_out >> 16) + "x" +
                std::to_string(res_out & 0xffff);
    else scene = "scene scale " + std::to_string(extras::upscale_scene_scale()) + "%";
    const float shadow_made = tu.shadow_map_scale.load(std::memory_order_relaxed);
    const float shadow = shadow_made > 0.0f ? shadow_made : tu.shadow_scale.load(std::memory_order_relaxed);
    std::string cap = d.fps_cap == 0 ? "unlimited" : d.fps_cap < 0 ? "auto (refresh rate)" : std::to_string(d.fps_cap);
    char b[768];
    std::snprintf(b, sizeof b,
                  "window %s, output %dx%d, render %dx%d (%s), %s, dynamic resolution %s, shadow scale %.2fx; frame cap %s (limiter %.2f fps, game "
                  "ceiling %.0f fps), vsync %s, present mode asked %s (the swapchain line says what the driver gave); upscaler %s, aa %s",
                  d.window_mode.c_str(), tu.present_out_w.load(std::memory_order_relaxed), tu.present_out_h.load(std::memory_order_relaxed),
                  tu.present_src_w.load(std::memory_order_relaxed), tu.present_src_h.load(std::memory_order_relaxed), render_set.c_str(), scene.c_str(),
                  dynamic ? "on" : "off", static_cast<double>(shadow), cap.c_str(), st.limiter.target_fps(), st.limiter.max_fps(), d.vsync ? "on" : "off",
                  gfx::present_mode_name(present_mode_for(d)),
                  res_pct > 0 ? gfx::res_upscaler_name(tu.res_upscaler.load(std::memory_order_relaxed)) : upscale_name(extras::upscale_mode()),
                  aa_name(extras::aa_mode()));
    return b;
}

}  // namespace

void perf_settings_register() { perf::set_settings_source(&describe); }

}  // namespace detail
}  // namespace nxrt::play
