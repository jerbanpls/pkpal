// SPDX-License-Identifier: GPL-3.0-or-later
// World server: talks run by the server (pkp_world_talks.h).
#include "world/server/pkp_world_talks.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_actions.h"
#include "world/server/pkp_world_talk_lanes.h"
#include "world/server/pkp_world_talk_remote.h"
#include "world/server/pkp_world_talk_window.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::server::talks {
namespace {

using proto::kTag;
namespace L = layout;
constexpr unsigned kLanes = L::kTalkLanes;
constexpr uint32_t kIdle = 9;                    // runner states >= 9 are idle
static_assert(kLanes == talk_window::kLanes, "one live window per lane");
static_assert(kPlaces == 1 + talk_lanes::kImages, "place 0 is lane 0, the others lane 1's images");
constexpr std::array<unsigned, kPlaces> kPlaceOrder = {1, 2, 3, 0};   // lane 1's images first (the game's own events use lane 0)

enum class CmdKind : uint8_t { Window, Server, Stub, Remote, Cue, Other };

constexpr uint32_t kCmdWindow[] = {0x03, 0x04, 0x1e, 0x68, 0xa4, 0xb3};
constexpr uint32_t kCmdServer[] = {0x79, 0x7e};
constexpr uint32_t kCmdStub[] = {0x44, 0x76, 0x82, 0x83};
constexpr uint32_t kCmdRemote[] = {0x05, 0x25, 0x26, 0x29, 0x2a, 0x2b, 0x39, 0x3a, 0x42, 0x43, 0x4a, 0x4b, 0x57, 0x65,
                                   0x71, 0x81, 0x88, 0x8a, 0x8b, 0x8c, 0x8d, 0x8e, 0x97, 0x9b, 0xad, 0xca, 0xcf};
constexpr uint32_t kCmdCue[] = {0x06, 0x07, 0x08, 0x0a, 0x1a, 0x1b, 0x59, 0x5a, 0x5b, 0x60, 0x61, 0x62, 0x64, 0x6d};
constexpr uint64_t kCmdArgsOff = 8, kCmdCountOff = 0x10;
uint64_t g_cues = 0;

template <size_t N>
bool cmd_in(const uint32_t (&set)[N], uint32_t id) { return std::find(std::begin(set), std::end(set), id) != std::end(set); }

CmdKind cmd_kind(uint32_t id) {
    if (cmd_in(kCmdWindow, id)) return CmdKind::Window;
    if (cmd_in(kCmdServer, id)) return CmdKind::Server;
    if (cmd_in(kCmdStub, id)) return CmdKind::Stub;
    if (cmd_in(kCmdRemote, id)) return CmdKind::Remote;
    if (cmd_in(kCmdCue, id)) return CmdKind::Cue;
    return CmdKind::Other;
}

const char* cmd_kind_name(CmdKind k) {
    switch (k) {
        case CmdKind::Window: return "window";
        case CmdKind::Server: return "server";
        case CmdKind::Stub: return "stub";
        case CmdKind::Remote: return "remote";
        case CmdKind::Cue: return "cue";
        case CmdKind::Other: return "other";
    }
    return "?";
}

bool fill_cue_image(uint64_t track, uint64_t cmd, proto::Present* p) {
    const uint64_t runner = guest::rd<uint64_t>(track + L::kTrackRunner);
    if (!guest::ok(runner, proto::kRunnerImage) || track < runner || track + proto::kTrackBytes > runner + proto::kRunnerImage) return false;
    p->ui_track = static_cast<uint32_t>(track - runner);
    const uint64_t args = guest::rd<uint64_t>(cmd + kCmdArgsOff);
    p->ui_argc = guest::rd<uint32_t>(cmd + kCmdCountOff);
    const size_t k = std::min<size_t>(p->ui_argc, proto::kUiArgsMax) * 8;
    if (args && k && guest::ok(args, k)) p->ui_args.assign(reinterpret_cast<const uint8_t*>(args), reinterpret_cast<const uint8_t*>(args) + k);
    p->ui_image.assign(reinterpret_cast<const uint8_t*>(runner), reinterpret_cast<const uint8_t*>(runner) + proto::kRunnerImage);
    return true;
}

unsigned lane_of(unsigned place) { return place ? 1 : 0; }

struct Talk {
    uint32_t id = 0;
    unsigned slot = 0, place = 0;
    uint16_t chara = 0, client_actor = 0, actor_id = 0;
    int lane = -1;
    double asked_s = 0, started_s = 0, wait_s = 0, orphan_s = 0;
    uint32_t wait_seq = 0;
    bool seen_busy = false, told_queued = false, orphan = false, forced = false, skip_set = false;
    std::string orphan_why;
    std::map<uint32_t, uint64_t> cmds;   // command id -> dispatches
    uint64_t last_track = 0, last_cmd = 0, ticks = 0;
    unsigned answered = 0, defaulted = 0;
    uint64_t last_trace = ~0ull, trace_repeats = 0;   // the dispatcher trace (command, steps, result) and how often it repeated
    uint64_t camera_ends = 0;                         // lane 1 event-camera moves ended here (end_camera_move)
    double changed_s = 0, stall_logged_s = 0;         // the dispatcher trace last changed (kStallSeconds), the stall line last logged
    uint32_t cur_cmd = 0;                             // the command that trace names
    talk_remote::WaitState remote_wait;
    uint32_t remote_seq = 0;
};

uint64_t g_base = 0;
// shared (g_mu)
std::mutex g_mu;
std::vector<std::pair<unsigned, proto::Intent>> g_asks_in;
std::vector<std::pair<unsigned, proto::Answer>> g_answers_in;
std::vector<std::pair<unsigned, std::string>> g_gone_in;
std::array<std::string, players::kSlots> g_names_in;
std::vector<Out> g_out;
std::vector<std::string> g_status;
// game thread
std::deque<Talk> g_queue;
std::array<std::optional<Talk>, kPlaces> g_places;
std::array<int, kLanes> g_live = {0, -1};   // the place whose talk is in the lane now (lane 0: place 0; lane 1: the image loaded, -1 none)
std::array<std::string, players::kSlots> g_names;
std::array<bool, kLanes> g_tick_in{}, g_dispatch_in{}, g_dispatch_orig{};
uint32_t g_ids = 0;
uint64_t g_started = 0, g_ended = 0, g_refused = 0, g_act_fail = 0;
unsigned g_most = 0;   // most talks running at once
double g_status_s = 0;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string who(unsigned slot) { return g_names[slot].empty() ? "slot " + std::to_string(slot) : g_names[slot] + " (slot " + std::to_string(slot) + ")"; }

uint64_t runners() { return guest::deref(g_base + L::kEventRunners); }
uint64_t queue() { return guest::deref(g_base + L::kEventQueue); }
uint64_t runner(unsigned lane) {
    const uint64_t er = runners();
    return er ? er + lane * L::kRunnerSize : 0;
}

// The talk in the lane now (lane 1: the one whose image is loaded), or null.
Talk* live(unsigned lane) {
    if (lane >= kLanes || g_live[lane] < 0) return nullptr;
    auto& p = g_places[static_cast<unsigned>(g_live[lane])];
    return p ? &*p : nullptr;
}

Talk* by_id(uint32_t id) {
    for (auto& p : g_places)
        if (p && p->id == id) return &*p;
    return nullptr;
}

unsigned running() {
    unsigned n = 0;
    for (const auto& p : g_places) n += p ? 1 : 0;
    return n;
}

struct LaneState {
    uint32_t now = kIdle, next = kIdle, pending = 0;
    uint16_t event = 0;
    bool busy() const { return now < kIdle || next < kIdle || pending; }
};
LaneState lane_state(unsigned lane) {
    LaneState s;
    const uint64_t r = runner(lane), q = queue();
    if (!guest::ok(r, L::kRunnerSize) || !guest::ok(q + lane * L::kQueueSlot, L::kQueuePending + 4)) return s;
    s.now = guest::rd<uint32_t>(r + L::kRunnerNow);
    s.next = guest::rd<uint32_t>(r + L::kRunnerNext);
    s.event = guest::rd<uint16_t>(r + L::kRunnerEvent);
    s.pending = guest::rd<uint32_t>(q + lane * L::kQueueSlot + L::kQueuePending);
    return s;
}
std::string lane_line(unsigned lane) {
    const LaneState s = lane_state(lane);
    char t[96];
    std::snprintf(t, sizeof t, "runner state %u asked %u event %u, %u pending", s.now, s.next, s.event, s.pending);
    return t;
}
// What the places hold, for the log lines: "place 1 talk 3, place 2 free, ...".
std::string places_line() {
    std::string s;
    for (unsigned p = 0; p < kPlaces; ++p) {
        s += (p ? ", place " : "place ") + std::to_string(p) + (g_places[p] ? " talk " + std::to_string(g_places[p]->id) : " free");
    }
    return s + "; lane 0 " + lane_line(0);
}

// The lane a runner pointer is, or -1.
int lane_of_runner(uint64_t r) {
    const uint64_t er = runners();
    if (!er || r < er) return -1;
    const uint64_t d = r - er;
    return d % L::kRunnerSize == 0 && d / L::kRunnerSize < kLanes ? static_cast<int>(d / L::kRunnerSize) : -1;
}

void emit(unsigned slot, const proto::Present& p) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_out.push_back({slot, p});
}

// Speaker-only: every Present goes exclusively to the speaking player (t.slot).
void present(const Talk& t, proto::Present p) {
    p.talk = t.id;
    p.causer = static_cast<uint8_t>(t.slot);
    p.lane = static_cast<uint8_t>(t.lane < 0 ? 0xff : t.lane);
    p.chara = t.chara;
    p.flags = 0;
    emit(t.slot, p);
}

void end_present(const Talk& t, const std::string& why) {
    proto::Present p;
    p.type = proto::PresentType::End;
    p.why = why;
    present(t, p);
}

// What the talks' windows showed: a Present each, for its talk.
void route_shown() {
    for (talk_window::Shown& s : talk_window::take()) {
        Talk* t = by_id(s.talk);
        if (!t) {
            NXLOG_I(kTag, "talks: talk %u's window %s with the talk gone: dropped", s.talk, proto::present_name(s.type));
            continue;
        }
        proto::Present p;
        p.type = s.type;
        p.seq = s.seq;
        p.mode = s.mode;
        p.msg = std::move(s.msg);
        p.choice_kinds = std::move(s.kinds);
        p.choice_ids = std::move(s.ids);
        std::memcpy(p.choice_tail, s.tail, sizeof p.choice_tail);
        p.value = s.value;
        p.texts = std::move(s.texts);
        present(*t, std::move(p));
    }
}

std::string cmds_line(const Talk& t) {
    std::string s;
    char b[32];
    for (const auto& [id, n] : t.cmds) {
        std::snprintf(b, sizeof b, "%s0x%x x%llu", s.empty() ? "" : ", ", id, static_cast<unsigned long long>(n));
        s += b;
    }
    return s.empty() ? "none" : s;
}

// The talk in `place` ends (its lane-1 image is in lane 1 now, when it has one).
void end(unsigned place, const std::string& why) {
    route_shown();
    Talk& t = *g_places[place];
    const unsigned lane = lane_of(place);
    const std::string census = talk_window::census(t.id);
    // Work the talk's lane still holds goes away with it: a follow-up its own callback queued (the appraisal, cb 48 0x496080, queues
    // 0xdf3 / 0xdf4 then 0xf07) is lost here. Named, so a tester log shows what ended under what.
    if (lane_state(lane).busy())
        NXLOG_W(kTag, "talks: talk %u ends (%s) while its lane %u still has work (%s): that work is dropped with the talk", t.id, why.c_str(), lane,
                lane_line(lane).c_str());
    if (t.skip_set) {
        const uint64_t r = runner(lane);
        if (guest::ok(r, L::kRunnerSize)) guest::wr<uint16_t>(r + L::kRunnerSkip, guest::rd<uint16_t>(r + L::kRunnerSkip) & ~uint16_t{1});
    }
    talk_window::unbind(t.id);
    route_shown();
    ++g_ended;
    NXLOG_I(kTag, "talks: talk %u of %s with resident %u in place %u (lane %u) over after %.1f s: %s; %llu ticks, %u answers (%u by default)%s; "
                  "commands: %s; window: %s; lane now %s",
            t.id, who(t.slot).c_str(), t.chara, place, lane, now_s() - t.started_s, why.c_str(), static_cast<unsigned long long>(t.ticks), t.answered,
            t.defaulted, t.orphan ? (", orphaned: " + t.orphan_why).c_str() : "", cmds_line(t).c_str(), census.c_str(), lane_line(lane).c_str());
    end_present(t, why);
    g_places[place].reset();
    if (place) {
        talk_lanes::forget(place - 1);
        // Lane 1 back on its idle image: an ended talk's runner and queue must not stay in lane 1, where nothing ticks them (#1275: "lane 1
        // holds event 3847 for 95 s", the appraisal's 0xf07 behind 0xdf4) and the game's lane-1 readers see a busy lane.
        const bool idle = talk_lanes::load_idle();
        NXLOG_I(kTag, "talks: lane 1 %s after talk %u (place %u) ended: %s", idle ? "back on its idle image" : "NOT reset (no idle image)", t.id, place,
                lane_line(1).c_str());
    }
}

void orphan(Talk& t, const std::string& why) {
    if (t.orphan) return;
    t.orphan = true;
    t.orphan_s = now_s();
    t.orphan_why = why;
    NXLOG_I(kTag, "talks: talk %u of %s in place %u orphaned (%s): its waits get their default answers and the runner's skip bit is set; it must "
                  "end within %.0f s",
            t.id, who(t.slot).c_str(), t.place, why.c_str(), kOrphanSeconds);
}

void set_skip(Talk& t, uint64_t r) {
    if (!t.orphan || !guest::ok(r, L::kRunnerSize)) return;
    const uint16_t f = guest::rd<uint16_t>(r + L::kRunnerSkip);
    if (!(f & 1)) {
        guest::wr<uint16_t>(r + L::kRunnerSkip, static_cast<uint16_t>(f | 1));
        t.skip_set = true;
    }
}

// A runner tick or queue dispatch of a lane with our talk: the original inside the causer's scope (body in the lane's PM slot).
uint64_t scoped(::Ctx* c, Talk& t, unsigned lane, std::array<bool, kLanes>& guard, uint64_t fn, uint64_t a0, uint64_t a1) {
    uint64_t r = 0;
    std::string why;
    guard[lane] = true;
    // Only x0 / x1 set: the other argument registers keep the caller's values, as in the game's own call.
    const bool ok = actions::act(c, t.slot, lane, "talk", [&] { r = guest::call_n<2>(c, g_base + fn, {a0, a1}); }, &why);
    if (!ok) {
        if (++g_act_fail <= 5 || g_act_fail % 600 == 0)
            NXLOG_W(kTag, "talks: talk %u lane %u: no acting scope for %s (%s): the lane ran with the server's own body (%llu)", t.id, lane,
                    who(t.slot).c_str(), why.c_str(), static_cast<unsigned long long>(g_act_fail));
        r = guest::call_n<2>(c, g_base + fn, {a0, a1});
        orphan(t, "no acting scope: " + why);
    }
    guard[lane] = false;
    return r;
}

int on_runner_tick(::Ctx* c, uint64_t, void*) {
    if (!g_base) return 0;
    const int lane = lane_of_runner(c->x[0]);
    if (lane < 0 || g_tick_in[lane]) return 0;
    Talk* t = live(static_cast<unsigned>(lane));
    if (!t) return 0;
    ++t->ticks;
    set_skip(*t, c->x[0]);
    c->x[0] = scoped(c, *t, static_cast<unsigned>(lane), g_tick_in, L::kRunnerTick, c->x[0], 0);
    return 1;
}

int on_queue_dispatch(::Ctx* c, uint64_t, void*) {
    if (!g_base) return 0;
    const unsigned lane = static_cast<unsigned>(c->x[1]);
    if (lane >= kLanes || g_dispatch_in[lane]) return 0;
    Talk* t = live(lane);
    if (!t) return 0;
    c->x[0] = scoped(c, *t, lane, g_dispatch_in, L::kQueueDispatch, c->x[0], lane);
    return 1;
}

// A message held at step 1 (layout kLaneStates / kRunnerHoldMotion): which of its two holds is up, from the next log.
void log_hold(::Ctx* c, const Talk& t, unsigned lane, uint64_t runner) {
    const uint64_t states = guest::rd<uint64_t>(g_base + L::kLaneStates);
    const uint64_t st = states ? states + lane * L::kLaneStateStride : 0;
    const int mode = st && guest::ok(st + L::kLaneStateMode, 4) ? guest::rd<int32_t>(st + L::kLaneStateMode) : -1;
    const int busy = st && guest::ok(st + L::kLaneStateBusy, 1) ? guest::rd<uint8_t>(st + L::kLaneStateBusy) : -1;
    const uint32_t hold = guest::rd<uint32_t>(runner + L::kRunnerHoldMotion);
    const uint64_t pm = guest::rd<uint64_t>(g_base + L::kPlayerManager);
    const uint64_t body = pm ? guest::rd<uint64_t>(pm + L::kManagerPlayer + (lane ? 8 : 0)) : 0;
    long long motion = -1;
    if (body && ((hold - 1) & 0xffff) < 2000) motion = static_cast<long long>(guest::call(c, g_base + L::kBodyMotion, body) & 0xffff);
    NXLOG_I(kTag, "talks: talk %u lane %u message held at step 1 (%llu repeats): lane state mode %d busy %d (holds when mode 1 and busy); "
            "hold motion %u, body 0x%llx motion %lld (holds when equal)", t.id, lane, static_cast<unsigned long long>(t.trace_repeats), mode,
            busy, hold, static_cast<unsigned long long>(body), motion);
}

// A message on a lane other than 0 waits at step 1 for that slot's event camera to finish its move (layout kLaneStates), and offline
// the game ticks only slot 0's camera, so it never does (run 6). The server has no view: the move is ended here (its busy byte
// cleared) before the message's step 1 runs. Each client moves its own camera. Camera script commands are cues (not run here);
// the line names the command and the talk's commands run so far, to show what started the move.
void end_camera_move(Talk& t, unsigned lane, uint64_t track, uint32_t command) {
    if (lane == 0 || guest::rd<uint32_t>(track + L::kTrackStep) != 1) return;
    const uint64_t states = guest::rd<uint64_t>(g_base + L::kLaneStates);
    if (!states) return;
    const uint64_t st = states + lane * L::kLaneStateStride;
    if (!guest::ok(st + L::kLaneStateBusy, 1) || guest::rd<int32_t>(st + L::kLaneStateMode) != 1 || !guest::rd<uint8_t>(st + L::kLaneStateBusy))
        return;
    guest::wr<uint8_t>(st + L::kLaneStateBusy, 0);
    if (++t.camera_ends <= 3 || t.camera_ends % 100 == 0)
        NXLOG_I(kTag, "talks: talk %u lane %u: slot %u's event camera move ended by the server at command 0x%x (nothing ticks that camera here; "
                "%llu so far this talk, %zu distinct commands run before), so the message goes on", t.id, lane, lane, command,
                static_cast<unsigned long long>(t.camera_ends), t.cmds.size());
}

// The script dispatcher: every command of a talk's lane counted; a new (track, command) pair is a Cue. The dispatch itself runs here
// (under a guard) so its result and the track's step (the message body's step machine) are logged whenever they change: where a
// command waits shows in the log. Stub, remote-UI, and camera/fade cue commands do not run on the headless server.
int on_dispatch(::Ctx* c, uint64_t, void*) {
    if (!g_base) return 0;
    const uint64_t track = c->x[0], cmd = c->x[1];
    if (!guest::ok(track + L::kTrackRunner, 8) || !guest::ok(cmd, 4)) return 0;
    const uint64_t r = guest::rd<uint64_t>(track + L::kTrackRunner);
    if (!guest::ok(r + L::kRunnerSlot, 1)) return 0;
    const unsigned lane = guest::rd<uint8_t>(r + L::kRunnerSlot);
    if (lane >= kLanes || g_dispatch_orig[lane]) return 0;
    Talk* tp = live(lane);
    if (!tp) return 0;
    Talk& t = *tp;
    const uint32_t id = guest::rd<uint32_t>(cmd);
    end_camera_move(t, lane, track, id);
    const uint32_t step0 = guest::rd<uint32_t>(track + L::kTrackStep);
    const CmdKind kind = cmd_kind(id);
    uint64_t ret = 0;
    if (kind == CmdKind::Remote && talk_remote::handles(id)) {
        proto::Present rp;
        bool emit_rp = false;
        ret = talk_remote::dispatch(c, g_base, t.id, t.chara, lane, r, cmd, id, &t.remote_seq, &t.remote_wait, now_s(), &rp, &emit_rp);
        if (emit_rp) present(t, std::move(rp));
    } else if (kind == CmdKind::Stub || kind == CmdKind::Remote) {
        NXLOG_I(kTag, "talks: talk %u lane %u %s command 0x%x ended immediately with 0", t.id, lane, cmd_kind_name(kind), id);
    } else if (kind == CmdKind::Cue) {
        proto::Present p;
        p.type = proto::PresentType::Cue;
        p.value = id;
        fill_cue_image(track, cmd, &p);
        ++g_cues;
        if (g_cues <= 20 || g_cues % 100 == 0)
            NXLOG_I(kTag, "talks: talk %u lane %u cue command 0x%x sent to speaker (%llu cues so far)", t.id, lane, id,
                    static_cast<unsigned long long>(g_cues));
        present(t, std::move(p));
    } else {
        g_dispatch_orig[lane] = true;
        ret = guest::call_n<2>(c, g_base + L::kScriptDispatch, {track, cmd});
        g_dispatch_orig[lane] = false;
    }
    const uint32_t step1 = guest::rd<uint32_t>(track + L::kTrackStep);
    const uint64_t trace = uint64_t{id} | uint64_t{step0 & 0xff} << 32 | uint64_t{step1 & 0xff} << 40 | (ret & 0xff) << 48;
    if (trace != t.last_trace) {
        NXLOG_I(kTag, "talks: talk %u lane %u command 0x%x (%s): step %u -> %u, dispatch says %llu (the previous state repeated %llu times)", t.id, lane,
                id, cmd_kind_name(kind), step0, step1, static_cast<unsigned long long>(ret & 0xff), static_cast<unsigned long long>(t.trace_repeats));
        t.last_trace = trace;
        t.trace_repeats = 0;
        t.changed_s = now_s();
        t.cur_cmd = id;
    } else ++t.trace_repeats;
    if (kind != CmdKind::Remote && step0 == 1 && step1 == 1 && (ret & 0xff) == 1 && (t.trace_repeats == 1 || t.trace_repeats % 600 == 60))
        log_hold(c, t, lane, r);
    c->x[0] = ret;
    ++t.cmds[id];
    if (track != t.last_track || cmd != t.last_cmd) {
        t.last_track = track;
        t.last_cmd = cmd;
        if (t.cmds[id] == 1)
            NXLOG_I(kTag, "talks: talk %u lane %u runs command 0x%x (%u) first (track 0x%llx, step %u)", t.id, lane, id, id,
                    static_cast<unsigned long long>(track), guest::rd<uint32_t>(track + L::kTrackStep));
        if (kind != CmdKind::Cue) {   // a cue command sent its own (playable) Cue above
            proto::Present p;
            p.type = proto::PresentType::Cue;
            p.value = id;
            present(t, p);
        }
    }
    return 1;   // the dispatch ran above
}

void refuse(unsigned slot, const proto::Intent& in, const std::string& why) {
    ++g_refused;
    NXLOG_I(kTag, "talks: talk intent %u from %s (resident %u) refused: %s", in.seq, who(slot).c_str(), in.chara, why.c_str());
    proto::Present p;
    p.type = proto::PresentType::End;
    p.why = why;
    p.talk = 0;
    p.causer = static_cast<uint8_t>(slot);
    p.lane = 0xff;
    p.chara = in.chara;
    emit(slot, p);
}

bool has_talk(unsigned slot) {
    for (const auto& p : g_places)
        if (p && p->slot == slot) return true;
    for (const Talk& t : g_queue)
        if (t.slot == slot) return true;
    return false;
}

// A place a new talk can start in: lane 1's images first (the idle image is taken the first time, while no lane-1 talk runs), then
// lane 0 when the game's own lane is idle. -1: none.
int free_place() {
    for (unsigned p : kPlaceOrder) {
        if (g_places[p]) continue;
        if (!p) {
            if (!lane_state(0).busy()) return 0;
            continue;
        }
        if (!talk_lanes::have_idle()) {
            bool lane1_used = false;
            for (unsigned q = 1; q < kPlaces; ++q) lane1_used = lane1_used || g_places[q].has_value();
            std::string why;
            if (lane1_used || !talk_lanes::take_idle(&why)) {
                NXLOG_I(kTag, "talks: lane 1's idle image not taken yet (%s)", lane1_used ? "a lane-1 talk runs" : why.c_str());
                continue;
            }
            NXLOG_I(kTag, "talks: lane 1's idle image taken (%s): new lane-1 talks start on it", lane_line(1).c_str());
        }
        return static_cast<int>(p);
    }
    return -1;
}

// The game's talk start for the causer's body on the place's lane (a lane-1 place on the idle image), then the contents notice (the
// press handler's own pair).
void start(::Ctx* c, Talk t, unsigned place) {
    const uint64_t actor = residents::actor_of(g_base, t.chara);
    if (!actor) {
        Talk gone = t;
        NXLOG_I(kTag, "talks: talk %u of %s: resident %u is gone from the server's stage", t.id, who(t.slot).c_str(), t.chara);
        end_present(gone, "the resident is not there");
        return;
    }
    const unsigned lane = lane_of(place);
    t.actor_id = guest::rd<uint16_t>(actor + L::kPlayerActorId);
    t.lane = static_cast<int>(lane);
    t.place = place;
    t.started_s = t.changed_s = now_s();
    if (lane == 1 && !talk_lanes::load_idle()) {
        NXLOG_W(kTag, "talks: talk %u of %s: lane 1's idle image could not be loaded: back to the queue", t.id, who(t.slot).c_str());
        g_queue.push_front(std::move(t));
        return;
    }
    const std::string before = lane_line(lane);
    {   // #1275 "no new creature bubble": a newcomer would take the appear (event 3708), not this talk start; these say which it is
        const uint64_t root = guest::deref(g_base + L::kSaveRoot);
        const int town = root && t.chara < L::kTownRecordBytes ? guest::rd<uint8_t>(root + L::kSaveTownFlags + t.chara) : -1;
        NXLOG_I(kTag, "talks: talk %u resident %u facts: town flag %d (0: not yet a resident of the town, a newcomer), target stage %d",
                t.id, t.chara, town, root && t.chara < L::kTownRecordBytes ? guest::rd<uint8_t>(root + L::kSaveTownTargets + t.chara) : -1);
    }
    g_places[place] = t;
    g_live[lane] = static_cast<int>(place);
    talk_window::bind(lane, t.id, g_names[t.slot]);
    const uint64_t ctx = guest::deref(guest::deref(g_base + L::kTalkCtxGot));
    uint64_t r = 0, notice = 0;
    std::string why;
    const bool ok = ctx && actions::act(c, t.slot, lane, "talk start", [&] {
        const uint64_t sp = guest::scratch(c, 0x200);
        guest::wr<uint16_t>(sp + 0x10, t.actor_id);
        r = guest::call_n<4>(c, g_base + L::kTalkStart, {ctx, lane, sp + 0x10, 1}, sp);
        if (!(r & 1)) return;
        const uint64_t gm = guest::deref(guest::deref(g_base + L::kGameManagerGot));
        const uint64_t contents = gm ? guest::deref(gm + L::kGameContents) : 0;
        if (contents) notice = 1 | (guest::call(c, g_base + L::kTalkedNotice, contents, sp + 0x10, 0, 0, 0, sp) << 1);
    }, &why);
    if (!ok || !(r & 1)) {
        if (ctx && ok) why = "the game's talk start said no (the selector: out of reach, or nothing to say)";
        else if (!ctx) why = "no talk context";
        NXLOG_I(kTag, "talks: talk %u of %s with resident %u (actor 0x%llx id 0x%x, client id 0x%x) in place %u (lane %u) not started: %s; lane %s",
                t.id, who(t.slot).c_str(), t.chara, static_cast<unsigned long long>(actor), t.actor_id, t.client_actor, place, lane, why.c_str(),
                lane_line(lane).c_str());
        talk_window::unbind(t.id);
        talk_window::take();
        g_places[place].reset();
        if (lane == 1) {
            talk_lanes::load_idle();
            g_live[1] = -1;
        }
        end_present(t, why);
        return;
    }
    ++g_started;
    g_most = std::max(g_most, running());
    NXLOG_I(kTag, "talks: talk %u of %s with resident %u (actor 0x%llx id 0x%x, client id 0x%x) started in place %u (lane %u%s) after %.1f s in the "
                  "queue (contents notice %s); lane before %s, now %s; %u talks run now",
            t.id, who(t.slot).c_str(), t.chara, static_cast<unsigned long long>(actor), t.actor_id, t.client_actor, place, lane,
            lane ? (", image " + std::to_string(place - 1)).c_str() : "", t.started_s - t.asked_s, notice ? "sent" : "not sent (no contents)",
            before.c_str(), lane_line(lane).c_str(), running());
    proto::Present p;
    p.type = proto::PresentType::Start;
    present(*g_places[place], p);
    if (lane == 1) {
        talk_lanes::save(place - 1);
        g_live[1] = -1;
        talk_window::release(1);
    }
}

void default_answer(Talk& t, const talk_window::Wait& w, const char* why) {
    proto::Answer a;
    a.talk = t.id;
    a.seq = w.seq;
    if (w.type == proto::PresentType::Choices) {
        a.type = proto::AnswerType::Choice;
        a.index = static_cast<uint8_t>(w.cancel < w.n ? w.cancel : 0);
    }
    std::string err;
    const bool ok = talk_window::answer(t.id, a, &err);
    ++t.defaulted;
    NXLOG_I(kTag, "talks: talk %u %s %u gets its default answer (%s) because %s%s", t.id, w.type == proto::PresentType::Choices ? "choice list" : "message",
            w.seq, w.type == proto::PresentType::Choices ? ("index " + std::to_string(a.index)).c_str() : "advance", why,
            ok ? "" : (": NOT taken, " + err).c_str());
}

// The talk in `place` (its image in lane 1 now, for a lane-1 place): its end, its deadlines and its waits' defaults.
void progress(unsigned place, double now) {
    Talk& t = *g_places[place];
    const unsigned lane = lane_of(place);
    const LaneState s = lane_state(lane);
    if (s.busy() && !t.seen_busy) {
        t.seen_busy = true;
        NXLOG_I(kTag, "talks: talk %u place %u busy after %.2f s: %s", t.id, place, now - t.started_s, lane_line(lane).c_str());
    }
    if (t.seen_busy && !s.busy()) return end(place, t.orphan ? "ended as an orphan" : "done");
    if (!t.seen_busy && now - t.started_s > kStartSeconds) return end(place, "never ran (the lane did not get busy)");
    if (!t.orphan && now - t.started_s > kTalkSeconds) orphan(t, "ran longer than " + std::to_string(static_cast<int>(kTalkSeconds)) + " s");
    if (t.orphan && !t.forced && now - t.orphan_s > kOrphanSeconds) {
        t.forced = true;
        const uint64_t r = runner(lane);
        if (guest::ok(r, L::kRunnerSize)) guest::wr<uint32_t>(r + L::kRunnerNext, kIdle);
        NXLOG_W(kTag, "talks: orphaned talk %u in place %u did not end within %.0f s: its runner is asked to stop (state asked for set %u); lane %s",
                t.id, place, kOrphanSeconds, kIdle, lane_line(lane).c_str());
    }
    if (t.forced && now - t.orphan_s > 2 * kOrphanSeconds) return end(place, "given up (the runner would not stop)");
    if (t.remote_wait.seq != 0) {
        if (t.orphan) talk_remote::cancel(&t.remote_wait, "the talk is orphaned", t.id);
        else if (now - t.remote_wait.started_s > kAnswerSeconds)
            talk_remote::cancel(&t.remote_wait, "the causer did not answer in time", t.id);
        return;
    }
    talk_window::Wait w;
    if (!talk_window::waiting(t.id, &w)) {
        // Nothing waits on the causer: a server-run command that keeps returning 1 is the talk's only hold, which had no deadline but
        // kTalkSeconds (#1275's appraisal: 0xdf4 in state 3 for 95 s, the client's menu long closed). Named, then orphaned (PROJECT.md 7).
        const double still = t.changed_s > 0 ? now - t.changed_s : 0;
        if (!t.orphan && still > kStallSeconds && now - t.stall_logged_s > kStallSeconds) {
            t.stall_logged_s = now;
            NXLOG_W(kTag, "talks: talk %u lane %u: command 0x%x (%s) made no progress for %.0f s (%llu repeats, trace 0x%llx) and nothing waits on "
                          "the causer; lane %s; window: %s%s",
                    t.id, lane, t.cur_cmd, cmd_kind_name(cmd_kind(t.cur_cmd)), still, static_cast<unsigned long long>(t.trace_repeats),
                    static_cast<unsigned long long>(t.last_trace), lane_line(lane).c_str(), talk_window::census(t.id).c_str(),
                    still > 2 * kStallSeconds ? "; orphaned now" : "");
            if (still > 2 * kStallSeconds) {
                char b[96];
                std::snprintf(b, sizeof b, "command 0x%x made no progress for %.0f s", t.cur_cmd, still);
                orphan(t, b);
            }
        }
        return;
    }
    if (w.seq != t.wait_seq) {
        t.wait_seq = w.seq;
        t.wait_s = now;
    }
    if (t.orphan) return default_answer(t, w, "the talk is orphaned");
    if (now - t.wait_s > kAnswerSeconds) default_answer(t, w, "the causer did not answer in time");
}

void take_inputs(std::vector<std::pair<unsigned, proto::Intent>>* asks, std::vector<std::pair<unsigned, proto::Answer>>* answers,
                 std::vector<std::pair<unsigned, std::string>>* gone) {
    std::lock_guard<std::mutex> lk(g_mu);
    asks->swap(g_asks_in);
    answers->swap(g_answers_in);
    gone->swap(g_gone_in);
    g_names = g_names_in;
}

void on_gone(unsigned slot, const std::string& why) {
    for (auto it = g_queue.begin(); it != g_queue.end();) {
        if (it->slot != slot) {
            ++it;
            continue;
        }
        NXLOG_I(kTag, "talks: queued talk %u of %s dropped: %s", it->id, who(slot).c_str(), why.c_str());
        it = g_queue.erase(it);
    }
    for (auto& p : g_places)
        if (p && p->slot == slot) orphan(*p, why);
}

void on_answer(unsigned slot, const proto::Answer& a) {
    for (auto& pl : g_places) {
        if (!pl || pl->slot != slot) continue;
        Talk& t = *pl;
        if (a.talk != t.id) break;
        if (a.type == proto::AnswerType::UiResult) {
            if (!talk_remote::on_answer(&t.remote_wait, a)) {
                NXLOG_I(kTag, "talks: ui-result of %s to talk %u seq %u not taken (waiting seq %u)", who(slot).c_str(), a.talk, a.seq,
                        t.remote_wait.seq);
                return;
            }
            ++t.answered;
            return;
        }
        std::string why;
        if (!talk_window::answer(t.id, a, &why)) {
            NXLOG_I(kTag, "talks: answer of %s to talk %u seq %u not taken: %s", who(slot).c_str(), a.talk, a.seq, why.c_str());
            return;
        }
        ++t.answered;
        NXLOG_I(kTag, "talks: talk %u place %u: %s answers %u with %s%s (%.1f s after it was shown)", t.id, t.place, who(slot).c_str(), a.seq,
                a.type == proto::AnswerType::Choice ? "pick " : a.type == proto::AnswerType::Text ? "text" : "advance",
                a.type == proto::AnswerType::Choice ? std::to_string(a.index).c_str() : "", now_s() - t.wait_s);
        return;
    }
    NXLOG_I(kTag, "talks: answer of %s to talk %u seq %u: no such talk of it runs (ended or orphaned): dropped", who(slot).c_str(), a.talk, a.seq);
}

void on_ask(unsigned slot, const proto::Intent& in, bool up, double now) {
    if (!up) return refuse(slot, in, "no stage on the server");
    if (has_talk(slot)) return refuse(slot, in, "a talk of yours is still running or waiting");
    if (!residents::actor_of(g_base, in.chara)) return refuse(slot, in, "resident " + std::to_string(in.chara) + " is not on the server's stage");
    Talk t;
    t.id = ++g_ids;
    t.slot = slot;
    t.chara = in.chara;
    t.client_actor = in.actor;
    t.asked_s = now;
    NXLOG_I(kTag, "talks: talk %u asked by %s (intent %u): resident %u (client actor id 0x%x); %s", t.id, who(slot).c_str(), in.seq, in.chara, in.actor,
            places_line().c_str());
    g_queue.push_back(std::move(t));
}

void status(double now) {
    if (now - g_status_s < 1.0) return;
    g_status_s = now;
    std::vector<std::string> v;
    for (unsigned p = 0; p < kPlaces; ++p) {
        std::string l = "place " + std::to_string(p) + " (lane " + std::to_string(lane_of(p)) + "): ";
        if (g_places[p]) {
            const Talk& t = *g_places[p];
            char b[160];
            std::snprintf(b, sizeof b, "talk %u of %s with resident %u, %.0f s%s", t.id, who(t.slot).c_str(), t.chara, now - t.started_s,
                          t.orphan ? ", orphaned" : "");
            l += b;
        } else l += "free";
        if (!p) l += "; " + lane_line(0);
        v.push_back(l);
    }
    v.push_back("talk queue: " + std::to_string(g_queue.size()) + " waiting; " + std::to_string(g_started) + " started, " + std::to_string(g_ended) +
                " ended, " + std::to_string(g_refused) + " refused; at most " + std::to_string(g_most) + " at once");
    std::lock_guard<std::mutex> lk(g_mu);
    g_status = std::move(v);
}

// Lane 1's talks, one image after the other: loaded, checked, its queue dispatched and its runner ticked (both through the scoped
// hooks above; the game never ticks lane 1 offline), saved.
void tick_lane1(::Ctx* c, double now) {
    for (unsigned p = 1; p < kPlaces; ++p) {
        if (!g_places[p]) continue;
        if (!talk_lanes::load(p - 1)) {
            NXLOG_W(kTag, "talks: talk %u: its lane-1 image %u could not be loaded this frame", g_places[p]->id, p - 1);
            continue;
        }
        g_live[1] = static_cast<int>(p);
        talk_window::select(1, g_places[p]->id);
        progress(p, now);
        const uint64_t q = queue(), r = runner(1);
        if (g_places[p] && q && r) guest::call(c, g_base + L::kQueueDispatch, q, 1);
        if (g_places[p] && q && r) guest::call(c, g_base + L::kRunnerTick, r);
        if (g_places[p]) talk_lanes::save(p - 1);
        g_live[1] = -1;
        talk_window::release(1);
    }
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    talk_lanes::start(base);
    talk_window::install(hooks, base);
    hooks.add_entry(base + L::kRunnerTick, &on_runner_tick);
    hooks.add_entry(base + L::kQueueDispatch, &on_queue_dispatch);
    hooks.add_entry(base + L::kScriptDispatch, &on_dispatch);
    NXLOG_I(kTag, "talks: up (%u places: lane 1's %u images first, then lane 0; queue %.0f s, start %.0f s, answer %.0f s, talk %.0f s, "
                  "orphan %.0f s; speaker-only)",
            kPlaces, talk_lanes::kImages, kQueueSeconds, kStartSeconds, kAnswerSeconds, kTalkSeconds, kOrphanSeconds);
}

void stop() {
    NXLOG_I(kTag, "talks: stop: %llu started, %llu ended, %llu refused, %zu queued, at most %u at once", static_cast<unsigned long long>(g_started),
            static_cast<unsigned long long>(g_ended), static_cast<unsigned long long>(g_refused), g_queue.size(), g_most);
    g_base = 0;
    talk_window::stop();
    g_cues = 0;
    talk_lanes::stop();
    g_queue.clear();
    for (auto& p : g_places) p.reset();
    g_live = {0, -1};
    std::lock_guard<std::mutex> lk(g_mu);
    g_asks_in.clear();
    g_answers_in.clear();
    g_gone_in.clear();
    g_out.clear();
}

void push(unsigned slot, const proto::Intent& in) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_asks_in.push_back({slot, in});
}

void answer(unsigned slot, const proto::Answer& a) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_answers_in.push_back({slot, a});
}

void seat(unsigned slot, const std::string& name) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_names_in[slot] = name;
}

void gone(unsigned slot, const char* why) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_gone_in.push_back({slot, why});
}

std::vector<Out> take() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<Out> v;
    v.swap(g_out);
    return v;
}

bool holds_lane0() { return g_places[0].has_value(); }

std::vector<std::string> status_lines() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_status;
}

void game_frame(::Ctx* c, bool stage_up) {
    if (!g_base) return;
    std::vector<std::pair<unsigned, proto::Intent>> asks;
    std::vector<std::pair<unsigned, proto::Answer>> answers;
    std::vector<std::pair<unsigned, std::string>> gone_now;
    take_inputs(&asks, &answers, &gone_now);
    const double now = now_s();
    for (const auto& [slot, why] : gone_now) on_gone(slot, why);
    for (const auto& [slot, in] : asks) on_ask(slot, in, stage_up, now);
    route_shown();   // what the game's own lane-0 tick showed this frame goes out before the answers move the windows on
    for (const auto& [slot, a] : answers) on_answer(slot, a);
    if (!stage_up) return status(now);
    if (g_places[0]) progress(0, now);
    tick_lane1(c, now);
    while (!g_queue.empty()) {
        const int place = free_place();
        if (place < 0) break;
        Talk t = std::move(g_queue.front());
        g_queue.pop_front();
        start(c, std::move(t), static_cast<unsigned>(place));
    }
    for (size_t i = 0; i < g_queue.size();) {
        Talk& t = g_queue[i];
        if (now - t.asked_s > kQueueSeconds) {
            NXLOG_I(kTag, "talks: talk %u of %s waited %.0f s for a place: dropped (%s)", t.id, who(t.slot).c_str(), kQueueSeconds, places_line().c_str());
            end_present(t, "every talk place stayed busy");
            g_queue.erase(g_queue.begin() + static_cast<long>(i));
            continue;
        }
        if (!t.told_queued) {
            t.told_queued = true;
            NXLOG_I(kTag, "talks: talk %u of %s waits for a place: place %zu in the queue (%s)", t.id, who(t.slot).c_str(), i + 1, places_line().c_str());
            proto::Present p;
            p.type = proto::PresentType::Queued;
            p.value = static_cast<uint32_t>(i + 1);
            p.why = "every talk place is busy";
            present(t, p);
        }
        ++i;
    }
    route_shown();
    status(now);
}

}  // namespace nxrt::games::pkp::world::server::talks
