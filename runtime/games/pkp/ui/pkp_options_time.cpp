// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, the Time & Events tab's two halves (pkp_options_model.h); the pure part (event file, calendar) is pkp_time.cpp.
// Time: the game clock moved to a date and time (nxrt::services::timetravel, time.cpp). The date rows show the game's clock; "Time Travel"
// On sets the game to them when the screen commits, Off puts the clock back on the real time. Nothing reaches Settings or the save file.
// Events: "Event" picks a line of [pkp] events_file (pokopia_events.tsv, read every time the screen opens; no file: the built-in list
// of pkp_time.cpp); "Go to event" sets the game clock to noon on the day it starts, at once, and fills the Time rows with it.
#include "ui/pkp_options_model.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"
#include "play_game.h"
#include "pkp_time.h"

namespace nxrt::games::pkp::options_detail {
namespace {

constexpr int kDayStartHour = 5;               // the game's day, and with it an event, starts at this hour
constexpr int kEventHour = 12;                 // the hour of the day the clock is set to

struct Shown { int v[6]; };                    // year, month, day, hour, minute, second of the game's clock now
Shown shown_clock() {
    Shown s{};
    namespace tt = services::timetravel;
    if (!tt::local_calendar(tt::real_now() + tt::offset(), s.v)) s.v[0] = kFirstYear, s.v[1] = s.v[2] = 1;
    return s;
}

// clang-format off
#define TIME_ROW(k, off, hi) [](const S&) { return clamp_pos(shown_clock().v[k] - (off), (hi) + 1); }, [](S&, int) {}

constexpr const char* kClockWords[3] = {"auto", "12h", "24h"};
constexpr const char* kClockNames[4] = {"Game", "12 hour", "24 hour"};
int clock_format_index(const std::string& f) { return f == "12h" ? 1 : f == "24h" ? 2 : 0; }

const Row kTime[] = {
    choice("Time Travel", "Off: the game follows the real date and time. On: the game is set to the date and time below when you leave this screen.",
           kOffOn, 2, [](const S&) { return services::timetravel::offset() != 0 ? 1 : 0; }, [](S&, int) {}),
    number("Year", "The year the game clock is set to. Time Travel must be On.", 0, kYearCount - 1, "%.0f", kFirstYear, 1, TIME_ROW(0, kFirstYear, kYearCount - 1)),
    number("Month", "The month the game clock is set to.", 0, 11, "%.0f", 1, 1, TIME_ROW(1, 1, 11)),
    number("Day", "The day of the month (a day past the end of the month becomes its last day).", 0, 30, "%.0f", 1, 1, TIME_ROW(2, 1, 30)),
    number("Hour", "The hour of the day, 0 to 23.", 0, 23, "%.0f", 0, 1, TIME_ROW(3, 0, 23)),
    number("Minute", "The minute.", 0, 59, "%.0f", 0, 1, TIME_ROW(4, 0, 59)),
    choice("Clock Notation", "How the game shows the time of day. Game: its language decides (English 12 hours with AM/PM, German 24 hours). A screen that is already open shows the new notation after you close it and open it again.", kClockNames, 3,
           [](const S& s) { return clock_format_index(s.clock_format); }, [](S& s, int v) { s.clock_format = kClockWords[std::clamp(v, 0, 2)]; }),
};

std::vector<TimeEvent> g_events;               // what the Event row offers, in its order
int g_event = 0;                               // the one picked
std::string g_event_desc, g_go_desc;           // the two rows' descriptions, for the picked event

const char* event_name(int i, char*, size_t) { return i >= 0 && i < static_cast<int>(g_events.size()) ? g_events[i].name.c_str() : "None"; }
int event_max() { return std::max(static_cast<int>(g_events.size()) - 1, 0); }

// "Chosen" while the game clock is on the day the picked event starts (Time Travel on), else "Choose".
int event_chosen(const S&) {
    namespace tt = services::timetravel;
    if (g_event >= static_cast<int>(g_events.size()) || tt::offset() == 0) return 0;
    const Shown c = shown_clock();
    return c.v[0] * 10000 + c.v[1] * 100 + c.v[2] == g_events[g_event].start ? 1 : 0;
}
constexpr const char* kChoose[4] = {"Choose", "Chosen"};
const Row kEventRows[] = {
    dynamic("Event", "", &event_name, &event_max, [](const S&) { return g_event; }, [](S&, int) {}),
    choice("Go to event", "", kChoose, 2, &event_chosen, [](S&, int) {}),
};

// clang-format on

int real_today(int* hour = nullptr) {
    int v[6] = {kFirstYear, 1, 1, 0, 0, 0};
    services::timetravel::local_calendar(services::timetravel::real_now(), v);
    if (hour) *hour = v[3];
    return v[0] * 10000 + v[1] * 100 + v[2];
}

// The picked event's dates in the rows' descriptions.
void describe_event() {
    if (g_events.empty()) {
        g_event_desc = std::string("No events in ") + settings::get_str(settings::Key::EventsFile) +
                       ". The file has one event per line: start date, end date and name, separated by tabs (2026-11-16 2026-12-01 Name).";
        g_go_desc = "There is no event to go to.";
        return;
    }
    const std::string dates = event_dates(g_events[g_event], real_today());
    g_event_desc = dates + ". Events that are on now or come next are first.";
    g_go_desc = dates + ". Press to set the game clock to this day, at noon (an event that is on now: the real date).";
}

// Reads the event file again (the launcher or a script may have changed it). No file: the built-in list (pkp_time.cpp), so the row is
// never empty on a fresh install.
void load_events() {
    std::stringstream text;
    std::ifstream file(settings::get_str(settings::Key::EventsFile));
    const bool from_file = static_cast<bool>(file);
    if (from_file) text << file.rdbuf();
    else text << builtin_events();
    g_events = parse_events(text.str(), real_today(), kMaxEvents);
    g_event = 0;
    describe_event();
    NXLOG_I(kTag, "options: %zu events from %s", g_events.size(), from_file ? settings::get_str(settings::Key::EventsFile).c_str() : "the built-in list");
}

// The Time tab's rows, as the game clock: Travel Off puts the real time back, On sets the date and time of the rows.
void apply_time_tab(const int (&c)[kSlots]) {
    namespace tt = services::timetravel;
    if (c[0] == 0) {
        tt::set_offset(0);
        return;
    }
    const int year = year_of(c[1]), month = 1 + c[2];
    int64_t at = 0;
    if (!tt::posix_of_local(year, month, std::min(1 + c[3], days_in_month(year, month)), c[4], c[5], &at)) {
        NXLOG_W(kTag, "options: %04d-%02d-%02d %02d:%02d does not exist in this time zone: the clock stays as it is", year, month, 1 + c[3], c[4], c[5]);
        return;
    }
    tt::set_offset(at - tt::real_now());
}

// The game clock goes to noon on event `row`'s first day now, and the Time rows show it.
void go_to_event(int row, int (&time_cur)[kSlots], int (&time_orig)[kSlots]) {
    namespace tt = services::timetravel;
    if (row < 0 || row >= static_cast<int>(g_events.size())) return;
    const int start = g_events[row].start, year = start / 10000, month = start / 100 % 100, day = start % 100;
    // An event that is running today needs the real date and Time Travel off: the row clears the offset instead of moving the clock.
    int hour = 0;
    if (const int today = real_today(&hour); today <= g_events[row].end && (today > start || (today == start && hour >= kDayStartHour))) {
        tt::set_offset(0);
        const Shown now = shown_clock();
        const int real_rows[6] = {0, clamp_pos(now.v[0] - kFirstYear, kYearCount), now.v[1] - 1, now.v[2] - 1, now.v[3], now.v[4]};
        for (int i = 0; i < 6; ++i) time_cur[i] = time_orig[i] = real_rows[i];
        NXLOG_I(kTag, "options: %s is on now: the game clock follows the real date (Time Travel off)", g_events[row].name.c_str());
        return;
    }
    int64_t at = 0;
    if (!tt::posix_of_local(year, month, day, kEventHour, 0, &at)) {
        NXLOG_W(kTag, "options: %s starts on a date that does not exist in this time zone", g_events[row].name.c_str());
        return;
    }
    tt::set_offset(at - tt::real_now());
    const int rows[6] = {1, clamp_pos(year - kFirstYear, kYearCount), month - 1, day - 1, kEventHour, 0};
    for (int i = 0; i < 6; ++i) time_cur[i] = time_orig[i] = rows[i];
    NXLOG_I(kTag, "options: game clock set to %04d-%02d-%02d %02d:00 (%s)", year, month, day, kEventHour, g_events[row].name.c_str());
}

constexpr int kClockRows = 6;   // Time Travel, Year .. Minute: the game clock; the rows after them are play-mode Settings

class TimeTab final : public StaticTab {
public:
    TimeTab() : StaticTab(rows_of(kTime)) {}
    void commit(Apply& a) override {
        if (std::memcmp(cur, orig, kClockRows * sizeof(int)) != 0) apply_time_tab(cur);
        StaticTab::commit(a);
    }
};

// Both rows act at once (Use::Press), so the screen has nothing to save: "Event" shows another event, "Go to event" moves the clock.
class EventsTab final : public StaticTab {
public:
    explicit EventsTab(TabModel& time) : StaticTab(rows_of(kEventRows)), time_(time) {}
    void open() override {
        load_events();
        StaticTab::open();
    }
    const char* desc(int i) const override { return i == 0 ? g_event_desc.c_str() : g_go_desc.c_str(); }
    Shape shape(int i) const override {
        Shape s = StaticTab::shape(i);
        s.use = Use::Press;
        return s;
    }
    void press(int row, int pos) override {
        if (row == 0) g_event = std::clamp(pos, 0, event_max());
        else go_to_event(g_event, time_.cur, time_.orig);
        describe_event();
        const S unused = play::current_settings();
        cur[0] = orig[0] = g_event;
        cur[1] = orig[1] = row == 1 && !g_events.empty() ? 1 : event_chosen(unused);
    }

private:
    TabModel& time_;
};

TimeTab g_time;
EventsTab g_events_tab{g_time};

}  // namespace

TabModel& time_tab() { return g_time; }
TabModel& events_tab() { return g_events_tab; }

// The game's time-of-day text. [tweaks] clock_format: 12h or 24h write the text here; auto leaves the language's own layout to the game.
int hook_clock_text(::Ctx* c, uint64_t, void*) {
    const std::string& f = play::current_settings().clock_format;
    const int format = clock_format_index(f);
    if (format == 0) return 0;
    const int hour = static_cast<int>(c->x[0] & 0xffffffff) % 24, minute = static_cast<int>(c->x[1] & 0xffffffff) % 60;
    const uint64_t out = c->x[2];
    char text[40];
    if (format == 2) std::snprintf(text, sizeof text, "%02d:%02d", hour, minute);
    else std::snprintf(text, sizeof text, "%d:%02d<nbs2>%s", hour % 12 == 0 ? 12 : hour % 12, minute, hour < 12 ? "AM" : "PM");
    for (size_t i = 0; i <= std::strlen(text); ++i) guest::wr<uint8_t>(out + i, static_cast<uint8_t>(text[i]));
    return 1;
}

}  // namespace nxrt::games::pkp::options_detail
