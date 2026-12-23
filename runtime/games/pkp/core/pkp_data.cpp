// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: who the game is, what its files are called, its factory controls.ini and its [pkp] keys (nxrt/game.h Info). Pure
// data, no runtime, so the factory settings can be read without linking the rest.
#include "core/pkp_game.h"

#include "core/pkp_game_version.h"
#include "core/pkp_settings.h"
#include "play_types.h"

namespace nxrt::games::pkp {

namespace {

// Factory keyboard and mouse bindings (play_types.h settings file). Button roles from the game's default pad layout
// (pokopia.wiki.fextralife.com/Controls): A interact, B run/back, X bag, Y pick up, R jump, ZR use move, ZL strafe, L set move,
// + main menu, - camera, D-pad follow/emote/swap move. Pads keep the console layout.
constexpr const char* kSettingsText = R"INI(
[meta]
defaults_rev = 7

[display]
render_scale = auto
fps_limit = 60

[bindings.all]
W = move_forward
S = move_back
A = move_left
D = move_right
Up = look_up
Down = look_down
Left = look_left
Right = look_right
E = btn_a
Return = btn_a
Keypad Enter = btn_a
Mouse1 = btn_zr
Mouse3 = btn_zl
Space = btn_r
Left Shift = btn_b
Backspace = btn_b
Tab = btn_x
F = btn_y
Q = btn_l
Left Ctrl = btn_lstick
V = btn_rstick
Escape = btn_plus
C = btn_minus
1 = dpad_up
2 = dpad_down
3 = dpad_left
4 = dpad_right
F5 = save

[bindings.play]
Mouse2 = mouse_mode

[bindings.menu]
Mouse3 = btn_b
WheelUp = dpad_up
WheelDown = dpad_down
)INI";

// Revision 2: the render scale follows the window (the NVN back end renders the targets larger) unless the player changed it.
// Revision 3: the frame limit follows the display's refresh rate (the game's own 60 Hz wait is off, pkp_play.cpp) unless the player changed it.
// Revision 4: in the menus the right button is B (back) and the wheel moves the selection (pkp_menu.cpp: hover and click).
// Revision 5: the middle mouse button is the Mouse mode key in play (the Joy-Con 2 mouse, pkp_play.cpp play_frame).
// Revision 6: F5 saves in the world. An all-context default leaves existing context-specific uses of F5 in force.
// Revision 7: the frame limit is 60 again, the console's rate, on every machine (phones keep 30). Many bugs only show above 60, so a
// higher rate is the player's choice in Settings > Display > Frame Rate Limit. A file still on the old factory auto takes 60; a limit
// the player picked (90, 120, Unlimited, ...) stays.
constexpr play::GameDefaultAddition kAdditions[] = {
    {6, play::Ctx::All, "F5", play::Act::Save},
    {5, play::Ctx::Play, "Mouse2", play::Act::MouseMode},
    {4, play::Ctx::Menu, "Mouse3", play::Act::BtnB},
    {4, play::Ctx::Menu, "WheelUp", play::Act::DpadUp},
    {4, play::Ctx::Menu, "WheelDown", play::Act::DpadDown},
};

constexpr play::GameDefaultChange kChanges[] = {
    {2, "display", "render_scale", "100", "auto"},
    {3, "display", "fps_limit", "60", "auto"},
    {7, "display", "fps_limit", "auto", "60"},
};

const play::GameDefaults& game_defaults() {
    static const play::GameDefaults d = [] {
        play::GameDefaults g;
        g.settings_text = kSettingsText;
        g.defaults_rev = 7;
        g.additions = kAdditions;
        g.addition_count = sizeof kAdditions / sizeof kAdditions[0];
        g.changes = kChanges;
        g.change_count = sizeof kChanges / sizeof kChanges[0];
        return g;
    }();
    return d;
}

}  // namespace

const game::Info& data_info() {
    static const game::Info info = [] {
        game::Info g;
        g.id = "pkp";
        g.title = "PKPal";
        g.product = "PKPal";
        g.short_title = "PKPal";
        g.program_id = 0x0400A3A01EE4C000ull;
        // the build this game layer is for (core/pkp_game_version.h)
        g.version = "3.0.0";
        g.main_base = mem::kMainBase;
        g.main_build = "24b7f2793553d9d274609fdd0db4b90f032c50db";
        g.main_build_name = "3.0.0";
        // The cloud island thread entry (the word from the entry's own adrp/ldr). Read from the 3.0.0 game binaries.
        g.cloud_island_entry = game::HostEntry{0x18af824, 0x3626528, 0x18afb98, 0x1c0, 0x1c8};
        // control.nacp is not in the dump yet: every language for now (bits of services::Language)
        g.languages = 0x1ffffu;
        g.platform = game::Platform::Switch2;
        g.exe_name = "pkp.exe";
        g.game_ini = "pkp.ini";
        g.shader_pack = "shader_cache.pkpshc";
        g.save_folder = "PokopiaRecompPC";
        // 3.0.0 merged over the base game: 45 files, 8,209,708,666 bytes. Keep in step with game-build/release_b/dump_hashes.json "romfs".
        g.romfs_min_files = 45;
        g.romfs_min_bytes = 8209708666ull;
        g.play_defaults = &game_defaults();
        g.settings_doc = &settings::doc_rows;
        g.player_key = &settings::player_key;
        return g;
    }();
    return info;
}

}  // namespace nxrt::games::pkp

void nxrt_register_game_pkp_data() { nxrt::game::set_current(&nxrt::games::pkp::data_info()); }
