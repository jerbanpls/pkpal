// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, StaticTab (pkp_options_model.h): the constexpr Row tables as tabs. A row's value is a play-mode setting (Row::get,
// Row::set; the changes of every tab reach play::apply_settings once, through Apply) or a [pkp] key (Row::key, saved with settings::set_*
// when the screen commits).
#include "ui/pkp_options_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>

#include "core/pkp_settings.h"
#include "nxrt/extras.h"
#include "nxrt/kernel.h"
#include "nxrt/qpc.h"
#include "play_game.h"

namespace nxrt::games::pkp::options_detail {
namespace {

int row_choices(const Row& r) { return r.choices && r.choices_now ? std::clamp<int>(r.choices_now(), 1, r.choices) : r.choices; }
int row_hi(const Row& r) { return r.choices ? row_choices(r) - 1 : r.max ? r.max() : r.hi; }

bool is_key_row(const Row& r) { return r.key != settings::Key::Count; }
int key_position(const Row& r, double v) { return static_cast<int>(std::lround((v - settings::spec(r.key).lo) / r.unit)); }

// A String key's choice tokens (key_row's String overload): the index of v, 0 when it is none of them; token(i): the i-th.
std::string_view token(const settings::Spec& sp, int i) {
    std::string_view rest = sp.choices;
    while (i-- > 0) {
        const size_t at = rest.find(' ');
        rest = at == std::string_view::npos ? std::string_view() : rest.substr(at + 1);
    }
    return rest.substr(0, rest.find(' '));
}
int choice_position(const Row& r, std::string_view v) {
    const settings::Spec& sp = settings::spec(r.key);
    for (int i = 0; i < r.choices; ++i)
        if (token(sp, i) == v) return i;
    return 0;
}

// The position of the value in force.
int row_get(const Row& r, const S& s) {
    if (!is_key_row(r)) return r.get(s);
    switch (settings::spec(r.key).type) {
        case settings::Type::Bool: return settings::get_bool(r.key) ? 1 : 0;
        case settings::Type::Int: return key_position(r, static_cast<double>(settings::get_int(r.key)));
        case settings::Type::Double: return key_position(r, settings::get_double(r.key));
        case settings::Type::String: return choice_position(r, settings::get_str(r.key));
    }
    return 0;
}

// A [pkp] row's position, saved: the game ini, and the getters at once.
void save_key(const Row& r, int pos) {
    const settings::Spec& sp = settings::spec(r.key);
    switch (sp.type) {
        case settings::Type::Bool: settings::set_bool(r.key, pos != 0); break;
        case settings::Type::Int: settings::set_int(r.key, std::llround(sp.lo + pos * r.unit)); break;
        case settings::Type::Double: settings::set_double(r.key, sp.lo + pos * r.unit); break;
        case settings::Type::String: settings::set_str(r.key, std::string(token(sp, pos))); break;
    }
}

}  // namespace

Shape StaticTab::shape(int i) const {
    const Row& r = rows_[i];
    const Use use = r.capture ? Use::Capture : r.live ? Use::Live : Use::Value;
    return Shape{static_cast<uint8_t>(row_choices(r)), r.lo, row_hi(r), use};
}

const char* StaticTab::value_text(int i, int pos, char* out, size_t n) const {
    const Row& r = rows_[i];
    if (r.choices) return r.names[std::clamp(pos, 0, row_choices(r) - 1)];
    if (r.capture) return capture::text(*r.capture, out, n);
    if (r.text) return r.text(pos, out, n);
    if (r.list) return r.list[std::clamp(pos - r.lo, 0, r.hi - r.lo)];
    if (r.zero && pos == r.lo) return r.zero;
    std::snprintf(out, n, r.fmt, r.base + pos * r.step);
    return out;
}

// The position of the default (the record's default value).
int StaticTab::def(int i) const {
    static const S defaults = play::default_settings();
    const Row& r = rows_[i];
    if (!is_key_row(r)) return r.get(defaults);
    const settings::Spec& sp = settings::spec(r.key);
    if (sp.type == settings::Type::String) return choice_position(r, sp.def_str);
    return sp.type == settings::Type::Bool ? (sp.def != 0 ? 1 : 0) : key_position(r, sp.def);
}

void StaticTab::open() {
    if (on_open_) on_open_();
    pick_rows();
    const S s = play::current_settings();
    for (int i = 0; i < count_; ++i) cur[i] = orig[i] = std::clamp(row_get(rows_[i], s), static_cast<int>(rows_[i].lo), row_hi(rows_[i]));
}

void StaticTab::commit(Apply& a) {
    for (int i = 0; i < count_; ++i) {
        if (cur[i] == orig[i]) continue;
        if (is_key_row(rows_[i])) {
            save_key(rows_[i], cur[i]);   // the game ini, now
        } else {
            rows_[i].set(a.s, cur[i]);
            a.changed = true;
        }
    }
}

// The live rows are the picture's (Row::live): a discard puts the picture in force back. A changed row whose set writes the setting itself
// (a phone's Resolution) is set to its start value for that; what the others write to `unused` is dropped.
void StaticTab::revert() {
    S unused = play::current_settings();
    for (int i = 0; i < count_; ++i)
        if (rows_[i].live && cur[i] != orig[i] && !is_key_row(rows_[i])) rows_[i].set(unused, orig[i]);
    TabModel::revert();
    if (std::any_of(rows_, rows_ + count_, [](const Row& r) { return r.live; })) {
        const S s = play::current_settings();
        extras::set_picture_live(s.extras.picture);
        extras::hdr_preview_levels(s.extras.hdr);
        extras::set_scene_scale_live(s.extras.upscale.scene_scale);
        extras::set_upscale_sharpness_live(static_cast<float>(s.extras.upscale.sharpness));
    }
}

// A live row moved: the picture with this tab's live changes so far, at once (nothing is saved). Only the live rows: another row's
// set may write the game ini directly (a phone's Upscaler row), which would then apply before the save and survive a discard. A live row
// back at its start value is set too, for one that writes the setting itself (a phone's Resolution), but into `unused`: s has the saved
// value as it is, which may lie between the row's steps.
void StaticTab::preview(int, int) {
    S s = play::current_settings(), unused = s;
    for (int i = 0; i < count_; ++i)
        if (rows_[i].live && !is_key_row(rows_[i])) rows_[i].set(cur[i] != orig[i] ? s : unused, cur[i]);
    extras::set_picture_live(s.extras.picture);
    extras::hdr_preview_levels(s.extras.hdr);
    extras::set_scene_scale_live(s.extras.upscale.scene_scale);   // a phone's Resolution row: the scene size follows at once
    extras::set_upscale_sharpness_live(static_cast<float>(s.extras.upscale.sharpness));   // a phone's Sharpness row: SGSR 2's sharpening follows at once
}

// ---- JoinedTab ----

void JoinedTab::push() {
    const int na = std::min(a_.count(), kDirtySlot), n = count();
    for (int i = 0; i < na; ++i) a_.cur[i] = cur[i], a_.orig[i] = orig[i];
    for (int i = na; i < n; ++i) b_.cur[i - na] = cur[i], b_.orig[i - na] = orig[i];
}

void JoinedTab::pull() {
    const int na = std::min(a_.count(), kDirtySlot), n = count();
    for (int i = 0; i < na; ++i) cur[i] = a_.cur[i], orig[i] = a_.orig[i];
    for (int i = na; i < n; ++i) cur[i] = b_.cur[i - na], orig[i] = b_.orig[i - na];
}

void JoinedTab::open() {
    a_.open();
    b_.open();
    pull();
}

void JoinedTab::enter() {
    push();
    a_.enter();
    b_.enter();
    pull();
}

void JoinedTab::commit(Apply& x) {
    push();
    a_.commit(x);
    b_.commit(x);
    pull();
}

void JoinedTab::accept() {
    push();
    a_.accept();
    b_.accept();
    pull();
}

void JoinedTab::revert() {
    push();
    a_.revert();
    b_.revert();
    pull();
}

void JoinedTab::preview(int i, int pos) {
    push();
    if (in_a(i)) a_.preview(i, pos);
    else b_.preview(i - a_.count(), pos);
    pull();
}

void JoinedTab::press(int i, int pos) {
    push();
    if (in_a(i)) a_.press(i, pos);
    else b_.press(i - a_.count(), pos);
    pull();
}

void JoinedTab::pick(int i, int pos) {
    push();
    if (in_a(i)) a_.pick(i, pos);
    else b_.pick(i - a_.count(), pos);
    pull();
}

// ---- PagedTab ----

void PagedTab::push() {
    for (int i = 1; i < count(); ++i) now().cur[i - 1] = cur[i], now().orig[i - 1] = orig[i];
}

void PagedTab::pull() {
    cur[0] = orig[0] = page_;
    for (int i = 1; i < count(); ++i) cur[i] = now().cur[i - 1], orig[i] = now().orig[i - 1];
}

void PagedTab::open() {
    page_ = 0;
    for (int p = 0; p < n_; ++p) pages_[p].model.open();
    now().enter();
    pull();
}

void PagedTab::enter() {
    push();
    now().enter();
    pull();
}

void PagedTab::commit(Apply& x) {
    push();
    for (int p = 0; p < n_; ++p) pages_[p].model.commit(x);
    pull();
}

void PagedTab::accept() {
    push();
    for (int p = 0; p < n_; ++p) pages_[p].model.accept();
    pull();
}

void PagedTab::revert() {
    push();
    for (int p = 0; p < n_; ++p) pages_[p].model.revert();
    pull();
}

void PagedTab::preview(int i, int pos) {
    push();
    if (i) now().preview(i - 1, pos);
    pull();
}

void PagedTab::press(int i, int pos) {
    push();
    if (i) now().press(i - 1, pos);
    pull();
}

void PagedTab::pick(int i, int pos) {
    push();
    if (i) {
        now().pick(i - 1, pos);
    } else {
        page_ = std::clamp(pos, 0, n_ - 1);
        now().enter();
    }
    pull();
}

bool PagedTab::hidden_changes() const {
    for (int p = 0; p < n_; ++p)
        if (p == page_ ? pages_[p].model.hidden_changes() : pages_[p].model.changed()) return true;
    return false;
}

// ---- ActionRows ----

bool PressRun::repeats() {
    constexpr double kGap = 0.5;   // seconds
    const double now = qpc::seconds(), before = last_;
    last_ = now;
    return before >= 0 && now - before < kGap;
}

void ActionRows::open() {
    for (int i = 0; i < n_; ++i) cur[i] = orig[i] = 0, result_[i] = nullptr;
}

void ActionRows::press(int i, int) {
    ::Ctx* c = kernel::this_ctx();
    if (!c || run_.repeats()) return;
    const Action& a = actions_[i];
    if (!settings::get_bool(a.needs)) {
        result_[i] = "Switch It On First";
    } else {
        const bool did = a.run(c);
        result_[i] = a.result ? a.result() : did ? "Done" : "No Change";
    }
    cur[i] = orig[i] = 1;
}

}  // namespace nxrt::games::pkp::options_detail
