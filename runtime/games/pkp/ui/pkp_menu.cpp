// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the mouse in the game's menus (pkp_menu.h). Offsets in `main` of the 2.0.1 update, found in IDA (work/re/menus.md).
//
// The game's UI is KTGL screen layouts: a layout object holds its panes in a list, each pane has a name, a size and a world matrix in a
// 1920x1080 canvas (origin at the centre, y up). The game itself never hit-tests them for its menus (the engine's script call
// kids::placeable::screenlayout::DoPaneHitTest exists, 0x2611d00, and is where the pane geometry below comes from), and its menus move a
// cursor part (0000_parts_cursor_finger_s, 0250_parts_talk_cursor, 0000_parts_cursor_triangle ...) next to the selected entry when the
// d-pad moves the selection. So, once a frame while a menu is up (play mode's menu context: the camera's input is not running):
//   * every layout in use in the UI manager's pools ([0x35aebf8] +0x84808 / +0x8c858, see kPoolA; placeable +40 -> +16 =
//     the layout) is walked and each visible pane's screen rectangle computed;
//   * the entry under the pointer is the smallest visible "item" pane (a button, list cell, choice, tab ... by its name) containing it;
//   * the selected entry is the item pane nearest to the game's cursor pane (a pane named "...cursor...");
//   * mapped entries use the game's direct selector so the normal highlight jumps to the hovered entry; unmapped entries retain the
//     directional cursor walk. A left click activates only after the mapped selection is confirmed; prompt clicks use the button shown by
//     the prompt or its key-guide client. Right click (B) and the wheel (d-pad up / down) are menu-context bindings (pkp_game.cpp).
// The hover and the selection still feed the log, the status line, the wheel over a slider and the in-game menu detection;
// [pkp] menu_log = 2 lists the panes of the layouts on screen.
//
// Files: pkp_menu_scan.cpp (the layouts and their visible panes), pkp_menu_draw.cpp (the drawn set, from the pane draws), pkp_menu_pick.cpp
// (the cursor and the selection), pkp_menu_in_game.cpp (menus over play), on the state of pkp_menu_internal.h. This file installs the hooks,
// runs the frame and routes the clicks.
#include "ui/pkp_menu.h"
#include "ui/pkp_menu_internal.h"
#include "ui/pkp_key_guide.h"
#include "ui/pkp_menu_walk.h"
#include "core/pkp_settings.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_touch_map.h"
#include "ui/pkp_select.h"
#include "ui/pkp_wheel_touch.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>

#include "nxrt/hooks.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::menu_detail {

State& st() {
    static State s;
    return s;
}

}  // namespace nxrt::games::pkp::menu_detail

namespace nxrt::games::pkp {

using namespace menu_detail;

namespace {

bool same_target(const select::Target& a, const select::Target& b) {
    return a.family == b.family && a.screen == b.screen && a.selector == b.selector && a.index == b.index;
}

void stop_direct_selection(State& s) {
    select::cancel(s.pointer_select_ticket);
    s.pointer_select_ticket = 0;
    s.pointer_select_active = false;
    s.pointer_activate = play::Act::None;
}

void stop_pointer_tab(State& s) {
    s.pointer_tab_active = false;
    s.pointer_tab_target = s.pointer_tab_index = -1;
    s.pointer_tab_started = s.pointer_tab_last = s.pointer_tab_progress = {};
}

play::Act pointer_tab_frame(State& s) {
    using namespace std::chrono;
    const touch_map::Snapshot snap = touch_map::snapshot();
    if (snap.top.kind != screens::Kind::Dex || snap.list_kind != select::List::DexPage || snap.list.selected < 0 ||
        s.pointer_tab_target < 0 || s.pointer_tab_target >= snap.list.count) {
        NXLOG_I(kTag, "menu: tab click stopped; the Pokedex entry tabs are no longer available");
        stop_pointer_tab(s);
        return play::Act::None;
    }
    if (snap.list.selected == s.pointer_tab_target) {
        stop_pointer_tab(s);
        return play::Act::None;
    }
    const auto now = steady_clock::now();
    if (now - s.pointer_tab_started >= milliseconds(2000)) {
        NXLOG_I(kTag, "menu: tab click stopped after 2000 ms; target %d, selected %d", s.pointer_tab_target, snap.list.selected);
        stop_pointer_tab(s);
        return play::Act::None;
    }
    if (snap.list.selected != s.pointer_tab_index) {
        s.pointer_tab_index = snap.list.selected;
        s.pointer_tab_progress = now;
    } else if (now - s.pointer_tab_progress >= milliseconds(750)) {
        NXLOG_I(kTag, "menu: tab click made no progress for 750 ms; target %d, selected %d", s.pointer_tab_target, snap.list.selected);
        stop_pointer_tab(s);
        return play::Act::None;
    }
    if (s.pointer_tab_last != steady_clock::time_point{} && now - s.pointer_tab_last < milliseconds(160)) return play::Act::None;
    s.pointer_tab_last = now;
    return snap.list.selected < s.pointer_tab_target ? play::Act::BtnR : play::Act::BtnL;
}

play::Act start_pointer_tab(State& s, int target) {
    stop_direct_selection(s);
    menu_walk::stop_pointer();
    const touch_map::Snapshot snap = touch_map::snapshot();
    if (snap.top.kind != screens::Kind::Dex || snap.list_kind != select::List::DexPage || snap.list.selected < 0 ||
        target < 0 || target >= snap.list.count) {
        NXLOG_I(kTag, "menu: Pokedex entry tab click refused; target %d, selected %d, count %d", target, snap.list.selected, snap.list.count);
        stop_pointer_tab(s);
        return play::Act::None;
    }
    if (snap.list.selected == target) {
        stop_pointer_tab(s);
        return play::Act::None;
    }
    const auto now = std::chrono::steady_clock::now();
    s.pointer_tab_active = true;
    s.pointer_tab_target = target;
    s.pointer_tab_index = snap.list.selected;
    s.pointer_tab_started = s.pointer_tab_progress = now;
    s.pointer_tab_last = {};
    return pointer_tab_frame(s);
}

play::Act direct_selection_frame(State& s, const select::Target& target, bool hover, play::Act activate) {
    const bool target_changed = s.pointer_select_active && !same_target(s.pointer_select_target, target);
    if (!s.pointer_select_active || target_changed) {
        if (!s.pointer_select_active && !hover && activate == play::Act::None) return play::Act::None;
        stop_direct_selection(s);
        s.pointer_select_target = target;
        s.pointer_select_active = true;
        s.pointer_select_ticket = select::request(target);
    }
    if (activate != play::Act::None) s.pointer_activate = activate;
    if (s.pointer_select_ticket) {
        const select::Result result = select::poll(s.pointer_select_ticket);
        if (result == select::Result::Pending) return play::Act::None;
        s.pointer_select_ticket = 0;
        if (result == select::Result::Refused) {
            NXLOG_I(kTag, "menu: direct selection refused for %s entry %d; nothing pressed", select::family_name(target.family), target.index);
            stop_direct_selection(s);
            return play::Act::None;
        }
    }
    if (s.pointer_activate == play::Act::None) return play::Act::None;
    const play::Act result = s.pointer_activate;
    s.pointer_activate = play::Act::None;
    s.pointer_select_active = false;
    return result;
}

void install(const FeatureInstall& in) {
    State& s = st();
    s.base = in.base;
    s.enabled = settings::get_bool(settings::Key::MenuMouse);
    s.log_level = static_cast<int>(settings::get_int(settings::Key::MenuLog));
    s.ig_enabled = settings::get_bool(settings::Key::MenuInGame);     // on: drawn-layout detection confirmed with the bag (p5m)
    s.ig_ignore.clear();
    {   // "id/sub id/sub ..." (the ids the "in-game menu up" log line prints)
        const std::string list = settings::get_str(settings::Key::MenuInGameIgnore);
        unsigned id = 0, sub = 0;
        int used = 0;
        for (const char* q = list.c_str(); *q;) {
            if (std::sscanf(q, " %u/%u%n", &id, &sub, &used) == 2 && used > 0) {
                s.ig_ignore.insert(static_cast<uint64_t>(id) << 32 | sub);
                q += used;
            } else {
                ++q;
            }
        }
    }
    s.key_guides.clear();
    {   // "id=act ..." (act names as in the [switch] section: btn_minus, btn_plus, btn_x ...). 881468973 = the title's "(-) Settings" guide
        // (p5m: 'Win_000_btn_key_guide_0' at 1722,1003..1920,1075; gameplay's HUD guides use the layout too, see key_guide_drawn); "" turns them off
        const std::string list = settings::get_str(settings::Key::MenuKeyGuides);
        char name[32];
        unsigned id = 0;
        int used = 0;
        for (const char* q = list.c_str(); *q;) {
            play::Act a;
            if (std::sscanf(q, " %u=%31[A-Za-z0-9_]%n", &id, name, &used) == 2 && used > 0) {
                if (play::parse_act(name, &a)) s.key_guides[id] = a;
                else NXLOG_W(kTag, "menu_key_guides: unknown action '%s'", name);
                q += used;
            } else {
                ++q;
            }
        }
    }
    for (const DrawSite& d : kDrawSites)
        in.hooks.add_mid(in.base + d.off, &hook_pane_draw, reinterpret_cast<void*>(static_cast<uintptr_t>(d.reg)));
    s.top_screen = 0;
    s.top_kind = -1;
    s.installed = true;
    NXLOG_I(kTag, "menu mouse %s (hover moves the selection, left click activates the highlighted entry; [pkp] menu_log %d; 3 = the layout chain once a second)",
            s.enabled ? "on" : "off", s.log_level);
}

// The game thread: player 1's top screen, in every touch mode; a change is a screen change for the scans and the kept picture.
void game_frame(::Ctx*) {
    State& s = st();
    const screens::Top top = screens::top(s.base, 0);
    if (top.screen == s.top_screen && static_cast<int>(top.kind) == s.top_kind) return;
    s.top_screen = top.screen;
    s.top_kind = static_cast<int>(top.kind);
    menu_picture::screen_changed();
    NXLOG_D(kTag, "menu: top screen changed: %s", screens::kind_name(top.kind));
}

void remove() {   // the registry has removed the pane draw hooks
    st().installed = false;
    st().ig_up = false;
}

void status_text(char* buf, size_t n) {
    const State& s = st();
    std::snprintf(buf, n, " menu_layouts=%u menu_panes=%u menu_entries=%u hover='%s' selected='%s' clicks=%u in_game_menu=%d (%u/%u) in_game_opens=%u",
                  s.n_layouts.load(), s.n_panes.load(), s.n_items.load(), s.hover_name, s.focus_name, s.n_clicks.load(),
                  s.ig_up ? 1 : 0, s.ig_lay_id, s.ig_lay_sub, s.n_ig_opens.load());
}

}  // namespace

const Feature kMenuFeature = {.name = "menu", .install = &install, .remove = &remove, .game_frame = &game_frame, .status_text = &status_text};

play::Act menu_frame_action(bool menu_up, const play::mm::Geometry& g, play::MenuInput* out) {
    *out = {};
    State& s = st();
    const bool menu_opening = !s.was_up;
    play::mm::Pointer& ptr = play::mm::pointer();
    const play::mm::Snapshot snap = ptr.begin_frame(menu_up, g);
    if (touch_mode::now() == touch_mode::Mode::Off && snap.active && ptr.enabled()) menu_picture::keep(true);
    // the kept picture's own scan (rate-limited, keep on); when it ran, the pointer below uses its s.panes: same frame, same guest state
    const bool scanned = touch_scan();
    s.active = false;
    if (s.log_level >= 3) {
        static uint32_t n = 0;
        if (++n % 600 == 0) NXLOG_I(kTag, "menu: frame menu_up %d active %d inside %d shown %d", menu_up ? 1 : 0, snap.active ? 1 : 0, snap.inside ? 1 : 0, snap.shown ? 1 : 0);
    }
    if (!s.installed || !s.enabled || !snap.active) {
        stop_direct_selection(s);
        stop_pointer_tab(s);
        wheel_touch::mouse_stop();
        menu_walk::stop_pointer();
        if (s.was_up && log_ok(true)) NXLOG_I(kTag, "menu: closed");
        s.was_up = false;
        s.panes.clear();
        s.hovered = s.focused = s.cursor = s.slider = -1;
        return play::Act::None;
    }
    s.active = true;
    const touch_map::Snapshot game = touch_map::snapshot();
    if (game.top.cls == layout::kClsWheel) {
        const float wx = (snap.nx + 1.f) * 0.5f * kCanvasW;
        const float wy = (1.f - snap.ny) * 0.5f * kCanvasH;
        const bool click = snap.click && !snap.click_touch;
        wheel_touch::mouse_frame(menu_picture::picture().panes, wx, wy, snap.shown, click, &out->stick_x, &out->stick_y, &out->press);
        if (click) ptr.click_used();
        s.was_up = true;
        return play::Act::None;
    }
    wheel_touch::mouse_stop();
    if (!scanned) {
        s.pages.clear();
        scan();
    }
    // the UI plane: the game keeps its menus and HUD 16:9 and centred on wider shapes (p5l at 21:9: the whole-picture mapping hit one slot left)
    const float px = (snap.nx + 1.f) * 0.5f * kCanvasW, py = (1.f - snap.ny) * 0.5f * kCanvasH;
    pick(px, py, snap.inside && snap.shown);
    s.frame_scanned = true;
    s.frame_present = (s.cursor >= 0 && s.focused >= 0) || key_guide_drawn(s);
    log_layouts();
    s.was_up = true;
    {   // which rule found the selection (pick_extend), once per change: the proof for menus outside play
        const Pane* c = s.cursor >= 0 ? &s.panes[s.cursor] : nullptr;
        const Pane* f = s.focused >= 0 ? &s.panes[s.focused] : nullptr;
        const uint64_t sig = c && f ? (static_cast<uint64_t>(s.mode) << 62) ^ (static_cast<uint64_t>(c->lay_id) << 32) ^ f->lay_id ^
                                          (static_cast<uint64_t>(s.group.size()) << 48)
                                    : 0;
        if (sig != s.mode_sig && c && f && log_ok(true)) {
            static const char* const kMode[] = {"cursor", "list entry holding the cursor's part", "sibling button layouts"};
            NXLOG_I(kTag, "menu: selection by %s: cursor '%s' (layout %u/%u) on '%s' (layout %u/%u), %zu sibling entries", kMode[s.mode], c->name,
                    c->lay_id, c->lay_sub, f->name, f->lay_id, f->lay_sub, s.group.size());
        }
        s.mode_sig = sig;
    }

    const Pane* hov = s.hovered >= 0 ? &s.panes[s.hovered] : nullptr;
    const Pane* foc = s.focused >= 0 ? &s.panes[s.focused] : nullptr;
    if (!snap.shown) menu_walk::stop_pointer();
    const uint64_t hov_ptr = hov ? hov->ptr : 0, foc_ptr = foc ? foc->ptr : 0;
    if (hov_ptr != s.last_hover) {
        std::snprintf(s.hover_name, sizeof s.hover_name, "%s", hov ? hov->name : "");
        if (log_ok()) {
            if (hov) NXLOG_I(kTag, "menu: hover '%s' (layout %u/%u, drawn rect %.0f,%.0f..%.0f,%.0f) at %.0f,%.0f; selected '%s'", hov->name, hov->lay_id,
                             hov->lay_sub, hov->x0, hov->y0, hov->x1, hov->y1, px, py, foc ? foc->name : "");
            else NXLOG_I(kTag, "menu: hover nothing at %.0f,%.0f", px, py);
        }
        s.last_hover = hov_ptr;
    }
    if (foc_ptr != s.last_focus) {
        std::snprintf(s.focus_name, sizeof s.focus_name, "%s", foc ? foc->name : "");
        if (foc && log_ok()) NXLOG_I(kTag, "menu: selected '%s' (cursor '%s')", foc->name, s.cursor >= 0 ? s.panes[s.cursor].name : "");
        s.last_focus = foc_ptr;
    }

    const touch_map::Where pointer_hit = snap.inside && snap.shown
                                             ? touch_map::at((snap.nx + 1.f) * 0.5f, (1.f - snap.ny) * 0.5f, 16.f / 9.f)
                                             : touch_map::Where{};
    if (s.pointer_tab_active && !snap.click) return pointer_tab_frame(s);

    if (snap.click) {
        ptr.click_used();
        // in a touch mode the touch feature handles the finger's emulated click; in Off it is the menu pointer's click
        if (snap.click_touch && touch_mode::now() != touch_mode::Mode::Off) {
            stop_pointer_tab(s);
            return play::Act::None;
        }
        ++s.n_clicks;
        const touch_map::Where& hit = pointer_hit;
        if (hit.hit == touch_map::Hit::Prompt && hit.pane) {
            const auto& picture_panes = menu_picture::picture().panes;
            const auto prompt = std::find_if(picture_panes.begin(), picture_panes.end(), [&](const Pane& pane) { return pane.ptr == hit.pane; });
            if (prompt != picture_panes.end() && prompt->contains(px, py)) {
                stop_direct_selection(s);
                stop_pointer_tab(s);
                menu_walk::stop_pointer();
                play::Act act = play::Act::None;
                const char* note = "";
                if (key_guide::click(hit.layout, &act, &note)) {
                    if (log_ok(true)) NXLOG_I(kTag, "menu: click on %s", note);
                    return act;
                }
                if (hit.act != play::Act::None) {
                    if (log_ok(true)) NXLOG_I(kTag, "menu: click on prompt '%s' -> %s", prompt->name, play::act_info(hit.act).name);
                    return hit.act;
                }
                if (log_ok(true)) NXLOG_I(kTag, "menu: click on prompt '%s' with no mapped action; nothing pressed", prompt->name);
                return play::Act::None;
            }
        }
        if (snap.inside && snap.shown && !s.key_guides.empty()) {
            for (const Pane& p : s.panes) {
                if (!p.item || !p.contains(px, py)) continue;
                // our own key guide entries (the title's Quit Game, the bag's Hold to Sort, the crafting screen's Search) are other instances of the
                // same key guide layout: the instance a client last filled takes the click while the client still shows it (pkp_key_guide.h)
                if (p.lay >= 0 && p.lay < static_cast<int>(s.layouts.size())) {
                    play::Act act = play::Act::None;
                    const char* note = "";
                    if (key_guide::click(s.layouts[p.lay].ptr, &act, &note)) {
                        if (log_ok(true)) NXLOG_I(kTag, "menu: click on %s", note);
                        stop_direct_selection(s);
                        stop_pointer_tab(s);
                        menu_walk::stop_pointer();
                        return act;
                    }
                }
                const auto it = s.key_guides.find(p.lay_id);
                if (it == s.key_guides.end()) continue;
                if (log_ok(true)) NXLOG_I(kTag, "menu: click on key guide '%s' (layout %u/%u) -> %s", p.name, p.lay_id, p.lay_sub, play::act_info(it->second).name);
                stop_direct_selection(s);
                stop_pointer_tab(s);
                menu_walk::stop_pointer();
                return it->second;
            }
        }
        if (hit.hit == touch_map::Hit::PageButton) {
            if (hit.box_page != 0) {
                const int target = hit.box_page == 1 ? 0 : layout::kBoxPageSlots;
                stop_pointer_tab(s);
                menu_walk::stop_pointer();
                return direct_selection_frame(s, {select::Family::Selector, screens::Kind::Bag, 0, target}, false, hit.act);
            }
            stop_direct_selection(s);
            stop_pointer_tab(s);
            menu_walk::stop_pointer();
            return hit.act;
        }
        if (snap.inside && snap.shown) {
            if (hit.hit == touch_map::Hit::Entry) {
                if (hit.target.screen == screens::Kind::Dex && hit.target.selector == 2)
                    return start_pointer_tab(s, hit.target.index);
                if (hit.target.screen == screens::Kind::Dex && hit.target.selector == 1) {
                    stop_pointer_tab(s);
                    return direct_selection_frame(s, hit.target, true, play::Act::None);
                }
                stop_pointer_tab(s);
                menu_walk::stop_pointer();
                return direct_selection_frame(s, hit.target, false, play::Act::BtnA);
            }
        }
        stop_direct_selection(s);
        stop_pointer_tab(s);
        const Pane* target = snap.inside && snap.shown && s.hovered >= 0 ? &s.panes[s.hovered] : nullptr;
        if (!target && log_ok(true)) NXLOG_I(kTag, "menu: click on no navigable entry; nothing pressed");
        return menu_walk::pointer_frame(s.panes, s.layouts, target ? target->ptr : 0, false, true);
    }
    if (!snap.shown) {
        stop_direct_selection(s);
        stop_pointer_tab(s);
        menu_walk::stop_pointer();
        return play::Act::None;
    }
    const Pane* target = snap.inside && s.hovered >= 0 ? &s.panes[s.hovered] : nullptr;
    const bool hover = touch_mode::now() == touch_mode::Mode::Off && (snap.hover || menu_opening);
    if (snap.inside && snap.shown) {
        const touch_map::Where& hit = pointer_hit;
        if (hit.hit == touch_map::Hit::Entry) {
            if (hit.target.screen == screens::Kind::Dex && hit.target.selector == 2) {
                stop_direct_selection(s);
                menu_walk::stop_pointer();
                return play::Act::None;
            }
            stop_pointer_tab(s);
            menu_walk::stop_pointer();
            return direct_selection_frame(s, hit.target, hover, play::Act::None);
        }
    }
    stop_direct_selection(s);
    stop_pointer_tab(s);
    return menu_walk::pointer_frame(s.panes, s.layouts, target ? target->ptr : 0, hover, false);
}

void menu_frame(bool menu_up, const play::mm::Geometry& g, play::MenuInput* out) {
    if (!out) return;
    const play::Act press = menu_frame_action(menu_up, g, out);
    if (press != play::Act::None) out->press = press;
}

bool menu_over_value() { return st().active && st().slider >= 0; }

bool menu_active() { return st().active; }



}  // namespace nxrt::games::pkp
