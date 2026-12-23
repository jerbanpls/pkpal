// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, test tool (pkp_touch_probe.h). Commands, one per "x" line:
//   press <act>   one pulse of a play-mode action (play_types.h parse_act names: btn_x opens the bag, btn_plus the main menu)
//   select <family> <selector> <index>   a direct select (ui/pkp_select.h), run by the next game-frame tick, which logs the result:
//                 bag (Selector on the bag), menu (MainMenu), hud (HudPouch, no screen open), choice (Choice on the talk window),
//                 requests, dlc (Selector on those screens; dlc selector 0 = a tile, 1 = the column)
//   where <u> <v> [aspect]   what is under a picture point (ui/pkp_touch_map.h), logged as "where: hit <Hit> index <i> act <a> family
//                 <f> selector <s> screen <kind> picture <ms>" ("hit Prompt grown": through its grown thumb margin; index / family
//                 -1 / none unless an entry; picture = the pane picture's age, -1 when it predates the top screen; then "action <n>":
//                 a key guide prompt's input action, Where::action); aspect defaults to [display] width / height
//   bag <slot>    the offline bag's slot (save common + layout::kBagOffline, core/pkp_items.h): "bag: slot <s> item <id> count <n>
//                 total <t>" (t: that item's count over the 120 slots); "bag item <id>": "bag: item <id> total <t>"
//   panes [layout id]   the pane scanner's kept picture (the panes touch_map reads): layout, name, rectangle, one line each
//   screen        the top screen (class, kind), its selectors 0..3 (selected, count, columns) and the menu pointer's selected pane
//                 (ui/pkp_menu_picture.h pointer_selected: only while the pointer is active, never a grouping pane)
//   walk dry 0|1  the cursor walk's dry run (ui/pkp_menu_walk.h): it logs the button it would press at its entry and presses nothing
//   scan off|on   the touch feature's pane scan paused / resumed (the touch map's picture then ages past current)
//   nohandy 0|1   the touch map reads the bag as having no handy bag row (ui/pkp_touch_map.h set_test_no_handy)
//   tables <records> <widgets>   the touch map's prompt record and widget tables cut to these sizes and emptied (64 8: as built)
//   mark <token>  logs "mark <token>" and flushes the log: the log is flushed every 100 Info lines or at a warning, so a line count
//                 taken as a mark can have lines written before it land after it; the line of this answer is an exact mark
//   player        the local player's position and heading (the test tooling's probe, nxrt/tt.h read_state) and the render view's yaw
//                 (atan2 of look - eye in x, z; render/pkp_view_projection.h) and distance (|look - eye|)
//   vpad <args>   a virtual pad command (play_vpad.h: "attach switch", "detach", ...), logged "vpad <args>: ok|failed"
//   touch         the touch mode in force and its setting (input/pkp_touch_mode.h), and the input devices play mode sees
//                 (GameHost::input_devices), and the touch feature's last output (input/pkp_touch.h touch_status): "touch: mode <m>
//                 setting <s> pads <n> touch <0|1> epoch <e> out <lx> <ly> <rx> <ry> held 0x<mask>"
//   m2 where      mode 2's own controls (input/pkp_touch_controls.h where_line): "m2: <name> <x> <y> <diameter> px" per control in picture
//                 pixels, "m2: rect <swipe|pouch|move|bubble|prompt i> x0 y0 x1 y1", "m2: visible <0|1> px_per_mm <p>"
//   creatures     the characters near the player that the world gestures test a finger's ray against (input/pkp_touch.h
//                 creatures_lines): "creature: <x> <y> <z> feet <u> <v>" each, nearest first, then "creatures: <n>"
//   inputlock 0|1 the local player's input lock bit (layout::kInputLockBit, as a cutscene sets it) cleared / set: "inputlock <n>: set|no
//                 player" (mode 2's controls hide under it with no screen)
//   mode <auto|hybrid|full|off>   [pkp] touch_mode saved through settings::set_str, as the game's Settings row saves it: "mode <v>:
//                 saved|refused"
// The handler runs on the thread that polls the scripted fingers (play mode's frame update, the main thread), where GameHost may be
// called. Each command logs what it did under the tag "probe".
#include "test/pkp_touch_probe.h"
#include "core/pkp_items.h"
#include "core/pkp_settings.h"
#include "input/pkp_aim.h"
#include "input/pkp_touch.h"
#include "input/pkp_touch_controls.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_menu_walk.h"
#include "ui/pkp_select.h"
#include "ui/pkp_touch_map.h"
#include "render/pkp_view_projection.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "nxrt/log.h"
#include "nxrt/tt.h"
#include "play_types.h"
#include "play_vpad.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "probe";
uint64_t g_base = 0;

// The probe's family names -> the family and the screen it expects on top.
bool parse_family(const char* name, select::Target* t) {
    static const struct { const char* name; select::Family family; screens::Kind screen; } kFamilies[] = {
        {"bag", select::Family::Selector, screens::Kind::Bag},
        {"menu", select::Family::MainMenu, screens::Kind::MainMenu},
        {"hud", select::Family::HudPouch, screens::Kind::None},
        {"choice", select::Family::Choice, screens::Kind::Talk},
        {"requests", select::Family::Selector, screens::Kind::Requests},
        {"dlc", select::Family::Selector, screens::Kind::Dlc},
    };
    for (const auto& f : kFamilies) {
        if (std::strcmp(name, f.name) != 0) continue;
        t->family = f.family;
        t->screen = f.screen;
        return true;
    }
    return false;
}

void where(play::GameHost* host, float u, float v, float aspect) {
    if (aspect <= 0.f) {
        const auto& d = host->settings().display;
        aspect = d.height > 0 ? static_cast<float>(d.width) / static_cast<float>(d.height) : 16.f / 9.f;
    }
    const touch_map::Where w = touch_map::at(u, v, aspect);
    const bool entry = w.hit == touch_map::Hit::Entry;
    NXLOG_I(kTag, "where: hit %s%s index %d act %s family %s selector %d screen %s picture %d (u %.4f v %.4f aspect %.3f, pane %.0f,%.0f..%.0f,%.0f) action %u",
            touch_map::hit_name(w.hit), w.grown ? " grown" : "", entry ? w.target.index : -1, w.act == play::Act::None ? "none" : play::act_info(w.act).name,
            entry ? select::family_name(w.target.family) : "none", entry ? w.target.selector : -1, screens::kind_name(w.target.screen), menu_picture::age_ms(), u, v, aspect, w.x0, w.y0, w.x1, w.y1,
            static_cast<unsigned>(w.action));
}

// The offline bag's slots, 0 when the save is not loaded.
uint64_t bag_slots() {
    const uint64_t save = guest::ok(g_base + layout::kSaveRoot, 8) ? guest::rd<uint64_t>(g_base + layout::kSaveRoot) : 0;
    const uint64_t arr = save ? save + layout::kSaveCommon + layout::kBagOffline : 0;
    return arr && guest::ok(arr, layout::kBagSlots * items::kSlotSize) ? arr : 0;
}

uint32_t bag_total(uint64_t arr, uint32_t id) {
    uint32_t n = 0;
    for (uint32_t i = 0; id && i < layout::kBagSlots; ++i) {
        const uint64_t p = guest::rd<uint64_t>(arr + i * items::kSlotSize + items::kSlotPayload);
        if (items::id_of(p) == id) n += items::count_of(p);
    }
    return n;
}

void bag(const char* line) {
    const uint64_t arr = bag_slots();
    unsigned slot = 0, id = 0;
    if (!arr) {
        NXLOG_I(kTag, "bag: no save");
    } else if (std::sscanf(line, "bag item %u", &id) == 1) {
        NXLOG_I(kTag, "bag: item %u total %u", id, bag_total(arr, id));
    } else if (std::sscanf(line, "bag %u", &slot) == 1 && slot < layout::kBagSlots) {
        const uint64_t p = guest::rd<uint64_t>(arr + slot * items::kSlotSize + items::kSlotPayload);
        NXLOG_I(kTag, "bag: slot %u item %u count %u total %u", slot, items::id_of(p), items::count_of(p), bag_total(arr, items::id_of(p)));
    } else {
        NXLOG_W(kTag, "bag: bad command '%s'", line);
    }
}

void panes(unsigned lay) {
    const menu_picture::Picture& s = menu_picture::picture();
    size_t n = 0;
    for (const menu_picture::Pane& p : s.panes) {
        if (lay && p.lay_id != lay) continue;
        ++n;
        NXLOG_I(kTag, "pane %u/%u '%s'%s rect %.0f,%.0f..%.0f,%.0f", p.lay_id, p.lay_sub, p.name, p.item ? " [item]" : p.cursor ? " [cursor]" : "", p.x0, p.y0, p.x1, p.y1);
    }
    NXLOG_I(kTag, "panes: %zu of %zu kept", n, s.panes.size());
}

void screen() {
    const screens::Top t = screens::top(g_base, 0);
    char sel[160] = "";
    size_t at = 0;
    for (int k = 0; k < 4 && at < sizeof sel; ++k) {
        const uint64_t s = screens::selector(t.screen, k);
        if (!s) break;
        at += std::snprintf(sel + at, sizeof sel - at, " sel%d %d/%d cols %d", k, screens::selected(s), screens::count(s), screens::columns(s));
    }
    const menu_picture::Pane* focused = menu_picture::pointer_selected(nullptr);
    NXLOG_I(kTag, "screen: cls 0x%x kind %s%s; pointer %s focused '%s'", t.cls, screens::kind_name(t.kind), sel, menu_picture::pointer_active() ? "on" : "off",
            focused ? focused->name : "");
}

void player() {
    tt::GameState s;
    const bool ok = tt::read_state(&s) && s.have_player;
    const view_projection::View v = view_projection::capture(g_base, 0);
    const double cam = v.valid ? std::atan2(v.look[0] - v.eye[0], v.look[2] - v.eye[2]) : 0.0;
    const double dist = v.valid ? std::sqrt(std::pow(v.look[0] - v.eye[0], 2) + std::pow(v.look[1] - v.eye[1], 2) + std::pow(v.look[2] - v.eye[2], 2)) : 0.0;
    NXLOG_I(kTag, "player: %s pos %.1f %.1f %.1f heading %.3f camera yaw %.3f distance %.1f (%s)", ok ? "live" : "none", s.pos[0], s.pos[1], s.pos[2],
            s.yaw, cam, dist, v.valid ? "view" : "no view");
}

void on_line(const char* line, void* user) {
    auto* host = static_cast<play::GameHost*>(user);
    char name[32] = "";
    play::Act a = play::Act::None;
    select::Target t{};
    if (std::sscanf(line, "press %31s", name) == 1 && play::parse_act(name, &a) && a != play::Act::None) {
        host->pulse(a);
        NXLOG_I(kTag, "press %s", name);
    } else if (std::sscanf(line, "select %31s %d %d", name, &t.selector, &t.index) == 3 && parse_family(name, &t)) {
        NXLOG_I(kTag, "select %s %d %d: ticket %u", name, t.selector, t.index, select::request(t));
    } else if (float u, v, aspect = 0.f; std::sscanf(line, "where %f %f %f", &u, &v, &aspect) >= 2) {
        where(host, u, v, aspect);
    } else if (unsigned lay = 0; std::strncmp(line, "panes", 5) == 0) {
        std::sscanf(line, "panes %u", &lay);
        panes(lay);
    } else if (int dry = 0; std::sscanf(line, "walk dry %d", &dry) == 1) {
        menu_walk::set_dry_run(dry != 0);
        NXLOG_I(kTag, "walk dry run %s", dry ? "on" : "off");
    } else if (std::strncmp(line, "scan ", 5) == 0) {
        const bool off = std::strcmp(line + 5, "off") == 0;
        menu_picture::set_test_paused(off);
        NXLOG_I(kTag, "scan %s", off ? "paused" : "running");
    } else if (int on = 0; std::sscanf(line, "nohandy %d", &on) == 1) {
        touch_map::set_test_no_handy(on != 0);
        NXLOG_I(kTag, "no handy row %s", on ? "on" : "off");
    } else if (unsigned rec = 0, wid = 0; std::sscanf(line, "tables %u %u", &rec, &wid) == 2) {
        touch_map::set_test_tables(rec, wid);
        NXLOG_I(kTag, "prompt tables %u records, %u widgets", rec, wid);
    } else if (std::strncmp(line, "bag ", 4) == 0) {
        bag(line);
    } else if (std::strcmp(line, "screen") == 0) {
        screen();
    } else if (std::strncmp(line, "mark ", 5) == 0) {
        NXLOG_I(kTag, "mark %s", line + 5);
        log_flush();
    } else if (std::strcmp(line, "player") == 0) {
        player();
    } else if (std::strncmp(line, "vpad ", 5) == 0) {
        NXLOG_I(kTag, "vpad %s: %s", line + 5, play::vpad_command(line + 5) ? "ok" : "failed");
    } else if (std::strcmp(line, "touch") == 0) {
        const play::InputDevices d = host->input_devices();
        char out[96];
        touch_status(out, sizeof out);
        NXLOG_I(kTag, "touch: mode %s setting %s pads %u touch %d epoch %u %s", touch_mode::name(touch_mode::now()),
                touch_mode::name(touch_mode::setting()), static_cast<unsigned>(d.pads), d.touch ? 1 : 0, static_cast<unsigned>(d.epoch), out);
    } else if (std::strcmp(line, "m2 where") == 0) {
        char out[2048];
        touch_controls::where_line(out, sizeof out);
        for (const char* l = out; *l;) {
            const char* e = std::strchr(l, '\n');
            NXLOG_I(kTag, "m2: %.*s", static_cast<int>(e ? e - l : std::strlen(l)), l);
            l = e ? e + 1 : l + std::strlen(l);
        }
    } else if (std::strcmp(line, "creatures") == 0) {
        char out[2048];
        creatures_lines(out, sizeof out);
        int n = 0;
        for (const char* l = out; *l; ++n) {
            const char* e = std::strchr(l, '\n');
            NXLOG_I(kTag, "creature: %.*s", static_cast<int>(e ? e - l : std::strlen(l)), l);
            l = e ? e + 1 : l + std::strlen(l);
        }
        NXLOG_I(kTag, "creatures: %d", n);
    } else if (int lock = 0; std::sscanf(line, "inputlock %d", &lock) == 1) {
        const uint64_t pl = aim::player();
        const bool ok = pl && guest::ok(pl + layout::kInputLock, 1);
        if (ok) {
            const uint8_t b = guest::rd<uint8_t>(pl + layout::kInputLock);
            guest::wr<uint8_t>(pl + layout::kInputLock, static_cast<uint8_t>(lock ? b | layout::kInputLockBit : b & ~layout::kInputLockBit));
        }
        NXLOG_I(kTag, "inputlock %d: %s", lock, ok ? "set" : "no player");
    } else if (std::sscanf(line, "mode %31s", name) == 1) {
        NXLOG_I(kTag, "mode %s: %s", name, settings::set_str(settings::Key::TouchMode, name) ? "saved" : "refused");
    } else {
        NXLOG_W(kTag, "unknown command '%s'", line);
    }
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    tt::set_line_handler(&on_line, in.host);
}

void remove() { tt::set_line_handler(nullptr, nullptr); }

}  // namespace

const Feature kTouchProbeFeature = {.name = "touch_probe", .install = &install, .remove = &remove};

}  // namespace nxrt::games::pkp
