// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, achievements (pkp_achievements.h; the list is pkp_achievements_table.h). Every kEvery seconds of play the counts below are
// read from the save in memory, one a frame on the game thread, and compared with the targets when the last one is in.
//
// When: play mode says the game is in play, and the save is the player's own in their own world: not in a world server or client launch
// ([pkp] world_mode), not as a Link Play visitor, not on Cloud Island. The wait starts again whenever one of these ends, so nothing is
// read at the title or right after a save is loaded.
//
// The file: <save dir>/achievements.ini, [achievements] <account folder name>.<id> = the time it was earned (seconds since 1970, UTC).
// One line each, so lines of other saves and ids this build does not know stay as they are. An achievement is earned once: a count that
// drops later (spent coins) does not take it back. Every write holds all of this save's lines, so one that failed is made good by the next.
// Written off the frame, a thread per write, at least a pass apart (as pkp_play_time.cpp). A file that is there but cannot be read is not
// written over: nothing is kept then, and the game goes on.
#include "ui/pkp_achievements.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_files.h"
#include "core/pkp_settings.h"
#include "core/pkp_strings.h"
#include "nxrt/file_write.h"
#include "nxrt/ini_edit.h"
#include "nxrt/log.h"
#include "nxrt/notices.h"
#include "nxrt/text.h"

namespace nxrt::games::pkp {
namespace {

using achievements::Entry;
using Clock = std::chrono::steady_clock;

constexpr const char* kTag = "pkp";
constexpr const char* kFileName = "achievements.ini";   // the launcher (achievements.rs) and the phone app (Achievements.kt) read it
constexpr const char* kSection = "achievements";
constexpr auto kEvery = std::chrono::seconds(5);
constexpr double kNoticeSeconds = 6.0;

// What the game counts. The rows of the table name these.
enum class Metric : uint8_t { PlayHours, Items, CreaturesMet, CreatureList, Habitats, Dishes, Recipes, Moves, Emotes, PhotoFrames, Coins, Count };
constexpr size_t kMetrics = static_cast<size_t>(Metric::Count);

struct Row {
    Metric metric;
    Entry entry;
};
constexpr Row kRows[] = {
#define ACHIEVEMENT(metric, id, title, goal, target) {Metric::metric, {id, title, goal, target}},
#include "ui/pkp_achievements_table.h"
#undef ACHIEVEMENT
};
constexpr int kCount = static_cast<int>(std::size(kRows));

struct State {
    uint64_t base = 0;
    bool on = false;                  // counts are read
    bool file_ok = false;             // achievements.ini was read, or there is none yet
    bool first = true;                // no pass has ended yet: what it finds was there before
    std::string path, account;        // the file, and this save's part of its keys (save_files::account_key)
    int64_t earned_at[kCount] = {};   // 0: not earned
    uint32_t counts[kMetrics] = {};
    size_t metric = 0;                // the pass: the next count to read
    Clock::time_point next{};         // and when it goes on
    std::thread writer;
} g;
std::atomic<bool> g_in_play{false};   // play mode's frame says it on the main thread

// ---- the counts ----

// How many of the records of ids first..last (`stride` bytes each, id 0 at `at`) have a bit of `mask` in their first byte.
bool count_flags(uint64_t at, uint32_t first, uint32_t last, uint64_t stride, uint8_t mask, uint32_t* out) {
    if (!guest::ok(at + first * stride, (last - first) * stride + 1)) return false;
    *out = 0;
    for (uint32_t id = first; id <= last; ++id) *out += (guest::rd<uint8_t>(at + id * stride) & mask) != 0;
    return true;
}

// Items obtained. Learned hairstyles and looks are bits of hidden items in the same list: not things the player found.
bool count_items(uint64_t save, uint32_t* out) {
    constexpr uint8_t kObtained = 0x11;   // bit 0 or bit 4, as the game's own known tests
    const uint64_t at = save + layout::kSaveItemHistory;
    uint32_t all = 0, hair = 0, looks = 0;
    if (!count_flags(at, 1, layout::kItemHistoryMax - 1, 1, kObtained, &all) ||
        !count_flags(at, layout::kHairItemFirst, layout::kHairItemFirst + layout::kHairItemCount - 1, 1, kObtained, &hair) ||
        !count_flags(at, layout::kLookItemFirst, layout::kLookItemFirst + layout::kLookItemCount - 1, 1, kObtained, &looks))
        return false;
    *out = all - hair - looks;
    return true;
}

// Creatures whose friend record holds the player's own user id (layout::kFriendUserId).
bool count_met(uint64_t save, uint32_t* out) {
    static constexpr uint8_t kNoId[layout::kUserIdSize] = {};
    uint8_t own[layout::kUserIdSize];
    const uint64_t at = save + layout::kFriendOwn;
    if (!guest::read(save + layout::kOwnUserId, own, sizeof own) || !guest::ok(at, layout::kFriendCount * layout::kFriendSize)) return false;
    *out = 0;
    if (!std::memcmp(own, kNoId, sizeof own)) return true;
    for (uint32_t chara = 0; chara < layout::kFriendCount; ++chara) {
        const uint64_t id = at + chara * layout::kFriendSize + layout::kFriendUserId;
        *out += !std::memcmp(reinterpret_cast<const void*>(id), own, sizeof own);
    }
    return true;
}

bool count_hours(uint64_t save, uint32_t* out) {
    double s = 0;
    if (!guest::read(save + layout::kSavePlayTime, s) || !std::isfinite(s) || s < 0) return false;
    *out = static_cast<uint32_t>(std::min(s / 3600, 1e6));
    return true;
}

// False when the save's data is not there to read.
bool read_count(Metric m, uint64_t save, uint32_t* out) {
    switch (m) {
    case Metric::PlayHours: return count_hours(save, out);
    case Metric::Items: return count_items(save, out);
    case Metric::CreaturesMet: return count_met(save, out);
    case Metric::CreatureList: return count_flags(save + layout::kSaveDex, 1, layout::kDexMax, 1, 0x02, out);
    case Metric::Habitats: return count_flags(save + layout::kHabitatHistory, 1, layout::kHabitatMax, layout::kHabitatHistorySize, 0x02, out);
    case Metric::Dishes: return count_flags(save + layout::kSaveCooking, 1, layout::kCookingMax, 1, 0x01, out);
    case Metric::Recipes:
        return count_flags(save + layout::kSaveRecipes + layout::kRecipeFlags, 1, layout::kRecipeMax, layout::kRecipeSize, layout::kRecipeKnown, out);
    case Metric::Moves:
        return count_flags(save + layout::kSaveSkillHistory + layout::kSkillHistoryLearned, 1, layout::kSkillIdMax, layout::kSkillHistorySize, 0x01, out);
    case Metric::Emotes: return count_flags(save + layout::kSaveEmotes, 1, layout::kEmoteIdMax, 1, 0x01, out);
    case Metric::PhotoFrames: return count_flags(save + layout::kSavePhotoFrames, 1, layout::kPhotoFrameCount - 1, 1, 0x01, out);
    case Metric::Coins: return guest::read(save + layout::kSaveMoney, *out);
    case Metric::Count: break;
    }
    return false;
}

// The save root while the player is in their own world with their own save, else 0.
uint64_t own_save() {
    const uint64_t game = guest::deref(g.base + layout::kGameState);
    uint8_t session = 0, stage = 0;
    if (!game || !guest::read(game + layout::kStateSession, session) || !guest::read(game + layout::kStateStage, stage)) return 0;
    if ((session & layout::kSessionVisitor) || stage == layout::kStageCloudIsland) return 0;
    return guest::deref(g.base + layout::kSaveRoot);
}

// ---- the file ----

// The file's text; an empty one when there is no file. False when it is there and cannot be read.
bool read_file(const std::string& path, std::string* text) {
    const std::filesystem::path p = save_files::from_u8(path);
    std::error_code ec;
    if (!std::filesystem::exists(p, ec)) return !ec;
    std::ifstream in{p, std::ios::binary};
    if (!in) return false;
    text->assign(std::istreambuf_iterator<char>(in), {});
    return true;
}

// This save's lines: <account>.<id> = <time>. The account is in the key, so the section needs no look; a value that is no time is no line.
void load(const std::string& file) {
    const std::string_view text = file;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, end - at);
        at = end + 1;
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = text::trim(line.substr(0, eq)), value = text::trim(line.substr(eq + 1));
        if (key.size() <= g.account.size() || !key.starts_with(g.account) || key[g.account.size()] != '.') continue;
        int64_t when = 0;
        std::from_chars(value.data(), value.data() + value.size(), when);
        for (int i = 0; i < kCount; ++i)
            if (when > 0 && key.substr(g.account.size() + 1) == kRows[i].entry.id) g.earned_at[i] = when;
    }
}

using Lines = std::vector<std::pair<std::string, int64_t>>;

void write_lines(const std::string& path, const Lines& lines) {
    std::string text, err = "it cannot be read";
    if (read_file(path, &text)) {
        for (const auto& [key, when] : lines) text = ini_set_value(text, kSection, key, std::to_string(when));
        if (write_file_atomic(path, text, &err)) return;
    }
    NXLOG_W(kTag, "achievements: %s not written: %s", kFileName, err.c_str());
}

void save_earned() {
    if (!g.file_ok) return;
    Lines lines;
    for (int i = 0; i < kCount; ++i)
        if (g.earned_at[i]) lines.emplace_back(g.account + "." + kRows[i].entry.id, g.earned_at[i]);
    if (g.writer.joinable()) g.writer.join();
    g.writer = std::thread(&write_lines, g.path, std::move(lines));
}

// ---- the pass ----

// Every count is in: what reached its target now is earned, kept and told. The first pass of a run may find many at once (a save played
// before this build, or on another device): one message for all of them. Later each has its own, under its own source so none replaces another.
void pass_done() {
    const bool first = std::exchange(g.first, false);
    std::vector<const Entry*> reached;
    for (int i = 0; i < kCount; ++i) {
        const Entry& e = kRows[i].entry;
        if (g.earned_at[i] || g.counts[static_cast<size_t>(kRows[i].metric)] < e.target) continue;
        g.earned_at[i] = static_cast<int64_t>(std::time(nullptr));
        reached.push_back(&e);
        NXLOG_I(kTag, "achievements: %s earned", e.id);
    }
    if (reached.empty()) return;
    save_earned();
    if (first && reached.size() > 1) {
        notices::post("pkp.achievements", strings::fmt(g.base, strings::Str::AchievementsFromSave, reached.size()), kNoticeSeconds);
        return;
    }
    for (const Entry* e : reached)
        notices::post(std::string("pkp.achievements.") + e->id, strings::fmt(g.base, strings::Str::AchievementEarned, e->title), kNoticeSeconds);
}

void wait_again() {
    g.metric = 0;
    g.next = Clock::now() + kEvery;
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    g.path = save_files::u8(save_files::save_dir() / kFileName);
    g.account = save_files::account_key();
    std::string text;
    g.file_ok = read_file(g.path, &text);
    if (g.file_ok) load(text);   // with the switch off too: the tab still shows what was earned
    else NXLOG_W(kTag, "achievements: %s cannot be read, nothing is kept in this run", kFileName);
    g.on = settings::get_bool(settings::Key::Achievements) && settings::get_str(settings::Key::WorldMode) == "off";
    NXLOG_I(kTag, "achievements: %s", g.on ? "on" : "off");
}

void remove() {
    if (g.writer.joinable()) g.writer.join();
    g = State{};
    g_in_play.store(false);
}

void frame(bool in_game, double, play::GameFrame*) { g_in_play.store(in_game, std::memory_order_relaxed); }

// The game thread, once a frame: one count of the pass, or nothing.
void game_frame(::Ctx*) {
    if (!g.on) return;
    if (!g_in_play.load(std::memory_order_relaxed)) return wait_again();
    if (Clock::now() < g.next) return;
    const uint64_t save = own_save();
    if (!save || !read_count(static_cast<Metric>(g.metric), save, &g.counts[g.metric])) return wait_again();
    if (++g.metric < kMetrics) return;
    wait_again();
    pass_done();
}

}  // namespace

const Feature kAchievementsFeature = {
    .name = "achievements", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

namespace achievements {

int count() { return kCount; }
const Entry& at(int i) { return kRows[i].entry; }
uint32_t progress(int i) { return std::min(g.counts[static_cast<size_t>(kRows[i].metric)], kRows[i].entry.target); }
bool earned(int i) { return g.earned_at[i] != 0; }

}  // namespace achievements

}  // namespace nxrt::games::pkp
