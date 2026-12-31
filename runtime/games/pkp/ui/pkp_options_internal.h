// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options (pkp_options.cpp and the files it is split into): what a row is, the row lists each tab shows, and the functions one of
// those files calls in another. Internal to those files.
//   pkp_options.cpp        the tabs, the slot state machine and the hooks into the game's Settings screen
//   pkp_options_model.h    what a tab is to the screen (TabModel); pkp_options_model.cpp: StaticTab, the tabs of Row tables
//   pkp_options_capture.h  the key capture of capture rows (the Mouse Mode Key)
//   pkp_options_rows.cpp   the rows of the PC settings tabs (Sound, Display, ... Controller) and of the Gameplay tab
//   pkp_options_mods.cpp   the tabs with pages: Gameplay, Inventory, Cheats, Achievements
//   pkp_options_time.cpp   the Time and Events tabs: their rows, the event list and the game clock
//   pkp_options_items.cpp  the item rows of the Inventory tab: the item editor's screen (pkp_item_edit.h)
//   pkp_options_icons.cpp  the icons of our tabs in the tab bar
//   pkp_options_ids.cpp    the option ids our slots use and their records (where the builds differ)
#pragma once
#include <cstddef>
#include <cstdint>

#include "core/pkp_game_version.h"
#include "core/pkp_settings.h"
#include "core/pkp_settings_table.h"
#include "nxrt/abi.h"
#include "play_types.h"
#include "ui/pkp_options_capture.h"

namespace nxrt::games::pkp {
class HookSet;
}

namespace nxrt::games::pkp::options_detail {

using S = play::Settings;

constexpr const char* kTag = "pkp";
constexpr int kSlots = 14;                    // option ids the tabs share (ids::kFirst on)
constexpr int kDirtySlot = kSlots - 1;        // never shown: its saved value differs from its cur while another tab holds changes (the game's own dirty scan sees only the vector)
constexpr int kMaxEvents = 256;               // the Event row is a slider: at most 256 positions

struct Row {
    const char* label;
    const char* desc;
    const char* names[4];                 // a choice row: its values
    uint8_t choices;                      // 2..4; 0 = a slider
    uint8_t lo, hi;                       // a slider's range (positions, step 1)
    const char* fmt;                      // a slider's text: fmt of base + position * step ...
    double base, step;
    const char* const* list;              // ... or list[position - lo]
    const char* zero;                     // ... and this at position lo, when set
    const char* (*text)(int, char*, size_t);   // ... or this
    int (*max)();                         // a slider whose last position is known at run time
    int (*get)(const S&);                 // a row of a play-mode setting: its position from S, and S changed to a position
    void (*set)(S&, int);
    bool restart, live;                   // restart: "Applies after a restart." in the description; live: previewed while it moves
    // A row of a [pkp] key instead (key_row below; get and set are null): Bool is Off/On, Int and Double are positions from the key's lo
    // in steps of `unit`. The screen saves it with settings::set_* when it commits (pkp_options.cpp).
    settings::Key key = settings::Key::Count;
    double unit = 0;
    CaptureClient* capture = nullptr;     // a capture row (capture_row below): moving it captures a key for this client
    bool (*shown)() = nullptr;            // null: always on its tab; else asked when the tab is made and at every open (when(), below)
    uint8_t (*choices_now)() = nullptr;   // a choice row whose count depends on the machine: the first choices_now() of its names (with_choices, below)
};

// clang-format off
// A row only on machines where it can apply (a window mode on a phone cannot): the tab leaves it out when shown() is false.
constexpr Row when(Row r, bool (*shown)()) { r.shown = shown; return r; }
// A choice row that offers only its first n() names on this machine (asked whenever the row is shown).
constexpr Row with_choices(Row r, uint8_t (*n)()) { r.choices_now = n; return r; }
constexpr Row choice(const char* label, const char* desc, const char* const (&n)[4], uint8_t count, int (*get)(const S&), void (*set)(S&, int), bool restart = false) {
    return Row{label, desc, {n[0], n[1], n[2], n[3]}, count, 0, 0, nullptr, 0, 0, nullptr, nullptr, nullptr, nullptr, get, set, restart, false};
}
constexpr Row number(const char* label, const char* desc, uint8_t lo, uint8_t hi, const char* fmt, double base, double step, int (*get)(const S&), void (*set)(S&, int), bool live = false) {
    return Row{label, desc, {}, 0, lo, hi, fmt, base, step, nullptr, nullptr, nullptr, nullptr, get, set, false, live};
}
constexpr Row autonum(const char* label, const char* desc, uint8_t hi, const char* fmt, double base, double step, int (*get)(const S&), void (*set)(S&, int), bool restart = false) {
    return Row{label, desc, {}, 0, 0, hi, fmt, base, step, nullptr, "Auto", nullptr, nullptr, get, set, restart, false};
}
constexpr Row names(const char* label, const char* desc, const char* const* list, uint8_t count, int (*get)(const S&), void (*set)(S&, int), bool restart = false) {
    return Row{label, desc, {}, 0, 0, static_cast<uint8_t>(count - 1), nullptr, 0, 0, list, nullptr, nullptr, nullptr, get, set, restart, false};
}
constexpr Row dynamic(const char* label, const char* desc, const char* (*text)(int, char*, size_t), int (*max)(), int (*get)(const S&), void (*set)(S&, int), bool restart = false) {
    return Row{label, desc, {}, 0, 0, 0, nullptr, 0, 0, nullptr, nullptr, text, max, get, set, restart, false};
}
// A capture row: a slider over 0..2 * capture::kMid that sits in the middle (pkp_options_capture.h); its text is the client's key. The key is
// saved by the client when it is captured; the row's own value means nothing (its set does nothing).
constexpr Row capture_row(const char* label, const char* desc, CaptureClient& client) {
    Row r{label, desc, {}, 0, 0, 2 * capture::kMid, nullptr, 0, 0, nullptr, nullptr, nullptr, nullptr,
          [](const S&) { return capture::kMid; }, [](S&, int) {}, false, false};
    r.capture = &client;
    return r;
}
// clang-format on

constexpr const char* kOffOn[4] = {"Off", "On"};

// A row of a [pkp] key (Row::key): its kind, range and restart marker come from the key's Spec (pkp_settings_table.h). Bool keys are an
// Off/On choice. Int and Double keys are a slider over the key's whole range, one position per `unit` (at most 255 positions); its text is
// fmt of value * scale, and `zero` at the key's lowest value when set. An Applies::AtStart key carries the restart marker; a Live key is in
// force as soon as the screen commits (features read it again every frame). String keys take the overload below. Used in constexpr
// row tables, so a key that does not fit fails to compile.
constexpr Row key_row(const char* label, const char* desc, settings::Key k, double unit = 1, const char* fmt = nullptr, double scale = 1, const char* zero = nullptr) {
    const settings::Spec& sp = settings::table::at(k);
    Row r{label, desc, {}, 0, 0, 0, nullptr, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, sp.applies == settings::Applies::AtStart, false};
    r.key = k;
    if (sp.type == settings::Type::Bool) {
        r.names[0] = kOffOn[0];
        r.names[1] = kOffOn[1];
        r.choices = 2;
        return r;
    }
    if (sp.type == settings::Type::String || !(sp.lo < sp.hi) || !(unit > 0) || !fmt) throw "key_row: an Int or Double key with a range, a unit and a format";
    const double positions = (sp.hi - sp.lo) / unit;
    if (positions > 255) throw "key_row: more than 255 positions";
    r.hi = static_cast<uint8_t>(positions + 0.5);
    r.unit = unit;
    r.fmt = fmt;
    r.base = sp.lo * scale;
    r.step = unit * scale;
    r.zero = zero;
    return r;
}

// A row of a String [pkp] key with 2 to 4 choices: position i is the i-th token of the Spec's `choices`, shown as names[i] (the
// names count must equal the token count). The restart marker as above.
constexpr Row key_row(const char* label, const char* desc, settings::Key k, const char* const (&names)[4]) {
    const settings::Spec& sp = settings::table::at(k);
    if (sp.type != settings::Type::String) throw "key_row: names are for a String key";
    int tokens = 0;
    for (const char* c = sp.choices; *c; ++c)
        if (*c != ' ' && (c == sp.choices || c[-1] == ' ')) ++tokens;
    uint8_t n = 0;
    while (n < 4 && names[n]) ++n;
    if (n < 2 || tokens != n) throw "key_row: one name per choice of the key, 2 to 4";
    Row r{label, desc, {names[0], names[1], names[2], names[3]}, n, 0, 0, nullptr, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
          sp.applies == settings::Applies::AtStart, false};
    r.key = k;
    return r;
}

// An Int key's row whose positions have names: one per position of its range.
template <size_t N>
constexpr Row with_list(Row r, const char* const (&names)[N]) {
    if (N != static_cast<size_t>(r.hi) + 1) throw "with_list: one name per position";
    r.list = names;
    return r;
}

// The rows of one tab.
struct RowList {
    const Row* rows;
    int count;
};
template <size_t N>
constexpr RowList rows_of(const Row (&r)[N]) {
    static_assert(N <= kDirtySlot, "a tab has one slot per row and one slot is the dirty marker");
    return RowList{r, static_cast<int>(N)};
}

// ---- pkp_options_rows.cpp ----
extern const RowList kSoundRows, kDisplayRows, kPerformanceRows, kGraphicsRows, kPictureRows, kMouseRows, kControllerRows, kGameplayRows,
    kInventoryRows, kLooksRows, kWorldRows, kSaveCheatsRows;
void refresh_audio_devices();                 // the Output Device row's list, read again when the screen opens
void keep_open_resolution();                  // a phone's Resolution row: its entries hold the value the screen opens with

// ---- pkp_options_time.cpp (its tabs: pkp_options_model.h) ----
int hook_clock_text(::Ctx* c, uint64_t, void*);   // [tweaks] clock_format in the game's time-of-day text

// ---- pkp_options.cpp ----
// The pane behind slot `slot` of a layout handler (a widget's [+0x68], a tab cell's +0x30): the game's own walk (see 0xa7abe0). 0 if
// there is none.
uint64_t slot_pane(::Ctx* c, uint64_t handler, uint32_t slot);

// ---- pkp_options_ids.cpp ----
namespace ids {
// The first of our kSlots option ids, 0x34..0x41: the game's rows go up to 0x2c and the screen's walk ends at 0x33.
constexpr uint8_t kFirst = 0x34;
// At every open: the record of each slot (kSlots pointers), or nullptr when the option table is not there. Our records, served
// through the table's lookup. Also counts the game's rows per group, and logs which ids the slots are.
uint8_t** records(::Ctx* c, uint64_t base);
int game_rows(uint8_t group);                 // the game's rows of a group in the table, as counted at the last open
void install(HookSet& hooks, uint64_t base);  // the screen's walks and id tests reach our ids
void restore();                               // the table's own lookup back
}  // namespace ids

// ---- pkp_options_icons.cpp ----
namespace icons {
constexpr int kTabs = 12;                     // our tabs, each with its own icon (tools/settings_tab_icons.py)
// Once per build of the extended tab bar, before set_cell: finds the atlas of the game's tab icons and paints our tabs' icons into a part
// of it nothing uses, unless that texture has them already. False when the atlas is not the one the icons were placed for.
bool prepare(::Ctx* c, uint64_t base, uint64_t scratch, uint64_t sp);
// A cell of a tab of ours with icon `index` (its place in pkp_options.cpp's kOurTabs; holder = the cell + 0x30): its two icon panes show
// that tab's icon, or the Game tab's when prepare said false.
void set_cell(::Ctx* c, uint64_t base, uint64_t holder, int index, bool painted, uint64_t sp);
// The atlas gets its own texels back (the feature's remove).
void restore();
}  // namespace icons

}  // namespace nxrt::games::pkp::options_detail
