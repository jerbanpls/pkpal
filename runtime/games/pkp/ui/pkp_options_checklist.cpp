// SPDX-License-Identifier: GPL-3.0-or-later
// Daily Checklist (pkp_checklist.h), a tab in the game's Settings: the daily challenges with their progress, the Today Only goods of the
// shop, the stamp card, the Dream Island trip and today's event. Every row is read-only and nothing is written to the game or the save.
// The answers are the game's own (layout: "Daily Checklist"), taken once when the tab is shown: Settings pauses play, so they hold.
#include "ui/pkp_checklist.h"

#include <chrono>
#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_tables.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "ui/pkp_cheats.h"
#include "ui/pkp_options_model.h"
#include "ui/pkp_time.h"

namespace nxrt::games::pkp {
namespace options_detail {
namespace {

using guest::call;
using guest::rd;

constexpr int kDaily = 3;        // the game draws three for one player (and three for Link Play, which are left out)
constexpr int kTurnHours = 5;    // the game's day and its events turn at 05:00
constexpr size_t kMaxEvents = 24;

uint64_t g_base;

struct Challenge { char title[128]; uint8_t state; uint32_t progress, target; };

// A challenge's title as the challenge screen makes it (0xf93ec8..0xf93f00), less the tags left in it for the text pane.
void read_title(::Ctx* c, uint16_t id, char* out, size_t n) {
    alignas(16) static char text[layout::kTextBuf];
    std::memset(text, 0, sizeof text);   // 0xf93ee0
    const uint8_t slot = rd<uint8_t>(guest::deref(g_base + layout::kTextSlot));
    guest::call_n<8>(c, g_base + layout::kTextExpand,
                     {0, slot, reinterpret_cast<uint64_t>(text), sizeof text, call(c, g_base + layout::kChallengeTitle, id), 0, 0, 0});
    size_t k = 0;
    bool tag = false;
    for (const char* s = text; *s && s < text + sizeof text - 1; ++s) {
        if (*s == '<') tag = true;
        else if (*s == '>') tag = false;
        else if (!tag && k < n - 1) out[k++] = *s;
        else if (!tag) {                              // no room: end before a character that was cut
            while (k && (static_cast<uint8_t>(*s) & 0xc0) == 0x80) s = &out[--k];
            break;
        }
    }
    out[k] = 0;
    if (!k) put_str(out, out + n, "Daily Challenge");
}

class ChecklistTab final : public TabModel {
public:
        int count() const override { return !checklist::on() ? 0 : in_world_ ? challenges_ + kFixed : 1; }
    Shape shape(int) const override { return Shape{2, 0, 1, Use::ReadOnly}; }
    const char* label(int i) const override {
        if (!in_world_) return "Daily Checklist";
        if (i < challenges_) return challenge_[i].title;
        switch (i - challenges_) {
            case kShop: return "Shop: Today Only";
            case kStamp: return "Stamp Card";
            case kDream: return "Dream Island";
        }
        return event_on_ ? event_.name.c_str() : "Event";
    }
    const char* desc(int i) const override {
        static char note[160];
        if (!in_world_) return "Shows today's list in your own world. Not in Link Play or on a Cloud Island.";
        if (i < challenges_) return "One of today's daily challenges. Claim its reward at the computer.";
        switch (i - challenges_) {
            case kShop: return "The shop's Today Only goods that you can still buy. They change every day.";
            case kStamp: return "Whether you can stamp today, and how many of the card's five stamps you have.";
            case kDream: return "Whether a doll has taken you to a Dream Island today.";
        }
        char* const end = note + sizeof note;
        if (!event_.start) return "No event is listed after today.";
        char* o = note;
        if (!event_on_) o = put_str(put_str(o, end, "Next: "), end, event_.name.c_str());
        if (!event_on_) o = put_str(o, end, ", ");
        put_str(put_str(o, end, event_dates(event_, 0).c_str()), end, ", by the game's clock.");
        return note;
    }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        if (pos) return "";
        if (!in_world_) return "Not in Your World";
        char* const end = out + n;
        if (i < challenges_) {
            const Challenge& ch = challenge_[i];
            if (ch.state == layout::kChallengeClaimed) return "Claimed";
            if (ch.state == layout::kChallengeDone) return "Ready to Claim";
            char* o = put_str(put_int(out, n, static_cast<int>(ch.progress)), end, " of ");
            put_int(o, static_cast<size_t>(end - o), static_cast<int>(ch.target));
            return out;
        }
        switch (i - challenges_) {
            case kShop:
                if (!goods_) return "None Left";
                put_str(put_int(out, n, goods_), end, " Left");
                return out;
            case kStamp: {
                if (!rally_) return "Check a Computer";   // the game asks for this week's rally only there
                char* o = put_str(out, end, can_stamp_ ? "Ready, " : stamp_why_ == layout::kStampDoneToday ? "Stamped, " : "Not Now, ");
                put_str(put_int(o, static_cast<size_t>(end - o), stamps_), end, " of 5");
                return out;
            }
            case kDream: return dream_ ? "Visited Today" : "Not Yet Today";
        }
        return event_on_ ? "On Now" : "None Today";
    }
    int def(int) const override { return 0; }

    void open() override { read(kernel::this_ctx()); }
    void enter() override {
        ::Ctx* c = kernel::this_ctx();
        if (!c || !checklist::on()) return;
        read(c);
        NXLOG_I("checklist", "%s, %d challenges, %d goods left, stamp %d (rally %d, answer %u, %d on the card), dream %d, event %s",
                in_world_ ? "own world" : "not in the own world", challenges_, goods_, can_stamp_, rally_, stamp_why_, stamps_, dream_,
                event_on_ ? event_.name.c_str() : "none");
    }
    void commit(Apply&) override {}
    bool restart(int) const override { return false; }

private:
    enum Fixed { kShop, kStamp, kDream, kEvent, kFixed };

    void read(::Ctx* c) {
        const uint64_t save = checklist::on() ? cheats::own_save(c) : 0, cm = guest::deref(g_base + layout::kChallengeManager);
        in_world_ = save && cm;
        challenges_ = goods_ = stamps_ = 0;
        rally_ = can_stamp_ = dream_ = event_on_ = false;
        stamp_why_ = 0;
        event_ = {};
        if (!in_world_) return;
        read_challenges(c, save, cm);
        read_shop(c, save);
        read_stamps(c, save);
        dream_ = rd<uint8_t>(save + layout::kDreamUsed) & layout::kDreamUsedToday;
        read_event();
    }

    void read_challenges(::Ctx* c, uint64_t save, uint64_t cm) {
        for (uint32_t id = 1; id <= layout::kChallengeMax && challenges_ < kDaily; ++id) {
            const uint64_t at = save + layout::kSaveChallenges + id * layout::kChallengeSize;
            if (!(rd<uint8_t>(at + 1) & layout::kChallengeDrawn) || !(call(c, g_base + layout::kChallengeToday, cm, id) & 1)) continue;
            const uint64_t row = tables::row(c, g_base, layout::kChallengeTable, id), data = row ? guest::deref(row + 8) : 0;
            if (!data || rd<uint8_t>(data + layout::kChallengeCategory) != layout::kChallengeDaily) continue;
            Challenge& ch = challenge_[challenges_++];
            ch.state = rd<uint8_t>(at);
            ch.progress = static_cast<uint32_t>(call(c, g_base + layout::kChallengeProgress, cm, id, ~uint64_t{0}));
            ch.target = static_cast<uint32_t>(call(c, g_base + layout::kChallengeTarget, 0, id));
            read_title(c, rd<uint16_t>(data + layout::kChallengeTitleId), ch.title, sizeof ch.title);
        }
    }

    void read_shop(::Ctx* c, uint64_t save) {
        for (uint32_t e = 1; e <= layout::kShopEntryMax; ++e) {
            if (!(rd<uint8_t>(save + layout::kShopStock + e * 8) & layout::kShopTodayOnly)) continue;
            goods_ += (call(c, g_base + layout::kShopShown, e) & 1) && static_cast<uint32_t>(call(c, g_base + layout::kShopGoodsLeft, e));
        }
    }

    void read_stamps(::Ctx* c, uint64_t save) {
        rally_ = rd<uint8_t>(save + layout::kStampFlags) & layout::kStampRallyOn;
        if (!rally_) return;
        for (uint32_t i = 0; i < layout::kStampCurrentSize; ++i) stamps_ += rd<uint8_t>(save + layout::kStampCurrent + i) - 1u < layout::kStampKinds;
        static uint32_t why;   // the game writes it, but not when no stamp was drawn today
        why = 0;
        can_stamp_ = call(c, g_base + layout::kStampCardWriteC, 0, reinterpret_cast<uint64_t>(&why)) & 1;
        stamp_why_ = why;
    }

    // The built-in events on the game's own clock: from 05:00 on the first day to 04:59 on the last (a one-day event: all that day).
    void read_event() {
        const uint64_t env = guest::deref(g_base + layout::kEnvironment);
        uint16_t t[4] = {};   // year, month, day, hour (0x6caf84..0x6cafc4)
        if (!env || !guest::read(env + layout::kEnvClock, t) || t[0] < 1970 || t[1] - 1u > 11 || t[2] - 1u > 30 || t[3] > 23) return;
        // The day the game counts: before 05:00 it is still the one before.
        const std::chrono::sys_days day{std::chrono::year{t[0]} / t[1] / t[2]};
        const std::chrono::year_month_day d{t[3] < kTurnHours ? day - std::chrono::days{1} : day};
        const int today = static_cast<int>(d.year()) * 10000 + static_cast<int>(static_cast<unsigned>(d.month()) * 100 + static_cast<unsigned>(d.day()));
        for (const TimeEvent& e : parse_events(builtin_events(), today, kMaxEvents)) {   // running or next first; an event whose last day this is has ended at 05:00
            if (e.end < today || (e.end == today && e.start != e.end)) continue;
            event_ = e;
            event_on_ = e.start <= today;
            return;
        }
    }

    Challenge challenge_[kDaily] = {};
    TimeEvent event_ = {};
    int challenges_ = 0, goods_ = 0, stamps_ = 0;
    uint32_t stamp_why_ = 0;
    bool in_world_ = false, rally_ = false, can_stamp_ = false, dream_ = false, event_on_ = false;
};

ChecklistTab g_checklist;

void install(const FeatureInstall& in) {
    g_base = in.base;
    NXLOG_I("checklist", "%s", checklist::on() ? "on" : "off");
}

}  // namespace

TabModel& checklist_tab() { return g_checklist; }

}  // namespace options_detail

const Feature kChecklistFeature = {.name = "checklist", .install = &options_detail::install};

}  // namespace nxrt::games::pkp
