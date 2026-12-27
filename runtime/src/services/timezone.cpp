// SPDX-License-Identifier: GPL-3.0-or-later
// Time zone rules and calendar conversion (see timezone.h).
// Adapted from Ryubing (Ryujinx fork) src/Ryujinx.HLE/HOS/Services/Time/TimeZone/TimeZone.cs and TimeZoneRule.cs (MIT): the rule
// layout, the goback/goahead extension of ToCalendarTimeInternal and the time-type checks of ParseTimeZoneBinary. The behaviour
// they follow is tzcode localtime.c (public domain): localsub and time2.
// to_posix is written as a candidate search (time2 semantics), not Ryujinx's binary search, so an ambiguous wall time gives two results.
#include "timezone.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <ctime>
#include <cstdlib>
#include <unistd.h>
#endif

namespace nxrt::services::tz {
namespace {

constexpr int64_t kSecondsPerDay = 86400;
constexpr int kLastRuleYear = 2060;   // the last year a host rule has changes for: the game's clock may run years ahead of the host's

// ---- the rule in memory (the console's form of tzcode's `struct state`; RFC 8536 explains the parts) ----

constexpr int kChangeRoom = 1000;
constexpr int kTypeRoom = 128;
constexpr int kLetterRoom = 512;

struct OffsetType {
    int32_t seconds_east;
    uint8_t daylight, unused0[3];
    int32_t name_at;   // index of its first letter
    uint8_t in_standard, in_universal, unused1[2];
};

struct RuleImage {
    int32_t changes, types, letters;                  // how much of each array below is used
    uint8_t cycles_before, cycles_after, unused0[2];   // the table repeats every 400 years before its start, after its end
    int64_t change_time[kChangeRoom];
    uint8_t change_type[kChangeRoom];
    OffsetType type[kTypeRoom];
    char letter[kLetterRoom];
    int32_t first_type;   // in force before the first change
    uint8_t unused1[4804];
};
static_assert(sizeof(OffsetType) == 16 && sizeof(RuleImage) == kRuleSize);
static_assert(offsetof(RuleImage, type) == 9016 && offsetof(RuleImage, first_type) == 11576);

// The used part of a sound rule. of() is the only way to get one, so whoever holds a view can follow any index in it.
class RuleView {
public:
    static std::optional<RuleView> of(const RuleImage& image) {
        const bool fits = holds(kChangeRoom + 1, image.changes) && holds(kTypeRoom + 1, image.types) && holds(kLetterRoom + 1, image.letters);
        if (!fits) return std::nullopt;
        const RuleView view(image);
        return view.sound() ? std::optional(view) : std::nullopt;
    }

    std::span<const OffsetType> types() const { return types_; }
    std::string_view name(const OffsetType& type) const {
        const std::string_view rest = letters_.substr(static_cast<size_t>(type.name_at));
        return rest.substr(0, rest.find('\0'));
    }
    const OffsetType* in_force(int64_t t) const;

private:
    explicit RuleView(const RuleImage& image)
        : image_(&image), times_(image.change_time, static_cast<size_t>(image.changes)),
          types_(image.type, static_cast<size_t>(image.types)), letters_(image.letter, static_cast<size_t>(image.letters)) {}

    static bool holds(size_t size, int64_t index) { return index >= 0 && static_cast<uint64_t>(index) < size; }
    bool sound() const {
        for (const OffsetType& type : types_)
            if (!holds(letters_.size(), type.name_at)) return false;
        for (size_t i = 0; i < times_.size(); ++i)
            if (!holds(types_.size(), image_->change_type[i]) || (i > 0 && times_[i] <= times_[i - 1])) return false;
        return holds(types_.size(), image_->first_type);
    }
    std::optional<int64_t> into_table(int64_t t) const;

    const RuleImage* image_;
    std::span<const int64_t> times_;
    std::span<const OffsetType> types_;
    std::string_view letters_;
};

// Where a repeating rule keeps the answer for t: t itself, or t moved by whole 400-year cycles to the table's near end. Nothing when
// the table is shorter than the cycle it should repeat. Unsigned, as the distance between two i64 does not always fit an i64.
std::optional<int64_t> RuleView::into_table(int64_t t) const {
    constexpr uint64_t kCycle = 146097ull * kSecondsPerDay;
    if (times_.empty()) return t;
    const auto distance = [](int64_t from, int64_t to) { return static_cast<uint64_t>(to) - static_cast<uint64_t>(from); };
    const uint64_t length = distance(times_.front(), times_.back());
    if (image_->cycles_before && t < times_.front()) {
        const uint64_t past_start = kCycle - 1 - (distance(t, times_.front()) - 1) % kCycle;
        if (past_start > length) return std::nullopt;
        return times_.front() + static_cast<int64_t>(past_start);
    }
    if (image_->cycles_after && t > times_.back()) {
        const uint64_t before_end = kCycle - 1 - (distance(times_.back(), t) - 1) % kCycle;
        if (before_end > length) return std::nullopt;
        return times_.back() - static_cast<int64_t>(before_end);
    }
    return t;
}

// The type in force at t, null when into_table() has no answer. A cycle changes nothing in a date but its year, so the caller goes
// on with t as it is.
const OffsetType* RuleView::in_force(int64_t t) const {
    const std::optional<int64_t> at = into_table(t);
    if (!at) return nullptr;
    const auto changes_so_far = std::upper_bound(times_.begin(), times_.end(), *at) - times_.begin();
    return &types_[static_cast<size_t>(changes_so_far == 0 ? image_->first_type : image_->change_type[changes_so_far - 1])];
}

// ---- calendar arithmetic (proleptic Gregorian, days since 1970-01-01) ----
// days_from_civil / civil_from_days: Howard Hinnant's date algorithms (public domain).

int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}
int64_t floor_mod(int64_t a, int64_t b) { return (a % b + b) % b; }   // b is small: nothing here can overflow

int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
    y -= m <= 2 ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void civil_from_days(int64_t z, int64_t* y, int* m, int* d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    *d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    *m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    *y = yoe + era * 400 + (*m <= 2 ? 1 : 0);
}

// ---- dates and rules as the conversions use them ----

struct Date {
    int64_t year;
    int month, day;
    int weekday;    // 0 Sunday
    int year_day;   // 0 is 1 January

    explicit Date(int64_t days) {
        civil_from_days(days, &year, &month, &day);
        weekday = static_cast<int>(floor_mod(days + 4, 7));   // day 0 was a Thursday
        year_day = static_cast<int>(days - days_from_civil(year, 1, 1));
    }
};

// Seconds since 1970 on a clock that shows `cal`. Hours, minutes and seconds may be out of their range: they carry.
int64_t clock_seconds(const CalendarTime& cal) {
    const int64_t minutes = cal.hour * 60 + cal.minute;
    return days_from_civil(cal.year, cal.month, cal.day) * kSecondsPerDay + minutes * 60 + cal.second;
}

// The caller's rule, taken over into `own` first: it may be unaligned, and the game could change it while it is in use.
std::optional<RuleView> take_rule(const uint8_t* bytes, RuleImage& own) {
    if (!bytes) return std::nullopt;
    std::memcpy(&own, bytes, kRuleSize);
    return RuleView::of(own);
}

// ---- host rule (shared) ----

std::string numeric_abbr(int32_t off) {
    const int32_t a = off < 0 ? -off : off;
    char b[16];
    if (a % 3600 == 0) {
        std::snprintf(b, sizeof b, "%c%02d", off < 0 ? '-' : '+', a / 3600);
    } else {
        std::snprintf(b, sizeof b, "%c%02d%02d", off < 0 ? '-' : '+', a / 3600, (a % 3600) / 60);
    }
    return b;
}

struct HostType {
    int32_t utoff;
    bool isdst;
    std::string abbr;
};

struct HostTransition {
    int64_t at;
    int after;    // type index from `at` on
};

int find_or_add(std::vector<HostType>& types, int32_t utoff, bool isdst, const std::string& abbr) {
    for (size_t i = 0; i < types.size(); ++i) {
        if (types[i].utoff == utoff && types[i].isdst == isdst && types[i].abbr == abbr) return static_cast<int>(i);
    }
    types.push_back({utoff, isdst, abbr});
    return static_cast<int>(types.size() - 1);
}

// The rule for a host zone read as types and transitions (any order). `first_ty` is the type in effect before the first
// transition. Transitions that do not change the type are dropped. False when the zone does not fit a rule.
bool assemble_rule(std::vector<HostType> types, std::vector<HostTransition> trans, int first_ty, RuleImage& img) {
    if (types.empty() || first_ty < 0 || first_ty >= static_cast<int>(types.size())) return false;
    if (types.size() > static_cast<size_t>(kTypeRoom)) return false;
    std::stable_sort(trans.begin(), trans.end(), [](const HostTransition& a, const HostTransition& b) { return a.at < b.at; });

    const int default_ty = first_ty;   // the table's default must be type 0
    auto remap = [&](int i) {
        if (i == 0) return default_ty;
        if (i == default_ty) return 0;
        return i;
    };
    std::swap(types[0], types[default_ty]);

    // Drop transitions that do not change the type (keeps the table minimal and strictly increasing).
    std::vector<HostTransition> table;
    int state = remap(default_ty);
    for (const HostTransition& t : trans) {
        const int after = remap(t.after);
        if (after == state) continue;
        if (!table.empty() && t.at == table.back().at) return false;
        table.push_back({t.at, after});
        state = after;
    }
    if (static_cast<int>(table.size()) > kChangeRoom) return false;

    // Abbreviations into chars, NUL separated, each name stored once.
    std::string chars;
    std::vector<int32_t> desig(types.size(), 0);
    for (size_t i = 0; i < types.size(); ++i) {
        const std::string& a = types[i].abbr;
        const size_t pos = chars.find(a + '\0');
        if (pos != std::string::npos && (pos == 0 || chars[pos - 1] == '\0')) {
            desig[i] = static_cast<int32_t>(pos);
        } else {
            desig[i] = static_cast<int32_t>(chars.size());
            chars += a;
            chars.push_back('\0');
        }
    }
    if (chars.size() > static_cast<size_t>(kLetterRoom)) return false;

    img.changes = static_cast<int32_t>(table.size());
    img.types = static_cast<int32_t>(types.size());
    img.letters = static_cast<int32_t>(chars.size());
    img.cycles_before = 0;
    img.cycles_after = 0;
    for (int i = 0; i < img.changes; ++i) {
        img.change_time[i] = table[static_cast<size_t>(i)].at;
        img.change_type[i] = static_cast<uint8_t>(table[static_cast<size_t>(i)].after);
    }
    for (size_t j = 0; j < types.size(); ++j) {
        OffsetType& tt = img.type[j];
        tt.seconds_east = types[j].utoff;
        tt.daylight = types[j].isdst ? 1 : 0;
        tt.name_at = desig[j];
        tt.in_standard = 0;
        tt.in_universal = 0;
    }
    std::memcpy(img.letter, chars.data(), chars.size());
    img.first_type = 0;
    return RuleView::of(img).has_value();
}

#ifdef _WIN32
// ---- host rule (Windows) ----

struct AbbrMap {
    const char* windows_id;
    const char* iana;
    const char* std_abbr;
    const char* dst_abbr;
};

// Windows time zone id -> IANA name and the abbreviations tzdata uses for it today. Zones not listed use the Windows id and
// numeric abbreviations ("+03", "+0530").
constexpr AbbrMap kZoneMap[] = {
    {"UTC", "UTC", "UTC", "UTC"},
    {"GMT Standard Time", "Europe/London", "GMT", "BST"},
    {"Greenwich Standard Time", "Africa/Abidjan", "GMT", "GMT"},
    {"W. Europe Standard Time", "Europe/Berlin", "CET", "CEST"},
    {"Central Europe Standard Time", "Europe/Budapest", "CET", "CEST"},
    {"Central European Standard Time", "Europe/Warsaw", "CET", "CEST"},
    {"Romance Standard Time", "Europe/Paris", "CET", "CEST"},
    {"W. Central Africa Standard Time", "Africa/Lagos", "WAT", "WAT"},
    {"GTB Standard Time", "Europe/Bucharest", "EET", "EEST"},
    {"FLE Standard Time", "Europe/Helsinki", "EET", "EEST"},
    {"E. Europe Standard Time", "Europe/Chisinau", "EET", "EEST"},
    {"Egypt Standard Time", "Africa/Cairo", "EET", "EEST"},
    {"Russian Standard Time", "Europe/Moscow", "MSK", "MSK"},
    {"Turkey Standard Time", "Europe/Istanbul", "+03", "+03"},
    {"Israel Standard Time", "Asia/Jerusalem", "IST", "IDT"},
    {"Arabian Standard Time", "Asia/Dubai", "+04", "+04"},
    {"India Standard Time", "Asia/Kolkata", "IST", "IST"},
    {"China Standard Time", "Asia/Shanghai", "CST", "CST"},
    {"Tokyo Standard Time", "Asia/Tokyo", "JST", "JST"},
    {"Korea Standard Time", "Asia/Seoul", "KST", "KST"},
    {"Singapore Standard Time", "Asia/Singapore", "+08", "+08"},
    {"W. Australia Standard Time", "Australia/Perth", "AWST", "AWST"},
    {"AUS Eastern Standard Time", "Australia/Sydney", "AEST", "AEDT"},
    {"New Zealand Standard Time", "Pacific/Auckland", "NZST", "NZDT"},
    {"Hawaiian Standard Time", "Pacific/Honolulu", "HST", "HST"},
    {"Alaskan Standard Time", "America/Anchorage", "AKST", "AKDT"},
    {"Pacific Standard Time", "America/Los_Angeles", "PST", "PDT"},
    {"US Mountain Standard Time", "America/Phoenix", "MST", "MST"},
    {"Mountain Standard Time", "America/Denver", "MST", "MDT"},
    {"Central Standard Time", "America/Chicago", "CST", "CDT"},
    {"Mexico Standard Time", "America/Mexico_City", "CST", "CST"},
    {"Eastern Standard Time", "America/New_York", "EST", "EDT"},
    {"Atlantic Standard Time", "America/Halifax", "AST", "ADT"},
    {"Newfoundland Standard Time", "America/St_Johns", "NST", "NDT"},
    {"E. South America Standard Time", "America/Sao_Paulo", "-03", "-03"},
    {"SA Pacific Standard Time", "America/Bogota", "-05", "-05"},
};

const AbbrMap* find_zone(const std::string& id) {
    for (const AbbrMap& m : kZoneMap) {
        if (id == m.windows_id) return &m;
    }
    return nullptr;
}

std::string wide_to_utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

int days_in_month(int64_t y, int m) {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0) && (y % 100 != 0 || y % 400 == 0);
    return (m == 2 && leap) ? 29 : kDays[m - 1];
}

// Local wall time of a SYSTEMTIME as seconds since the epoch in that wall clock. A wYear of 0 is a recurring rule:
// wDay is the n-th wDayOfWeek of the month, 5 meaning the last.
int64_t resolve_systemtime(const SYSTEMTIME& st, int year) {
    const int64_t y = st.wYear != 0 ? st.wYear : year;
    const int64_t first = days_from_civil(y, st.wMonth, 1);
    int64_t day_of_month;
    if (st.wYear != 0) {
        day_of_month = st.wDay;
    } else {
        const int64_t first_wd = floor_mod(first + 4, 7);
        day_of_month = 1 + floor_mod(st.wDayOfWeek - first_wd, 7) + 7 * (st.wDay - 1);
        while (day_of_month > days_in_month(y, st.wMonth)) day_of_month -= 7;
    }
    return (first + day_of_month - 1) * kSecondsPerDay + st.wHour * 3600 + st.wMinute * 60 + st.wSecond;
}

// Builds the rule from the host's dynamic zone: for each year 1970..kLastRuleYear the DST transitions of GetTimeZoneInformationForYear.
// A year that opens with another type than the year before ended with (the zone's base offset moved, with or without DST that year)
// gets a change at its first second. Windows marks DST that runs on across New Year with a switch date on 1 January.
// Returns false when anything cannot be read or does not fit a rule.
bool build_host_rule(RuleImage& img, std::string& name) {
    DYNAMIC_TIME_ZONE_INFORMATION dtzi{};
    if (GetDynamicTimeZoneInformation(&dtzi) == TIME_ZONE_ID_INVALID) return false;
    const std::string key = wide_to_utf8(dtzi.TimeZoneKeyName);
    if (key.empty()) return false;
    const AbbrMap* map = find_zone(key);
    name = map ? map->iana : key;

    auto abbr_for = [&](bool isdst, int32_t off) -> std::string {
        if (!map) return numeric_abbr(off);
        return isdst ? map->dst_abbr : map->std_abbr;
    };

    std::vector<HostType> types;
    std::vector<HostTransition> trans;
    int first_ty = -1;   // what 1970 opens with
    int in_force = -1;   // the type at the end of the year before
    const auto opens_with = [&](int year, int ty) {
        if (first_ty < 0) first_ty = ty;
        else if (in_force != ty)
            trans.push_back({days_from_civil(year, 1, 1) * kSecondsPerDay - types[static_cast<size_t>(in_force)].utoff, ty});
    };
    for (int year = 1970; year <= kLastRuleYear; ++year) {
        TIME_ZONE_INFORMATION tzi{};
        if (!GetTimeZoneInformationForYear(static_cast<USHORT>(year), &dtzi, &tzi)) return false;
        const int32_t std_off = -(tzi.Bias + tzi.StandardBias) * 60;
        const int32_t dst_off = -(tzi.Bias + tzi.DaylightBias) * 60;
        const int std_ty = find_or_add(types, std_off, false, abbr_for(false, std_off));
        if (tzi.DaylightDate.wMonth == 0 || tzi.StandardDate.wMonth == 0) {   // no DST this year
            opens_with(year, std_ty);
            in_force = std_ty;
            continue;
        }
        const int dst_ty = find_or_add(types, dst_off, true, abbr_for(true, dst_off));
        // DaylightDate is given in standard wall time, StandardDate in daylight wall time.
        const int64_t start = resolve_systemtime(tzi.DaylightDate, year) - std_off;
        const int64_t end = resolve_systemtime(tzi.StandardDate, year) - dst_off;
        const auto on_new_year = [](const SYSTEMTIME& st) { return st.wMonth == 1 && st.wDay == 1; };
        const bool opens_in_dst = on_new_year(tzi.DaylightDate) || (end < start && !on_new_year(tzi.StandardDate));
        opens_with(year, opens_in_dst ? dst_ty : std_ty);
        in_force = end < start ? dst_ty : std_ty;
        trans.push_back({start, dst_ty});
        trans.push_back({end, std_ty});
    }
    return assemble_rule(std::move(types), std::move(trans), first_ty, img);
}
#else
// ---- host rule (POSIX: Linux, macOS) ----
// libc's localtime_r is the host zone: it follows $TZ and /etc/localtime, so no tz database is read here.

bool local_type_at(int64_t t, HostType* out) {
    const time_t tt = static_cast<time_t>(t);
    struct tm tm{};
    if (!localtime_r(&tt, &tm)) return false;
    out->utoff = static_cast<int32_t>(tm.tm_gmtoff);
    out->isdst = tm.tm_isdst > 0;
    out->abbr = (tm.tm_zone && tm.tm_zone[0]) ? std::string(tm.tm_zone) : numeric_abbr(out->utoff);
    return true;
}

bool same_type(const HostType& a, const HostType& b) { return a.utoff == b.utoff && a.isdst == b.isdst && a.abbr == b.abbr; }

// "Area/Location" from a path into a zoneinfo tree ("/usr/share/zoneinfo/Australia/Sydney", "../usr/share/zoneinfo/posix/UTC").
std::string zone_from_path(const std::string& path) {
    static constexpr char kTree[] = "zoneinfo/";
    const size_t k = path.rfind(kTree);
    if (k == std::string::npos) return {};
    std::string zone = path.substr(k + sizeof kTree - 1);
    for (const char* tree : {"posix/", "right/"}) {   // tzdata's alternative trees hold the same zone names
        if (zone.rfind(tree, 0) == 0) zone.erase(0, std::strlen(tree));
    }
    return zone;
}

// The host's location name: $TZ when it names a zone, else the /etc/localtime link, else /etc/timezone (Debian). A POSIX TZ
// string ("AEST-10AEDT,M10.1.0,M4.1.0/3") or an unreadable zone has no name: "Etc/Unknown" (CLDR's unknown zone).
std::string host_zone_name() {
    if (const char* env = std::getenv("TZ"); env && *env) {
        const std::string tz = env[0] == ':' ? env + 1 : env;
        if (!tz.empty() && tz[0] == '/') {
            std::string zone = zone_from_path(tz);
            if (!zone.empty()) return zone;
        } else if ((tz.find('/') != std::string::npos && tz.find(',') == std::string::npos) || tz == "UTC") {
            return tz;
        }
        return "Etc/Unknown";
    }
    char link[512];
    const ssize_t n = readlink("/etc/localtime", link, sizeof link - 1);
    if (n > 0) {
        link[n] = '\0';
        std::string zone = zone_from_path(link);
        if (!zone.empty()) return zone;
    }
    if (FILE* f = std::fopen("/etc/timezone", "r")) {
        char line[128] = {};
        const bool got = std::fgets(line, sizeof line, f) != nullptr;
        std::fclose(f);
        std::string zone = got ? std::string(line) : std::string();
        while (!zone.empty() && (zone.back() == '\n' || zone.back() == '\r' || zone.back() == ' ')) zone.pop_back();
        if (!zone.empty()) return zone;
    }
    return "Etc/Unknown";
}

// Builds the rule from the host zone for 1970..kLastRuleYear, the span the Windows rule covers. The zone is sampled once a day and each
// change is narrowed to its second; a change and its reversal inside one day would be missed, which tzdata has no zone doing.
bool build_host_rule(RuleImage& img, std::string& name) {
    tzset();
    name = host_zone_name();
    const int64_t end = days_from_civil(kLastRuleYear + 1, 1, 1) * kSecondsPerDay;

    std::vector<HostType> types;
    std::vector<HostTransition> trans;
    HostType cur{};
    if (!local_type_at(0, &cur)) return false;
    const int first_ty = find_or_add(types, cur.utoff, cur.isdst, cur.abbr);
    for (int64_t t = 0; t < end;) {
        const int64_t next = std::min(t + kSecondsPerDay, end);
        HostType probe{};
        if (!local_type_at(next, &probe)) return false;
        if (same_type(probe, cur)) {
            t = next;
            continue;
        }
        int64_t lo = t;      // still `cur`
        int64_t hi = next;   // already changed
        while (hi - lo > 1) {
            const int64_t mid = lo + (hi - lo) / 2;
            HostType m{};
            if (!local_type_at(mid, &m)) return false;
            if (same_type(m, cur)) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        if (!local_type_at(hi, &cur)) return false;
        const int ty = find_or_add(types, cur.utoff, cur.isdst, cur.abbr);
        trans.push_back({hi, ty});
        if (trans.size() > static_cast<size_t>(kChangeRoom) || types.size() > static_cast<size_t>(kTypeRoom)) return false;
        t = hi;
    }
    return assemble_rule(std::move(types), std::move(trans), first_ty, img);
}
#endif

}  // namespace

void make_utc_rule(uint8_t* out) {
    static constexpr std::string_view kName("UTC", 4);   // with its final zero
    auto image = std::make_unique<RuleImage>();
    image->types = 1;
    image->letters = static_cast<int32_t>(kName.copy(image->letter, kName.size()));
    std::memcpy(out, image.get(), kRuleSize);
}

bool make_host_rule(uint8_t* out, std::string* name_out) {
    auto img = std::make_unique<RuleImage>();
    std::string name;
    if (build_host_rule(*img, name)) {
        std::memcpy(out, img.get(), kRuleSize);
        if (name_out) *name_out = name;
        return true;
    }
    make_utc_rule(out);
    if (name_out) *name_out = "UTC";
    return false;
}

bool to_calendar(const uint8_t* rule, int64_t posix, CalendarTime* cal, CalendarAdditionalInfo* info) {
    RuleImage own;
    const std::optional<RuleView> view = take_rule(rule, own);
    const OffsetType* const type = view ? view->in_force(posix) : nullptr;
    int64_t shown;   // what the local clock shows, as seconds since its own 1970
    if (!cal || !info || !type || __builtin_add_overflow(posix, int64_t{type->seconds_east}, &shown)) return false;

    const Date date(floor_div(shown, kSecondsPerDay));
    if (date.year != static_cast<int16_t>(date.year)) return false;
    const int second = static_cast<int>(floor_mod(shown, kSecondsPerDay));

    *cal = {.year = static_cast<int16_t>(date.year),
            .month = static_cast<int8_t>(date.month),
            .day = static_cast<int8_t>(date.day),
            .hour = static_cast<int8_t>(second / 3600),
            .minute = static_cast<int8_t>(second / 60 % 60),
            .second = static_cast<int8_t>(second % 60),
            .pad = 0};
    *info = {.day_of_week = static_cast<uint32_t>(date.weekday),
             .day_of_year = static_cast<uint32_t>(date.year_day),
             .tz_name = {},
             .is_dst = type->daylight != 0,
             .utc_offset = type->seconds_east};
    view->name(*type).copy(info->tz_name, sizeof info->tz_name);
    return true;
}

// A local time can only come from one of the rule's offsets: each is tried, and counts when it is in force at the time it leads to.
int to_posix(const uint8_t* rule, const CalendarTime& cal, int64_t out[2]) {
    const bool on_calendar = cal.month >= 1 && cal.month <= 12 && cal.day >= 1 && cal.day <= 31;
    if (!out || !on_calendar) return 0;
    RuleImage own;
    const std::optional<RuleView> view = take_rule(rule, own);
    if (!view) return 0;

    const int64_t shown = clock_seconds(cal);
    int64_t times[kTypeRoom];
    int64_t* end = times;
    for (const OffsetType& type : view->types()) {
        const int64_t t = shown - type.seconds_east;
        const OffsetType* const actual = view->in_force(t);
        if (actual && actual->seconds_east == type.seconds_east) *end++ = t;
    }
    std::sort(times, end);
    end = std::unique(times, end);   // types that differ only in name or DST flag lead to the same time
    const int count = static_cast<int>(std::min<ptrdiff_t>(end - times, 2));
    std::copy_n(times, count, out);
    return count;
}

}  // namespace nxrt::services::tz
