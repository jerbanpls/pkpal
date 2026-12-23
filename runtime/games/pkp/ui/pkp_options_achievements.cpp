// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, the Achievements tab (pkp_options_model.h): the Achievements switch, the page to show, and that page's achievements
// (pkp_achievements.h), read-only. A tab has kDirtySlot (13) rows, so the list goes by pages of ten.
#include <algorithm>
#include <cstdio>

#include "core/pkp_settings.h"
#include "ui/pkp_achievements.h"
#include "ui/pkp_options_model.h"

namespace nxrt::games::pkp::options_detail {
namespace {

constexpr int kPage = 10;
constexpr const char* kState[] = {"Not yet", "Earned"};

class AchievementList final : public TabModel {
public:
    int count() const override { return 1 + shown(); }
    Shape shape(int i) const override {
        if (i == 0) return Shape{0, 0, std::max(pages() - 1, 0), pages() > 1 ? Use::Rows : Use::ReadOnly};
        return Shape{2, 0, 1, Use::ReadOnly};
    }
    const char* label(int i) const override { return i == 0 ? "Show" : achievements::at(at(i)).title; }
    const char* desc(int i) const override {
        if (i == 0) {
            std::snprintf(text_, sizeof text_, "%d of %d earned. Read from your save and kept on this device.", earned(), achievements::count());
        } else {
            const achievements::Entry& e = achievements::at(at(i));
            std::snprintf(text_, sizeof text_, "%s %u of %u.", e.goal, achievements::earned(at(i)) ? e.target : achievements::progress(at(i)), e.target);
        }
        return text_;
    }
    bool restart(int) const override { return false; }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        if (i != 0) return kState[pos == 1];
        if (!achievements::count()) return "None";
        std::snprintf(out, n, "%d to %d", pos * kPage + 1, std::min((pos + 1) * kPage, achievements::count()));
        return out;
    }
    int def(int) const override { return 0; }

    void open() override {
        page_ = 0;
        fill();
    }
    void commit(Apply&) override {}
    void pick(int, int pos) override {
        page_ = std::clamp(pos, 0, std::max(pages() - 1, 0));
        fill();
    }

private:
    static int pages() { return (achievements::count() + kPage - 1) / kPage; }
    int shown() const { return std::clamp(achievements::count() - page_ * kPage, 0, kPage); }
    int at(int row) const { return page_ * kPage + row - 1; }
    static int earned() {
        int n = 0;
        for (int i = 0; i < achievements::count(); ++i) n += achievements::earned(i);
        return n;
    }
    void fill() {
        cur[0] = orig[0] = page_;
        for (int i = 1; i <= shown(); ++i) cur[i] = orig[i] = achievements::earned(at(i));
    }

    int page_ = 0;
    mutable char text_[256] = {};   // the description asked for last (copied by the screen before it asks for another)
};

constexpr Row kSwitch[] = {
    key_row("Achievements", "Goals read from your save, with a message when you reach one. Nothing is sent.", settings::Key::Achievements),
};
StaticTab g_switch{rows_of(kSwitch)};
AchievementList g_list;
JoinedTab g_achievements{g_switch, g_list};

}  // namespace

TabModel& achievements_tab() { return g_achievements; }

}  // namespace nxrt::games::pkp::options_detail
