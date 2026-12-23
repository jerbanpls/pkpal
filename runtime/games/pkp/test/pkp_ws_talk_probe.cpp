// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, test tool (pkp_ws_talk_probe.h): world-server Gate 0 event-lane spike (modding-docs/world-server/gate0/
// EVENT-LANES-STATIC.md / EVENT-LANES-RUNTIME.md): several talks at once on the server-side game. Off unless env NXRT_WS_TALK is set.
// Times count from play mode's in_game first coming up (U). Shots: $NXRT_TEST_OUT/shots/tk_<name>.png. Tag "wstalk".
// Names: ER = *(main+0x35650f8) runners (stride 0x2010), Q = *(main+0x3565100) queue lanes (stride 0x20fa0), D = *(main+0x35650f0),
// T = *(main+0x34efd40) the talk-session object, PM+0x30 / +0x38 the lane players. A talk is started the way the A press does it:
// 0x3180e0(*(*(main+0x3484678)), lane, &u16 target actor id, 1) (0x31403c..0x314054). Lane 1 is ticked by the game only in GameShare
// (0x83af0() == 2); otherwise this probe ticks it: 0x479380(Q, 1) (dispatcher) then 0x475fb8(ER + 0x2010) (runner).
//   U+5   PM slots 1..3 made offline (G0.1 recipe: 0x289b40(PM, s, s, 0, 0), ch+0x2474 = 0, look, warp beside slot 0); the idle image
//         of lane 1 is saved (runner 1, queue lane 1, ER+0x4021, slot mode word 1, T's first 0x40 bytes).
//   U+8   three residents nearest to slot 0 are picked (X, Y, Z) and put 90 units in -z of slots 0 / 1 / 2.
//   NXRT_WS_TALK=two (questions 2 and 4):
//     U+10  talk 1: lane 0 with X (slot 0's A press)
//     U+13  talk 2: lane 0 with Z (what slot 2's A press would do: its local index ch+0x5a39 is 0)
//     U+16  talk 3: lane 1 with Y (PM+0x38 = slot 1), lane 1 ticked by the probe from now on
//   NXRT_WS_TALK=swap (question 3): lane 1 time-sliced between two players' images
//     U+10  talk A: lane 1 with X for slot 1 (PM+0x38 = slot 1), lane 1 ticked by the probe
//     U+16  image A saved, the idle image loaded, PM+0x38 = slot 2, talk B: lane 1 with Y
//     then every game frame, for A and B in turn: load its image (runner, queue lane, tail byte, mode word, T bytes), PM+0x38 = its
//     player, tick lane 1, save the image back; afterwards PM+0x38 = slot 1 again (the real value). NXRT_WS_TALK_SLICE=alt: one image
//     per frame instead of both.
//   NXRT_WS_TALK_TRAP=1: T's first 0x40 bytes are write-trapped from U+5 (page read-only; a write fault records the lifted function
//     that holds the host rip (guest_function_of), lets the write go on by single step, re-protects): who writes T. =er: ER+0x10.
//   NXRT_WS_TALK_ANSWER=1 (90 frames) or =<frames>: a lane-1 track stuck that long is answered the way the A press answers lane 0
//     (choice {0xcc, 0}, +0x1438 += 1, +0x1440 = 0, +0x1f48 = 0, 0x482dc0 tail) and stepped past the command.
//   NXRT_WS_TALK_X / _Y / _Z=<chara>: pick that resident instead of the nearest.
// Every frame a lane line when its signature changes (and every 0.5 s): state +8 / +0xc, event id +0x10, slot byte +0x2000, subject
// +0x1a86, flags +0x2002, per track (count +0x30, tracks at +0x38 + i*0xa0) the command index +0x50 / count ([+0x48]+0x20) / state
// +0x5c / current command id; queue pending +0x20e08; and a world line: T +0x10 / +0x18 / +0x1a, D+0x32050, the bus phase
// [GM+0xd0]+0x688, the locks Q+0x41f40 / +0x41f44, 0x83af0(), PM+0x30 / +0x38, slots 0..2 and X / Y / Z positions and headings.
#include "test/pkp_ws_talk_probe.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <windows.h>

#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "nxrt/qpc.h"
#include "nxrt/screenshot.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "wstalk";
constexpr uint64_t kER = M(0x36e7ff8), kQ = M(0x36e8000), kD = M(0x36e7ff0), kT = M(0x3672080), kTalkObj = M(0x35fb140), kModeWords = M(0x36e7fe8);
constexpr uint64_t kTalk = M(0x348880), kDispatch = M(0x4cb5c0), kRunner = M(0x4c8058), kLaneCount = M(0x89350);
constexpr uint64_t kRunnerSize = 0x2030, kQLaneSize = 0x20fa0, kQPending = 0x20e08, kQLocks = 0x41f40;
constexpr uint64_t kSpawn = M(0x2b1460), kWarp = M(0x29bf80), kLookLoad = M(0x304c6c), kLookApply = M(0x304fa0);
constexpr uint64_t kLook = 0x39c8, kInitMode = 0x2624, kId = 0x2a10,
                   kVfLocal = 0x208;
constexpr uint64_t kResidentVt = M(0x3399840), kActorChara = 0x3a9c, kCharStatus = 0x855ce0;
constexpr uint64_t kTBytes = 0x40;

enum class Mode { Off, Two, Swap };
Mode g_mode = Mode::Off;
bool g_trap = false, g_alt = false;
uint64_t g_base = 0;
std::atomic<bool> g_in_game{false};

struct Stuck { uint32_t ev = 0, idx = 0xffffffffu, cmd = 0; unsigned frames = 0; };

struct Image {
    std::vector<uint8_t> runner, queue;
    Stuck stuck;
    uint8_t tail = 0;
    uint32_t mode_word = 0;
    uint8_t t[kTBytes] = {};
    uint64_t player = 0;
    const char* name = "";
    bool valid = false;
};

struct State {
    bool up = false;
    double up_since = 0.0, next_log = 0.0;
    uint64_t frames = 0;
    bool done[16] = {};
    uint64_t npc[3] = {};
    bool tick_lane1 = false, swapping = false;
    Image idle, a, b;
    unsigned slice = 0;
    std::string sig[2];
    Stuck st1;                    // lane 1's message-wait tracker outside the swap
    uint32_t ev_key[3] = {};      // lane 0, lane 1 / image A, image B: (event id << 16) | subject of the running event
    double shot_at = 0.0;         // a follow-up shot 1.5 s after an event start
    std::string shot_name;
    unsigned shots = 0;
};
State g;

double now() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }
uint64_t gd(uint64_t off) { return guest::deref(g_base + off); }
uint64_t pm() { const uint64_t p = gd(layout::kPlayerManager); return guest::ok(p, 0x6000) ? p : 0; }
uint64_t slot(uint64_t m, unsigned s) { return guest::deref(m + layout::kManagerPlayer + 8 * s); }
bool live(uint64_t ch) { return guest::ok(ch, 0xb9a0ull) && guest::ok(guest::rd<uint64_t>(ch), 0x500); }
uint64_t er() { const uint64_t p = gd(kER); return guest::ok(p, 0x4040) ? p : 0; }
uint64_t q() { const uint64_t p = gd(kQ); return guest::ok(p, kQLocks + 8) ? p : 0; }
uint64_t tobj() { const uint64_t p = gd(kT); return guest::ok(p, kTBytes) ? p : 0; }
uint64_t mode_word_addr(unsigned lane) { const uint64_t p = gd(kModeWords); return guest::ok(p, 0x150) ? p + 0x140 + 4 * lane : 0; }
bool once(int i) { if (g.done[i]) return false; g.done[i] = true; return true; }

void shot(const char* name) {
    const char* out = std::getenv("NXRT_TEST_OUT");
    if (!out) return;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(out) / "shots";
    std::filesystem::create_directories(dir, ec);
    const std::string p = (dir / (std::string("tk_") + name + ".png")).string();
    const bool ok = screenshot::request(p.c_str(), true);
    NXLOG_I(kTag, "shot %s (%s)", name, ok ? "requested" : "FAILED");
}

// ---- write trap on T ---------------------------------------------------------------------------------------------------------
std::atomic<uint64_t> g_trap_page{0}, g_trap_lo{0}, g_trap_hi{0};
std::atomic<bool> g_trap_armed{false};
thread_local bool t_rearm = false;
struct TrapHit { std::atomic<uint64_t> key{0}; std::atomic<uint64_t> rip{0}; std::atomic<uint32_t> n{0}; std::atomic<uint64_t> frame{0}; };
TrapHit g_hits[64];
std::atomic<uint64_t> g_hit_frame{0}, g_faults{0}, g_trap_lost{0};
unsigned g_hits_logged = 0;
void* g_veh = nullptr;

void protect(bool ro) {
    const uint64_t p = g_trap_page.load();
    if (!p) return;
    DWORD old = 0;
    VirtualProtect(reinterpret_cast<void*>(p), 0x1000, ro ? PAGE_READONLY : PAGE_READWRITE, &old);
}

// The trap steps one instruction with the x86-64 trap flag (Rip, EFlags): x86-64 hosts only; elsewhere trap_start refuses.
#if defined(_M_X64) || defined(__x86_64__)
constexpr bool kTrapSupported = true;
LONG CALLBACK on_trap(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && r->ExceptionInformation[0] == 1) {
        const uint64_t a = r->ExceptionInformation[1], page = g_trap_page.load();
        if (!page || (a & ~uint64_t{0xfff}) != page) return EXCEPTION_CONTINUE_SEARCH;
        g_faults.fetch_add(1);
        if (a >= g_trap_lo.load() && a < g_trap_hi.load()) {
            const uint64_t rip = e->ContextRecord->Rip;
            const uint64_t fn = guest_function_of(rip);
            const uint64_t key = ((fn ? fn : rip) << 8) | ((a - g_trap_lo.load()) & 0xff);
            bool put = false;
            for (TrapHit& h : g_hits) {
                uint64_t k = h.key.load();
                if (k == key) { h.n.fetch_add(1); put = true; break; }
                if (k == 0 && h.key.compare_exchange_strong(k, key)) {
                    h.rip.store(rip);
                    h.frame.store(g_hit_frame.load());
                    h.n.store(1);
                    put = true;
                    break;
                }
                if (k == key) { h.n.fetch_add(1); put = true; break; }
            }
            if (!put) g_trap_lost.fetch_add(1);
        }
        DWORD old = 0;
        VirtualProtect(reinterpret_cast<void*>(page), 0x1000, PAGE_READWRITE, &old);
        e->ContextRecord->EFlags |= 0x100;   // trap flag: re-protect after this one instruction
        t_rearm = true;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode == EXCEPTION_SINGLE_STEP && t_rearm) {
        t_rearm = false;
        if (g_trap_armed.load()) protect(true);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
constexpr bool kTrapSupported = false;
LONG CALLBACK on_trap(EXCEPTION_POINTERS*) { return EXCEPTION_CONTINUE_SEARCH; }
#endif

bool g_trap_er = false;   // NXRT_WS_TALK_TRAP=er: trap lane 0's event id word ER+0x10 instead of T (who starts a chained event)
uint64_t g_save_trap_off = 0, g_save_trap_len = 0;   // NXRT_WS_SAVE_TRAP=<hex_off>:<hex_len> (e.g. 0xa28448:0x90)
void trap_start(uint64_t t, uint64_t len) {
    if (!g_trap || !t || g_veh) return;
    if (!kTrapSupported) {
        NXLOG_W(kTag, "trap: not supported on this CPU (needs the x86-64 trap flag); T 0x%llx not trapped", static_cast<unsigned long long>(t));
        return;
    }
    g_trap_lo.store(t);
    g_trap_hi.store(t + len);
    g_trap_page.store(t & ~uint64_t{0xfff});
    if ((t & 0xfff) + kTBytes > 0x1000) NXLOG_W(kTag, "trap: T 0x%llx crosses a page; only the first page is trapped", static_cast<unsigned long long>(t));
    g_veh = AddVectoredExceptionHandler(1, on_trap);
    g_trap_armed.store(true);
    protect(true);
    NXLOG_I(kTag, "trap: armed on T 0x%llx (page 0x%llx), veh %p", static_cast<unsigned long long>(t),
            static_cast<unsigned long long>(g_trap_page.load()), g_veh);
}

void trap_report() {
    for (unsigned i = g_hits_logged; i < 64; ++i) {
        const uint64_t k = g_hits[i].key.load();
        if (!k) break;
        NXLOG_I(kTag, "trap: new writer #%u fn 0x%llx (main+0x%llx) T+0x%llx rip 0x%llx at frame %llu", i, static_cast<unsigned long long>(k >> 8),
                static_cast<unsigned long long>((k >> 8) - g_base), static_cast<unsigned long long>(k & 0xff),
                static_cast<unsigned long long>(g_hits[i].rip.load()), static_cast<unsigned long long>(g_hits[i].frame.load()));
        g_hits_logged = i + 1;
    }
}

void trap_summary() {
    for (unsigned i = 0; i < 64; ++i) {
        const uint64_t k = g_hits[i].key.load();
        if (!k) break;
        NXLOG_I(kTag, "trap: writer fn main+0x%llx T+0x%llx writes %u", static_cast<unsigned long long>((k >> 8) - g_base),
                static_cast<unsigned long long>(k & 0xff), g_hits[i].n.load());
    }
    NXLOG_I(kTag, "trap: page faults %llu, lost %llu", static_cast<unsigned long long>(g_faults.load()), static_cast<unsigned long long>(g_trap_lost.load()));
}

// ---- players and residents ---------------------------------------------------------------------------------------------------
void warp(::Ctx* c, uint64_t ch, const float* pos) {
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint64_t>(sp, 0);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 16);
    guest::call_n<8>(c, g_base + kWarp, {ch, sp + 0x10, 0, 1, 1, 1, 0, 0}, sp);
}

void spawn_all(::Ctx* c, uint64_t m) {
    const uint64_t me = slot(m, 0);
    if (!live(me)) return;
    float p0[4];
    std::memcpy(p0, reinterpret_cast<const void*>(me + layout::kPosition), 16);
    const float dx[4] = {0.f, 140.f, 280.f, -140.f};
    for (unsigned s = 1; s <= 3; ++s) {
        const uint64_t r = guest::call(c, g_base + kSpawn, m, s, s, 0, 0);
        if (!live(r)) {
            NXLOG_W(kTag, "spawn: slot %u failed (0x%llx)", s, static_cast<unsigned long long>(r));
            continue;
        }
        guest::wr<uint16_t>(r + kInitMode, 0);
        if ((guest::call(c, guest::rd<uint64_t>(guest::rd<uint64_t>(r) + kVfLocal), r) & 0xff) == 0) {
            guest::call(c, g_base + kLookLoad, r + kLook, 1);
            guest::call(c, g_base + kLookApply, r + kLook);
        }
        float p[4] = {p0[0] + dx[s], p0[1], p0[2], p0[3]};
        warp(c, r, p);
        NXLOG_I(kTag, "spawn: slot %u = 0x%llx id 0x%x local %u at %.1f %.1f %.1f", s, static_cast<unsigned long long>(r), guest::rd<uint16_t>(r + kId),
                guest::rd<uint8_t>(r + 0x6869ull), p[0], p[1], p[2]);
    }
}

uint64_t root() { const uint64_t r = gd(layout::kSaveRoot); return guest::ok(r, kCharStatus + 0x30 * 0x41a) ? r : 0; }
bool is_resident(uint64_t a) { return guest::ok(a, 0x3d20) && guest::rd<uint64_t>(a) == g_base + kResidentVt; }
uint64_t status(uint64_t a) {
    const uint64_t r = root();
    const uint32_t chara = guest::rd<uint32_t>(a + kActorChara);
    return r && chara < 0x41a ? r + kCharStatus + static_cast<uint64_t>(chara) * 0x30 : 0;
}

void set_npc(::Ctx* c, uint64_t a, const float* pos, float head) {
    const uint64_t vt = guest::rd<uint64_t>(a), sp = guest::scratch(c);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 16);
    guest::call(c, guest::rd<uint64_t>(vt + 0x130), a, sp + 0x10, 1, 0, 0, sp);
    guest::call_nf<1, 1>(c, guest::rd<uint64_t>(vt + 0x150), {a}, {head}, nullptr, sp);
}

void pick_npcs(::Ctx* c, uint64_t m) {
    const uint64_t me = slot(m, 0);
    if (!live(me)) return;
    const float px = guest::rd<float>(me + layout::kPosition), pz = guest::rd<float>(me + layout::kPosition + 8);
    uint64_t best[3] = {};
    float bd[3] = {1e30f, 1e30f, 1e30f};
    for (unsigned i = 0; i < 64; ++i) {
        const uint64_t a = guest::deref(m + 0x50 + 8 * i);
        if (!is_resident(a)) continue;
        const uint64_t s = status(a);
        if (!s) continue;
        const float d = std::hypot(guest::rd<float>(s + 0x10) - px, guest::rd<float>(s + 0x18) - pz);
        for (unsigned k = 0; k < 3; ++k)
            if (d < bd[k]) {
                for (unsigned j = 2; j > k; --j) { bd[j] = bd[j - 1]; best[j] = best[j - 1]; }
                bd[k] = d;
                best[k] = a;
                break;
            }
    }
    // env NXRT_WS_TALK_X / _Y / _Z = a resident's chara number: that one instead of the nearest (the nearest order changes run to run)
    for (unsigned k = 0; k < 3; ++k) {
        const char names[3][18] = {"NXRT_WS_TALK_X", "NXRT_WS_TALK_Y", "NXRT_WS_TALK_Z"};
        const char* v = std::getenv(names[k]);
        if (!v) continue;
        const uint32_t want = static_cast<uint32_t>(std::atoi(v));
        for (unsigned i = 0; i < 64; ++i) {
            const uint64_t a = guest::deref(m + 0x50 + 8 * i);
            if (is_resident(a) && guest::rd<uint32_t>(a + kActorChara) == want) { best[k] = a; bd[k] = -1.f; break; }
        }
    }
    for (unsigned k = 0; k < 3; ++k) {
        g.npc[k] = best[k];
        const uint64_t ch = slot(m, k);
        if (!best[k] || !live(ch)) continue;
        float p[4];
        std::memcpy(p, reinterpret_cast<const void*>(ch + layout::kPosition), 16);
        p[2] -= 90.f;
        set_npc(c, best[k], p, 0.f);
        NXLOG_I(kTag, "npc %c = 0x%llx id 0x%x chara %u (was %.0f away), put at %.1f %.1f %.1f in front of slot %u", "XYZ"[k],
                static_cast<unsigned long long>(best[k]), guest::rd<uint16_t>(best[k] + kId), guest::rd<uint32_t>(best[k] + kActorChara), bd[k], p[0], p[1],
                p[2], k);
    }
}

// ---- lanes -------------------------------------------------------------------------------------------------------------------
std::string lane_sig(uint64_t e, uint64_t ql) {
    char b[768];
    int n = std::snprintf(b, sizeof b, "st %u/%u ev 0x%x slot %u subj 0x%x fl 0x%x act 0x%x qpend %u +1f48 0x%x ch %u tr %u", guest::rd<uint32_t>(e + 8),
                          guest::rd<uint32_t>(e + 0xc), guest::rd<uint32_t>(e + 0x10), guest::rd<uint8_t>(e + 0x2000), guest::rd<uint16_t>(e + 0x1a86),
                          guest::rd<uint16_t>(e + 0x2018ull), guest::rd<uint16_t>(e + 0x1514), guest::rd<uint32_t>(ql + kQPending), guest::rd<uint32_t>(e + 0x1f48),
                          guest::rd<uint32_t>(e + 0x1c60), guest::rd<uint32_t>(e + 0x30));
    for (uint32_t i = 0; i < guest::rd<uint32_t>(e + 0x1c60) && i < 8 && n < 600; ++i)
        n += std::snprintf(b + n, sizeof b - n, " [ch%u id 0x%x v %u]", i, guest::rd<uint16_t>(e + 0x1c64 + i * 8), guest::rd<uint32_t>(e + 0x1c68 + i * 8));
    const uint32_t nt = guest::rd<uint32_t>(e + 0x30);
    for (uint32_t i = 0; i < nt && i < 6 && n < 700; ++i) {
        const uint64_t t = e + 0x38 + i * 0xa0;
        const uint64_t list = guest::rd<uint64_t>(t + 0x48);
        const uint32_t idx = guest::rd<uint32_t>(t + 0x50);
        uint32_t cnt = 0, cmd = 0xffffffffu;
        if (guest::ok(list, 0x28)) {
            cnt = guest::rd<uint32_t>(list + 0x20);
            const uint64_t cmds = guest::rd<uint64_t>(list + 0x18);
            if (idx < cnt && guest::ok(cmds + idx * 0x18, 4)) cmd = guest::rd<uint32_t>(cmds + idx * 0x18);
        }
        n += std::snprintf(b + n, sizeof b - n, " | t%u %u/%u s%u c0x%x%s", i, idx, cnt, guest::rd<uint32_t>(t + 0x5c), cmd,
                           guest::rd<uint64_t>(t + 0x38) == e ? "" : " (ctx+0x38 != E)");
    }
    return b;
}

void lane_lines(bool force, const char* why) {
    const uint64_t e = er(), qq = q();
    if (!e || !qq) return;
    for (unsigned l = 0; l < 2; ++l) {
        std::string s = lane_sig(e + l * kRunnerSize, qq + l * kQLaneSize);
        if (!force && s == g.sig[l]) continue;
        g.sig[l] = s;
        NXLOG_I(kTag, "lane %u: f %llu U%+.2f %s%s%s", l, static_cast<unsigned long long>(g.frames), now() - g.up_since, s.c_str(), why[0] ? " | " : "", why);
    }
}

// A shot when a lane (or a swapped image: k = 2 for B) starts running a new event (state 3 with a new id or subject), and one 1.5 s
// later; at most 40.
void event_shot(unsigned k, uint64_t e) {
    if (!e || guest::rd<uint32_t>(e + 8) != 3) return;
    const uint32_t key = (guest::rd<uint32_t>(e + 0x10) << 16) | guest::rd<uint16_t>(e + 0x1a86);
    if (key == g.ev_key[k] || g.shots >= 40) return;
    g.ev_key[k] = key;
    char n[64];
    std::snprintf(n, sizeof n, "ev%u_%03u_%x_%x", k, g.shots, key >> 16, key & 0xffff);
    ++g.shots;
    shot(n);
    g.shot_name = std::string(n) + "_later";
    g.shot_at = now() + 1.5;
}

void world_line(::Ctx* c, uint64_t m) {
    const uint64_t t = tobj(), d = gd(kD), gm = gd(layout::kGameState), qq = q();
    const uint64_t bus = guest::ok(gm, 0xd8) ? guest::rd<uint64_t>(gm + 0xd0) : 0;
    char pl[512];
    int n = 0;
    for (unsigned s = 0; s < 3; ++s) {
        const uint64_t ch = slot(m, s);
        if (!live(ch)) continue;
        n += std::snprintf(pl + n, sizeof pl - n, " s%u %.0f,%.0f h%.2f", s, guest::rd<float>(ch + layout::kPosition), guest::rd<float>(ch + layout::kPosition + 8),
                           guest::rd<float>(ch + layout::kHeading));
    }
    for (unsigned k = 0; k < 3; ++k) {
        const uint64_t a = g.npc[k];
        const uint64_t s = a && is_resident(a) ? status(a) : 0;
        if (!s) continue;
        n += std::snprintf(pl + n, sizeof pl - n, " %c %.0f,%.0f h%.2f", "XYZ"[k], guest::rd<float>(s + 0x10), guest::rd<float>(s + 0x18), guest::rd<float>(s + 0x20));
    }
    NXLOG_I(kTag, "world: f %llu U%+.2f T %u/0x%x/0x%x D50 0x%llx bus %u locks 0x%x/0x%x lanes %llu pm30 0x%llx pm38 0x%llx%s", static_cast<unsigned long long>(g.frames),
            now() - g.up_since, t ? guest::rd<uint8_t>(t + 0x10) : 0xffu, t ? guest::rd<uint16_t>(t + 0x18) : 0u, t ? guest::rd<uint16_t>(t + 0x1a) : 0u,
            static_cast<unsigned long long>(guest::ok(d, 0x32058) ? guest::rd<uint64_t>(d + 0x32050) : 0), guest::ok(bus, 0x690) ? guest::rd<uint8_t>(bus + 0x688) : 0xffu,
            qq ? guest::rd<uint32_t>(qq + kQLocks) : 0u, qq ? guest::rd<uint16_t>(qq + kQLocks + 4) : 0u,
            static_cast<unsigned long long>(guest::call(c, g_base + kLaneCount, 0)), static_cast<unsigned long long>(slot(m, 0)),
            static_cast<unsigned long long>(slot(m, 1)), pl);
}

void t_dump(const char* why) {
    const uint64_t t = tobj();
    if (!t) { NXLOG_I(kTag, "T %s: null", why); return; }
    char b[256];
    int n = 0;
    for (uint64_t o = 0; o < kTBytes; o += 8) n += std::snprintf(b + n, sizeof b - n, " %016llx", static_cast<unsigned long long>(guest::rd<uint64_t>(t + o)));
    NXLOG_I(kTag, "T %s: 0x%llx (vt main+0x%llx):%s", why, static_cast<unsigned long long>(t), static_cast<unsigned long long>(guest::rd<uint64_t>(t) - g_base), b);
}

void save_image(Image& im, const char* name) {
    const uint64_t e = er(), qq = q(), t = tobj(), mw = mode_word_addr(1), m = pm();
    if (!e || !qq) return;
    im.runner.resize(kRunnerSize);
    im.queue.resize(kQLaneSize);
    std::memcpy(im.runner.data(), reinterpret_cast<const void*>(e + kRunnerSize), kRunnerSize);
    std::memcpy(im.queue.data(), reinterpret_cast<const void*>(qq + kQLaneSize), kQLaneSize);
    im.tail = guest::rd<uint8_t>(e + 0x4061ull);
    im.mode_word = mw ? guest::rd<uint32_t>(mw) : 0;
    if (t) std::memcpy(im.t, reinterpret_cast<const void*>(t), kTBytes);
    im.player = m ? slot(m, 1) : 0;
    im.name = name;
    im.valid = true;
}

void load_image(const Image& im) {
    const uint64_t e = er(), qq = q(), t = tobj(), mw = mode_word_addr(1), m = pm();
    if (!e || !qq || !im.valid) return;
    std::memcpy(reinterpret_cast<void*>(e + kRunnerSize), im.runner.data(), kRunnerSize);
    std::memcpy(reinterpret_cast<void*>(qq + kQLaneSize), im.queue.data(), kQLaneSize);
    guest::wr<uint8_t>(e + 0x4061ull, im.tail);
    if (mw) guest::wr<uint32_t>(mw, im.mode_word);
    if (t) {   // T's vtable word stays; only the data words after it
        std::memcpy(reinterpret_cast<void*>(t + 8), im.t + 8, kTBytes - 8);
    }
    if (m && im.player) guest::wr<uint64_t>(m + layout::kManagerPlayer + 8, im.player);
}

// The server's "answer" to a message wait on lane 1 (no screen-1 window exists offline, so the message body 0x44f820 never
// finishes there: run tk2a). When track 0 of the lane-1 runner sits on a message command (0x3 0x4 0x1e 0x68 0xa4 0xb3) for
// kAnswerFrames (env NXRT_WS_TALK_ANSWER = 1: 90 frames, a larger number: that many), push choice 0 the way 0x44f820 does
// (0x451c5c(runner, event id, 0)) and step the track past the command the way 0x47af20 does after a finished command (+0x50 index
// + 1, +0x68 = 0, +0x70..+0x8f = -1, +0x90 = 0).
unsigned kAnswerFrames = 90;
bool g_answer = false;
bool is_message(uint32_t id) { return id == 0x3 || id == 0x4 || id == 0x1e || id == 0x68 || id == 0xa4 || id == 0xb3; }
void answer_lane1(::Ctx* c, Stuck& st, const char* who) {
    const uint64_t e = er();
    if (!g_answer || !e) return;
    const uint64_t r = e + kRunnerSize, t = r + 0x38;
    if (guest::rd<uint32_t>(r + 0x30) == 0) { st = Stuck{}; return; }
    const uint64_t list = guest::rd<uint64_t>(t + 0x48);
    if (!guest::ok(list, 0x28)) return;
    const uint32_t idx = guest::rd<uint32_t>(t + 0x50), cnt = guest::rd<uint32_t>(list + 0x20), ev = guest::rd<uint32_t>(r + 0x10);
    const uint64_t cmds = guest::rd<uint64_t>(list + 0x18);
    const uint32_t cmd = idx < cnt && guest::ok(cmds + idx * 0x18, 4) ? guest::rd<uint32_t>(cmds + idx * 0x18) : 0xffffffffu;
    if (cmd != st.cmd || idx != st.idx || ev != st.ev) { st = Stuck{ev, idx, cmd, 0}; return; }
    // any command stuck that long is stepped past (logged with is_message), not only the message ones: the presentation-wait set
    // on lane 1 is what this run is meant to list
    if (cmd == 0xffffffffu || ++st.frames < kAnswerFrames) return;
    NXLOG_I(kTag, "answer %s: stuck command 0x%x is %sa message command", who, cmd, is_message(cmd) ? "" : "NOT ");
    const uint32_t before = guest::rd<uint32_t>(r + 0x1c60);
    // Command 0x3 (handler 0x431200), the greeting the A-press talk opens with: when its message body 0x44f820 finishes, the handler
    // writes E+0x1f48 = 0 and chains its argument 1 (a follow-up event index 1..999) with 0x482dc0(E+0x1f90, &u16 id), at
    // 0x4318e0..0x431908 (run tk3a: skipping it without this ended the talk after the greeting, no 0x966). Others: choice 0.
    uint32_t chained = 0;
    if (cmd == 0x3) {
        const uint64_t rec = cmds + idx * 0x18, args = guest::rd<uint64_t>(rec + 8);
        const uint32_t argc = guest::rd<uint32_t>(rec + 0x10);
        if (argc >= 2 && guest::ok(args, 0x10) && (guest::rd<uint32_t>(args + 8) & 5) == 1) chained = guest::rd<uint32_t>(args + 0xc);
        char al[160];
        int an = 0;
        for (uint32_t i = 0; i < argc && i < 8 && guest::ok(args + i * 8, 8); ++i)
            an += std::snprintf(al + an, sizeof al - an, " %x:%u", guest::rd<uint32_t>(args + i * 8), guest::rd<uint32_t>(args + i * 8 + 4));
        NXLOG_I(kTag, "answer %s: cmd 0x3 args (tag:value)%s", who, an ? al : " none");
        // The A press on lane 0 (run tk2e, the same creature) left choice {id 0xcc, value 0} on the stack before the greeting
        // ended, and the runner then started the talk proper (0x966). 0x44f820 pushes {[sp+0x14c0], window result 0xaa21cc(slot)}.
        guest::call(c, g_base + M(0x49fea4), r, 0xcc, 0);
        // run tk2f, the whole diff of lane 0's runner across the A press: track +0x6c 5 -> 6, +0x1438 0x141 -> 0x142, +0x1440
        // 0x80000000 -> 0, the push. Copy the two result words too.
        NXLOG_I(kTag, "answer %s: before: track +0x6c %u, +0x1438 0x%x, +0x1440 0x%x", who, guest::rd<uint32_t>(t + 0x6c), guest::rd<uint32_t>(r + 0x1438),
                guest::rd<uint32_t>(r + 0x1440));
        guest::wr<uint32_t>(r + 0x1438, guest::rd<uint32_t>(r + 0x1438) + 1);
        guest::wr<uint32_t>(r + 0x1440, 0);
        guest::wr<uint32_t>(r + 0x1f48, 0);
        if (chained >= 1 && chained <= 999) {
            const uint64_t sp = guest::scratch(c);
            guest::wr<uint16_t>(sp + 0x10, static_cast<uint16_t>(chained));
            guest::call(c, g_base + M(0x4d5b00), r + 0x1f90, sp + 0x10, 0, 0, 0, sp);
        }
    } else {
        guest::call(c, g_base + M(0x49fea4), r, ev & 0xffff, 0);
    }
    NXLOG_I(kTag, "answer %s: cmd 0x%x arg1 %u (%s)", who, cmd, chained, cmd == 0x3 ? (chained >= 1 && chained <= 999 ? "chained" : "no chain") : "choice 0");
    guest::wr<uint32_t>(t + 0x50, idx + 1);
    guest::wr<uint64_t>(t + 0x68, 0);
    for (uint64_t o = 0x70; o < 0x90; o += 8) guest::wr<uint64_t>(t + o, ~uint64_t{0});
    guest::wr<uint32_t>(t + 0x90, 0);
    NXLOG_I(kTag, "answer %s: lane 1 ev 0x%x track 0 cmd 0x%x at %u/%u stuck %u frames: choice 0 pushed (stack %u -> %u), index -> %u", who, ev, cmd, idx, cnt,
            st.frames, before, guest::rd<uint32_t>(r + 0x1c60), idx + 1);
    st = Stuck{};
}

void tick_lane1(::Ctx* c) {
    const uint64_t e = er(), qq = q();
    if (!e || !qq) return;
    guest::call(c, g_base + kDispatch, qq, 1);
    guest::call(c, g_base + kRunner, e + kRunnerSize);
}

bool talk(::Ctx* c, unsigned lane, uint64_t npc, const char* why) {
    const uint64_t obj = guest::deref(gd(kTalkObj));
    if (!npc || !is_resident(npc) || !guest::ok(obj, 8)) {
        NXLOG_W(kTag, "talk %s: no target (npc 0x%llx obj 0x%llx)", why, static_cast<unsigned long long>(npc), static_cast<unsigned long long>(obj));
        return false;
    }
    const uint16_t id = guest::rd<uint16_t>(npc + kId);
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint64_t>(sp + 0x10, id);
    t_dump("before");
    const uint64_t r = guest::call(c, g_base + kTalk, obj, lane, sp + 0x10, 1, 0, sp);
    NXLOG_I(kTag, "talk %s: 0x3180e0(obj 0x%llx, lane %u, &0x%x, 1) = %llu", why, static_cast<unsigned long long>(obj), lane, id, static_cast<unsigned long long>(r & 0xff));
    t_dump("after");
    lane_lines(true, why);
    return (r & 1) != 0;
}

void step(::Ctx* c, uint64_t m, double u) {
    if (u > 5.0 && once(0)) {
        spawn_all(c, m);
        save_image(g.idle, "idle");
        t_dump("idle");
        if (g_trap_er) trap_start(er() ? er() + 0x10 : 0, 4);
        else trap_start(tobj(), kTBytes);
    }
    if (u > 8.0 && once(1)) {
        pick_npcs(c, m);
        shot("placed");
    }
    const bool lanes1 = guest::call(c, g_base + kLaneCount, 0) < 2;
    if (g_mode == Mode::Two) {
        if (u > 10.0 && once(2)) talk(c, 0, g.npc[0], "1 lane 0 slot 0 + X");
        if (u > 11.5 && once(3)) shot("talk1");
        if (u > 13.0 && once(4)) talk(c, 0, g.npc[2], "2 lane 0 (slot 2's local index) + Z");
        if (u > 14.5 && once(5)) shot("talk2");
        if (u > 16.0 && once(6)) {
            g.tick_lane1 = true;
            talk(c, 1, g.npc[1], "3 lane 1 slot 1 + Y");
        }
        // What the A press's answer to the greeting (command 0x3) writes into lane 0's runner: a copy while the greeting waits, a
        // word diff when the choice stack (+0x1c60) first becomes non-empty
        if (const uint64_t e = er()) {
            static std::vector<uint8_t> snap;
            static bool diffed = false;
            const bool wrapper = guest::rd<uint32_t>(e + 8) == 3 && guest::rd<uint32_t>(e + 0x10) == 0 && guest::rd<uint16_t>(e + 0x1a86) != 0;
            if (wrapper && guest::rd<uint32_t>(e + 0x1c60) == 0) {
                snap.resize(kRunnerSize);
                std::memcpy(snap.data(), reinterpret_cast<const void*>(e), kRunnerSize);
            } else if (wrapper && !snap.empty() && !diffed) {
                diffed = true;
                char line[600];
                int n = 0, cnt = 0;
                for (uint64_t o = 0; o + 4 <= kRunnerSize; o += 4) {
                    uint32_t was;
                    std::memcpy(&was, snap.data() + o, 4);
                    const uint32_t now_v = guest::rd<uint32_t>(e + o);
                    if (was == now_v) continue;
                    ++cnt;
                    n += std::snprintf(line + n, sizeof line - n, " +%llx:%x>%x", static_cast<unsigned long long>(o), was, now_v);
                    if (n > 480) { NXLOG_I(kTag, "answer diff lane 0:%s", line); n = 0; }
                }
                if (n) NXLOG_I(kTag, "answer diff lane 0:%s", line);
                NXLOG_I(kTag, "answer diff lane 0: %d words changed by the A press's answer", cnt);
            }
        }
        for (int k = 0; k < 8; ++k)
            if (u > 17.5 + 4.0 * k && once(7 + k)) shot(("two_" + std::to_string(k)).c_str());
        if (g.tick_lane1 && lanes1) {
            tick_lane1(c);
            answer_lane1(c, g.st1, "lane 1");
        }
    } else if (g_mode == Mode::Swap) {
        if (u > 10.0 && once(2)) {
            g.tick_lane1 = true;
            talk(c, 1, g.npc[0], "A lane 1 slot 1 + X");
        }
        if (u > 12.0 && once(3)) shot("talkA");
        if (u > 16.0 && once(4)) {
            save_image(g.a, "A");
            load_image(g.idle);
            guest::wr<uint64_t>(m + layout::kManagerPlayer + 8, slot(m, 2));
            lane_lines(true, "idle image loaded, PM+0x38 = slot 2");
            if (talk(c, 1, g.npc[1], "B lane 1 slot 2 + Y") || true) {
                save_image(g.b, "B");
                g.b.player = slot(m, 2);
                g.a.player = g.a.player;   // slot 1, saved above
                g.swapping = true;
            }
            guest::wr<uint64_t>(m + layout::kManagerPlayer + 8, g.a.player);
        }
        if (u > 18.0 && once(5)) shot("talkB");
        for (int k = 0; k < 8; ++k)
            if (u > 20.0 + 4.0 * k && once(6 + k)) shot(("swap_" + std::to_string(k)).c_str());
        if (g.swapping && lanes1) {
            const uint64_t real38 = g.a.player;
            Image* order[2] = {&g.a, &g.b};
            for (unsigned i = 0; i < 2; ++i) {
                if (g_alt && (g.slice & 1) != i) continue;
                Image& im = *order[i];
                load_image(im);
                tick_lane1(c);
                answer_lane1(c, im.stuck, im.name);
                event_shot(1 + i, er() + kRunnerSize);
                const uint64_t pl = im.player;
                save_image(im, im.name);
                im.player = pl;
                std::string s = lane_sig(er() + kRunnerSize, q() + kQLaneSize);
                static std::string last[2];
                if (s != last[i]) {
                    last[i] = s;
                    NXLOG_I(kTag, "img %s: f %llu U%+.2f %s", im.name, static_cast<unsigned long long>(g.frames), u, s.c_str());
                }
            }
            ++g.slice;
            guest::wr<uint64_t>(m + layout::kManagerPlayer + 8, real38);
        } else if (g.tick_lane1 && lanes1) {
            tick_lane1(c);
            answer_lane1(c, g.st1, "lane 1");
        }
    }
}

void frame(bool in_game, double, play::GameFrame*) { g_in_game.store(in_game, std::memory_order_relaxed); }

void game_frame(::Ctx* c) {
    // The frame count is one per game frame, shared by the save trap and the talk probe.
    ++g.frames;
    g_hit_frame.store(g.frames);
    if (g_save_trap_len) {
        if (!g_veh && g_base) {
            const uint64_t sr = guest::deref(g_base + layout::kSaveRoot);
            if (sr && guest::ok(sr + g_save_trap_off, g_save_trap_len)) {
                g_trap = true;
                trap_start(sr + g_save_trap_off, g_save_trap_len);
                NXLOG_I(kTag, "save trap: armed on save_root 0x%llx + 0x%llx (%llu bytes)",
                        static_cast<unsigned long long>(sr), static_cast<unsigned long long>(g_save_trap_off),
                        static_cast<unsigned long long>(g_save_trap_len));
            }
        }
        if (g_veh) {
            trap_report();
            if (g.frames % 600 == 0) trap_summary();
        }
    }
    if (g_mode == Mode::Off) return;
    const uint64_t m = pm();
    if (!m || !guest::ok(guest::deref(m + 0x10), 0x100)) return;
    // play mode's in_game only: the resident-table test of the other probes is already true behind the title (run tk2a: the
    // spawns and talks ran at the title spot, and the queued talks ran only after the world load)
    // Latched: in_game drops while a talk's message window is up (the game stops calling ProcessInput; run tk2b stalled the probe
    // U+10..U+21), so after the first time the probe keeps running and only logs the drops.
    const bool in_game = g_in_game.load(std::memory_order_relaxed);
    const double t = now();
    static bool last_in_game = false;
    if (g.up && in_game != last_in_game)
        NXLOG_I(kTag, "play in_game -> %d at f %llu U%+.2f", in_game ? 1 : 0, static_cast<unsigned long long>(g.frames), t - g.up_since);
    last_in_game = in_game;
    if (!in_game && !g.up) return;
    if (!g.up) {
        g.up = true;
        g.up_since = t;
        NXLOG_I(kTag, "in_game up (frame %llu)", static_cast<unsigned long long>(g.frames));
    }
    const double u = t - g.up_since;
    step(c, m, u);
    if (u > 4.0) lane_lines(false, "");
    if (const uint64_t e = er(); e && u > 9.0) {
        event_shot(0, e);
        if (!g.swapping) event_shot(1, e + kRunnerSize);
    }
    if (g.shot_at > 0.0 && t >= g.shot_at) {
        g.shot_at = 0.0;
        shot(g.shot_name.c_str());
    }
    if (g_trap) trap_report();
    if (t >= g.next_log && u > 4.0) {
        g.next_log = t + 0.5;
        world_line(c, m);
        if (u > 60.0 && once(15) && g_trap) {
            trap_summary();
        }
    }
}

void install(const FeatureInstall& in) {
    const char* v = std::getenv("NXRT_WS_TALK");
    g_mode = !v ? Mode::Off : std::strcmp(v, "two") == 0 ? Mode::Two : std::strcmp(v, "swap") == 0 ? Mode::Swap : Mode::Off;
    const char* tr = std::getenv("NXRT_WS_TALK_TRAP");
    g_trap = tr && *tr && std::strcmp(tr, "0") != 0;
    g_trap_er = tr && std::strcmp(tr, "er") == 0;
    const char* sl = std::getenv("NXRT_WS_TALK_SLICE");
    g_alt = sl && std::strcmp(sl, "alt") == 0;
    const char* an = std::getenv("NXRT_WS_TALK_ANSWER");
    g_answer = an && *an && std::strcmp(an, "0") != 0;
    kAnswerFrames = an && std::atoi(an) > 1 ? static_cast<unsigned>(std::atoi(an)) : 90u;
    const char* st = std::getenv("NXRT_WS_SAVE_TRAP");
    g_save_trap_off = 0;
    g_save_trap_len = 0;
    if (st && *st) {
        char* end = nullptr;
        const uint64_t off = std::strtoull(st, &end, 0);
        const uint64_t len = (end && *end == ':') ? std::strtoull(end + 1, nullptr, 0) : 0x90;
        if (off && len) {
            g_save_trap_off = off;
            g_save_trap_len = len;
            NXLOG_I(kTag, "world-server save trap armed for save_root + 0x%llx (%llu bytes)",
                    static_cast<unsigned long long>(off), static_cast<unsigned long long>(len));
        }
    }
    g_base = in.base;
    g = State{};
    if (g_mode != Mode::Off) NXLOG_I(kTag, "world-server talk probe on: %s (trap %d, slice %s)", v, g_trap ? 1 : 0, g_alt ? "alt" : "both");
}

void remove() {
    g_mode = Mode::Off;
    g_trap_armed.store(false);
    protect(false);
}

}  // namespace

const Feature kWsTalkProbeFeature = {.name = "ws_talk_probe", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
