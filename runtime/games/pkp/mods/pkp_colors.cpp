// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Color Presets (Key::ColorPreset) and Colorblind Assist (Key::ColorblindAssist): the picture in other colors. The present step multiplies
// the finished picture with one matrix (extras::set_color_matrix), so menus change too, no hook is needed and the game sees nothing of it:
// it works in Link Play as well.
#include "core/pkp_feature.h"
#include "core/pkp_settings.h"
#include "nxrt/extras.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {
// By rows, for the picture as it goes to the screen (sRGB-encoded).
struct Matrix { float m[9]; };
constexpr Matrix kSame = {{1, 0, 0, 0, 1, 0, 0, 0, 1}};
constexpr Matrix operator*(const Matrix& a, const Matrix& b) {   // b first
    Matrix r{};
    for (int i = 0; i < 9; ++i)
        for (int k = 0; k < 3; ++k) r.m[i] += a.m[i / 3 * 3 + k] * b.m[k * 3 + i % 3];
    return r;
}
// 0: gray by the light each color gives (Rec. 709); 1: as it is; above: stronger colors.
constexpr Matrix saturation(float s) {
    constexpr float kLight[3] = {0.2126f, 0.7152f, 0.0722f};
    Matrix r{};
    for (int i = 0; i < 9; ++i) r.m[i] = kLight[i % 3] * (1 - s) + s * kSame.m[i];
    return r;
}
constexpr Matrix gains(float red, float green, float blue) { return {{red, 0, 0, 0, green, 0, 0, 0, blue}}; }
constexpr Matrix kPresets[] = {kSame, saturation(1.3f), gains(1.027f, 1.0f, 0.914f), gains(0.934f, 0.991f, 1.036f), saturation(0)};

// What someone without that cone does not see is what `sees` (the simulation of Machado, Oliveira and Fernandes, 2009, at full strength)
// takes away. `shift` moves it to the colors they do see. White, gray and black stay.
constexpr Matrix assist(const Matrix& sees, const Matrix& shift) {
    Matrix lost{};
    for (int i = 0; i < 9; ++i) lost.m[i] = kSame.m[i] - sees.m[i];
    Matrix r = shift * lost;
    for (int i = 0; i < 9; ++i) r.m[i] += kSame.m[i];
    return r;
}
constexpr Matrix kFromRed = {{0, 0, 0, 0.7f, 1, 0, 0.7f, 0, 1}}, kFromBlue = {{1, 0, 0.7f, 0, 1, 0.7f, 0, 0, 0}};
constexpr Matrix kAssists[] = {
    kSame,
    assist({{0.152286f, 1.052583f, -0.204868f, 0.114503f, 0.786281f, 0.099216f, -0.003882f, -0.048116f, 1.051998f}}, kFromRed),
    assist({{0.367322f, 0.860646f, -0.227968f, 0.280085f, 0.672501f, 0.047413f, -0.011820f, 0.042940f, 0.968881f}}, kFromRed),
    assist({{1.255528f, -0.076749f, -0.178779f, -0.078411f, 0.930809f, 0.147602f, 0.004733f, 0.691367f, 0.303900f}}, kFromBlue),
};

int g_preset, g_assist;   // in force now

void apply(int preset, int assist) {
    if (preset == g_preset && assist == g_assist) return;
    g_preset = preset, g_assist = assist;
    const Matrix both = kAssists[assist] * kPresets[preset];
    extras::set_color_matrix(preset | assist ? both.m : nullptr);
    NXLOG_I("pkp", "colors: preset %d, colorblind assist %d", preset, assist);   // by the player, so not often
}

void frame(::Ctx*) { apply(settings::live_int(settings::Key::ColorPreset), settings::live_int(settings::Key::ColorblindAssist)); }
void remove() { apply(0, 0); }
}  // namespace

extern const Feature kColorsFeature;
const Feature kColorsFeature = {.name = "colors", .remove = &remove, .game_frame = &frame};
}  // namespace nxrt::games::pkp
