// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool (pkp_ws_motion_probe.h): world-server P2c motion spike. Off unless env NXRT_WS_MOTION is set. U = first in_game.
//   U+3..U+13  AI on: every frame, for every resident (PM+0x50 table, vtable 0x322f7f8), "moving" = actor+0x20c0 moved > 0.3 since
//              the last frame. Bytes of the actor (0x3d20), its body [+0x18a8] (0x100) and its action object [+0x18b8] (0xa00) are
//              tallied: nonzero while moving vs still, changed since the last frame while moving vs still, |float| mean moving vs still.
//              U+13 the best-scoring offsets are logged (with a moving and a still sample). The SetMovementStep 0x2778cc callers are
//              counted by caller (x30) and by kind of x0 (player / resident / other) all run.
//   U+13       the resident update 0x298b20 returns at once for every resident (the client's logic off). The 3 residents nearest the
//              player are driven every frame from U+14:
//                E1 "zero"  SetPosition at player + (-250, 0, -150) and 0x276520 (zero the body step), heading 0
//                E2 "stop"  vt+0x348 (0x2a78f0) once at U+14, then SetPosition at player + (250, 0, -150), heading 0
//                E3 "move"  SetPosition on a line player + (-200..200, 0, -400) at 120 units/s, back and forth, heading along it
//              NXRT_WS_MOTION_ACT=<id>: E2 also gets StartAction vt+0x338 (id) at U+24 (B).
//   Every second: per driven actor and one free resident: position, speed, action id [+0x18b8]+0x984, body step [+0x18a8]+0x30,
//   the scan's best offsets' values. Shots ws_m_<t>a / b (0.4 s apart) at U+12, U+18, U+22, U+28, U+34.
#include "test/pkp_ws_motion_probe.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "nxrt/qpc.h"
#include "nxrt/screenshot.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "wsmotion";
constexpr uint64_t kResidentVt = M(0x3399840), kResidentUpdate = M(0x2bdc38), kSetStep = M(0x29e20c), kZeroStep = M(0x29ce18);
constexpr uint64_t kBody = 0x19c8, kAction = 0x19d8, kActionId = 0x984,
                   kPos = 0x2200, kActorSize = 0x3d20;
constexpr size_t kBodySize = 0x100, kActSize = 0xa00;
constexpr size_t kRegion[3] = {kActorSize, kBodySize, kActSize};
const char* kRegionName[3] = {"actor", "body", "action"};

uint64_t g_base = 0;
bool g_on = false;
std::atomic<bool> g_in_game{false}, g_ai_off{false};
std::atomic<uint64_t> g_skipped{0};
int g_act = 0;
std::mutex g_mu;
std::map<uint64_t, uint64_t> g_step_callers;   // x30 -> count (under g_mu)
std::atomic<uint64_t> g_step_player{0}, g_step_res{0}, g_step_other{0};

struct Tally {
    std::vector<uint32_t> nz_m, nz_s, ch_m, ch_s;
    std::vector<double> f_m, f_s;   // per word
    uint64_t n_m = 0, n_s = 0;
};
Tally g_t[3];
struct Prev {
    float pos[3];
    std::vector<uint8_t> bytes[3];
    bool ok = false;
};
std::map<uint64_t, Prev> g_prev;
struct Best {
    int region;
    size_t off;
};
std::vector<Best> g_best;

struct Driven {
    uint64_t a = 0;
    const char* name = "";
    float last[3] = {};
};
Driven g_e[4];
uint64_t g_free = 0;

struct S {
    bool up = false;
    double u0 = 0, next_log = 0;
    int step = 0;
    float px = 0, py = 0, pz = 0;   // player at U+13
} g;

double now() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }
uint64_t pm() { const uint64_t m = guest::deref(g_base + layout::kPlayerManager); return guest::ok(m, 0x300) ? m : 0; }
uint64_t me() { const uint64_t m = pm(); const uint64_t ch = m ? guest::deref(m + layout::kManagerPlayer) : 0; return guest::ok(ch, 0xb9a0ull) ? ch : 0; }
bool is_res(uint64_t a) { return guest::ok(a, kActorSize) && guest::rd<uint64_t>(a) == g_base + kResidentVt; }
uint64_t region_ptr(uint64_t a, int r) {
    if (r == 0) return a;
    const uint64_t p = guest::deref(a + (r == 1 ? kBody : kAction));
    return guest::ok(p, kRegion[r]) ? p : 0;
}

void shot(const std::string& name) {
    const char* out = std::getenv("NXRT_TEST_OUT");
    if (!out) return;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(out) / "shots";
    std::filesystem::create_directories(dir, ec);
    const std::string p = (dir / ("ws_m_" + name + ".png")).string();
    NXLOG_I(kTag, "shot %s -> %s (%s)", name.c_str(), p.c_str(), screenshot::request(p.c_str(), true) ? "requested" : "FAILED");
}

int on_resident_update(::Ctx* c, uint64_t, void*) {
    if (!g_ai_off.load(std::memory_order_relaxed)) return 0;
    const uint64_t a = c->x[0];
    if (a < 0x1000000000ull || guest::rd<uint64_t>(a) != g_base + kResidentVt) return 0;
    g_skipped.fetch_add(1, std::memory_order_relaxed);
    return 1;
}

int on_set_step(::Ctx* c, uint64_t, void*) {
    const uint64_t a = c->x[0];
    const uint64_t vt = a >= 0x1000000000ull ? guest::rd<uint64_t>(a) : 0;
    if (vt == g_base + layout::kPlayerVtable) g_step_player.fetch_add(1);
    else if (vt == g_base + kResidentVt) g_step_res.fetch_add(1);
    else g_step_other.fetch_add(1);
    std::lock_guard<std::mutex> lk(g_mu);
    ++g_step_callers[c->x[30] - g_base];
    return 0;
}

void scan_frame() {
    const uint64_t m = pm();
    if (!m) return;
    for (int i = 0; i < 64; ++i) {
        const uint64_t a = guest::deref(m + layout::kManagerKind2 + 8 * i);
        if (!is_res(a)) continue;
        Prev& p = g_prev[a];
        float pos[3];
        std::memcpy(pos, reinterpret_cast<const void*>(a + kPos), 12);
        const float d = std::sqrt((pos[0] - p.pos[0]) * (pos[0] - p.pos[0]) + (pos[2] - p.pos[2]) * (pos[2] - p.pos[2]));
        const bool moving = d > 0.3f && d < 50.f;
        for (int r = 0; r < 3; ++r) {
            const uint64_t base = region_ptr(a, r);
            if (!base) continue;
            const uint8_t* b = reinterpret_cast<const uint8_t*>(base);
            Tally& t = g_t[r];
            const size_t n = kRegion[r];
            if (t.nz_m.empty()) {
                t.nz_m.assign(n, 0); t.nz_s.assign(n, 0); t.ch_m.assign(n, 0); t.ch_s.assign(n, 0);
                t.f_m.assign(n / 4, 0); t.f_s.assign(n / 4, 0);
            }
            if (p.ok && p.bytes[r].size() == n) {
                (moving ? t.n_m : t.n_s)++;
                for (size_t k = 0; k < n; ++k) {
                    if (b[k]) (moving ? t.nz_m : t.nz_s)[k]++;
                    if (b[k] != p.bytes[r][k]) (moving ? t.ch_m : t.ch_s)[k]++;
                }
                for (size_t w = 0; w < n / 4; ++w) {
                    float f;
                    std::memcpy(&f, b + w * 4, 4);
                    if (std::isfinite(f) && std::fabs(f) < 1e5f && std::fabs(f) > 1e-6f) (moving ? t.f_m : t.f_s)[w] += std::fabs(f);
                }
            }
            p.bytes[r].assign(b, b + n);
        }
        std::memcpy(p.pos, pos, 12);
        p.ok = true;
    }
}

void scan_report() {
    struct Row { double score; int r; size_t off; const char* why; double vm, vs; };
    std::vector<Row> rows;
    for (int r = 0; r < 3; ++r) {
        const Tally& t = g_t[r];
        NXLOG_I(kTag, "scan %s: %llu moving samples, %llu still samples", kRegionName[r], static_cast<unsigned long long>(t.n_m),
                static_cast<unsigned long long>(t.n_s));
        if (t.n_m < 30 || t.n_s < 30) continue;
        const double nm = static_cast<double>(t.n_m), ns = static_cast<double>(t.n_s);
        for (size_t k = 0; k < kRegion[r]; ++k) {
            const double a = t.nz_m[k] / nm, b = t.nz_s[k] / ns;
            if (std::fabs(a - b) > 0.6) rows.push_back({std::fabs(a - b), r, k, "nonzero", a, b});
            const double ca = t.ch_m[k] / nm, cb = t.ch_s[k] / ns;
            if (std::fabs(ca - cb) > 0.6) rows.push_back({std::fabs(ca - cb), r, k, "changes", ca, cb});
        }
        for (size_t w = 0; w < kRegion[r] / 4; ++w) {
            const double a = t.f_m[w] / nm, b = t.f_s[w] / ns;
            const double hi = std::max(a, b), lo = std::min(a, b);
            if (hi > 0.05 && hi > 8 * lo) rows.push_back({hi / (lo + 1e-3) / 1000.0, r, w * 4, "float", a, b});
        }
    }
    std::sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.score > y.score; });
    size_t shown = 0;
    for (const Row& x : rows) {
        if (shown >= 80) break;
        ++shown;
        NXLOG_I(kTag, "scan best: %s+0x%zx %s moving %.3f still %.3f (score %.3f)", kRegionName[x.r], x.off, x.why, x.vm, x.vs, x.score);
        if (g_best.size() < 24) {
            bool dup = false;
            for (const Best& b : g_best) dup |= b.region == x.r && (b.off & ~size_t{3}) == (x.off & ~size_t{3});
            if (!dup) g_best.push_back({x.r, x.off & ~size_t{3}});
        }
    }
    NXLOG_I(kTag, "scan: %zu candidate rows in all", rows.size());
}

void set_pos(::Ctx* c, uint64_t a, float x, float y, float z, float head) {
    const uint64_t sp = guest::scratch(c, 0x200), pos = sp + 0x40;
    guest::wr<float>(pos, x); guest::wr<float>(pos + 4, y); guest::wr<float>(pos + 8, z); guest::wr<float>(pos + 12, 1.f);
    const uint64_t vt = guest::rd<uint64_t>(a);
    guest::call(c, guest::rd<uint64_t>(vt + 0x130), a, pos, 1, 0, 0, sp);
    guest::call_nf<1, 1>(c, guest::rd<uint64_t>(vt + 0x150), {a}, {head}, nullptr, sp);
}

void pick(::Ctx* c) {
    const uint64_t m = pm(), ch = me();
    if (!m || !ch) return;
    g.px = guest::rd<float>(ch + kPos); g.py = guest::rd<float>(ch + kPos + 4); g.pz = guest::rd<float>(ch + kPos + 8);
    std::vector<std::pair<float, uint64_t>> v;
    for (int i = 0; i < 64; ++i) {
        const uint64_t a = guest::deref(m + layout::kManagerKind2 + 8 * i);
        if (!is_res(a)) continue;
        const float x = guest::rd<float>(a + kPos) - g.px, z = guest::rd<float>(a + kPos + 8) - g.pz;
        v.push_back({x * x + z * z, a});
    }
    std::sort(v.begin(), v.end());
    const char* names[4] = {"E1 zero", "E2 stop", "E3 move", "E4 ctrl"};
    for (int i = 0; i < 4 && i < static_cast<int>(v.size()); ++i) {
        g_e[i].a = v[i].second;
        g_e[i].name = names[i];
        const uint32_t chara = guest::rd<uint32_t>(v[i].second + 0x3a9cull);
        const uint64_t root = guest::deref(g_base + layout::kSaveRoot);
        NXLOG_I(kTag, "%s: actor 0x%llx id 0x%04x chara %u species %u at %.1f from the player", names[i], static_cast<unsigned long long>(v[i].second),
                guest::rd<uint16_t>(v[i].second + 0x2a10ull), chara,
                root && chara < 0x41a ? guest::rd<uint16_t>(root + 0x855ce0ull + chara * 0x30 + 0x24) : 0,
                std::sqrt(v[i].first));
    }
    if (v.size() > 4) g_free = v[4].second;
    (void)c;
}

// A point going back and forth between x0 and x1 at 120 units/s from U+14; its heading along the way.
float line_x(double since, float x0, float x1, float* head) {
    const double len = std::fabs(x1 - x0), period = len / 120.0, t = since - 14.0, ph = std::fmod(t, 2 * period);
    const bool fwd = ph < period;
    *head = (fwd == (x1 > x0)) ? 1.5707963f : -1.5707963f;
    const double d = fwd ? 120.0 * ph : len - 120.0 * (ph - period);
    return static_cast<float>(x0 + (x1 > x0 ? d : -d));
}

// v3: every driven actor alternates 4 s moving (SetPosition + SetHeading every frame along +-150 x at 120 units/s) and 4 s held still
// at its spot (E1 also zeroes its body step while still). Phase 0 (U+14..18) moves.
void drive(::Ctx* c, double since) {
    static const float off[4][2] = {{-350.f, -250.f}, {350.f, 0.f}, {250.f, 150.f}, {-250.f, 50.f}};
    const bool moving = static_cast<int>((since - 14.0) / 4.0) % 2 == 0;
    static bool was = false;
    if (moving != was) {
        was = moving;
        NXLOG_I(kTag, "phase: %s at U%+.1f", moving ? "MOVING" : "STILL", since);
    }
    static float hold[4] = {};
    for (int i = 0; i < 4; ++i) {
        const uint64_t a = g_e[i].a;
        if (!a || !is_res(a)) continue;
        float head = 0, x = 0;
        if (moving) {
            x = line_x(since, -150.f, 150.f, &head);
            hold[i] = x;
        } else {
            x = hold[i];
            head = 0.f;
        }
        set_pos(c, a, g.px + off[i][0] + x, g.py, g.pz + off[i][1], head);
        if (i == 0 && !moving) guest::call(c, g_base + kZeroStep, a);
    }
}

void line(const char* name, uint64_t a) {
    if (!a || !is_res(a)) return;
    const uint64_t body = guest::deref(a + kBody), act = guest::deref(a + kAction);
    char vals[1024];
    size_t k = 0;
    vals[0] = 0;
    for (const Best& b : g_best) {
        const uint64_t base = region_ptr(a, b.region);
        if (!base) continue;
        const uint32_t u = guest::rd<uint32_t>(base + b.off);
        float f;
        std::memcpy(&f, &u, 4);
        k += std::snprintf(vals + k, sizeof vals - k, " %c%zx=%08x/%.3g", "abc"[b.region], b.off, u, f);
        if (k > sizeof vals - 64) break;
    }
    NXLOG_I(kTag, "%s 0x%llx: pos %.1f %.1f %.1f head %.2f act %u step %.2f %.2f %.2f |%s", name, static_cast<unsigned long long>(a),
            guest::rd<float>(a + kPos), guest::rd<float>(a + kPos + 4), guest::rd<float>(a + kPos + 8), guest::rd<float>(a + 0x25acull),
            act ? guest::rd<uint16_t>(act + kActionId) : 0xffffu, body ? guest::rd<float>(body + 0x30) : 0.f, body ? guest::rd<float>(body + 0x34) : 0.f,
            body ? guest::rd<float>(body + 0x38) : 0.f, vals);
}

void tick_log(double since) {
    NXLOG_I(kTag, "tick U%+.0f: ai_off %d skipped %llu; SetMovementStep calls player %llu resident %llu other %llu", since,
            g_ai_off.load() ? 1 : 0, static_cast<unsigned long long>(g_skipped.load()), static_cast<unsigned long long>(g_step_player.load()),
            static_cast<unsigned long long>(g_step_res.load()), static_cast<unsigned long long>(g_step_other.load()));
    for (const Driven& e : g_e) line(e.name, e.a);
    line("free", g_free);
    if (since > 2 && since < 13) {   // AI on: a few moving residents
        const uint64_t m = pm();
        int shown = 0;
        for (int i = 0; m && i < 64 && shown < 3; ++i) {
            const uint64_t a = guest::deref(m + layout::kManagerKind2 + 8 * i);
            if (!is_res(a)) continue;
            auto it = g_prev.find(a);
            line("res", a);
            ++shown;
            (void)it;
        }
    }
}

void step(::Ctx* c, double since) {
    static const double shots[5] = {16, 20, 24, 28, 32};   // moving, still, moving, still, moving
    switch (g.step) {
    case 0: if (since >= 3) g.step = 1; break;
    case 1:
        scan_frame();
        if (since >= 13) {
            scan_report();
            {
                std::lock_guard<std::mutex> lk(g_mu);
                for (const auto& [lr, n] : g_step_callers) NXLOG_I(kTag, "SetMovementStep caller 0x%llx: %llu", static_cast<unsigned long long>(lr),
                                                                     static_cast<unsigned long long>(n));
            }
            pick(c);
            g_ai_off = true;
            NXLOG_I(kTag, "AI off now (0x298b20 skipped for residents)");
            g.step = 2;
        }
        break;
    case 2:
        if (since >= 14) {
            if (g_e[1].a) {
                const uint64_t vt = guest::rd<uint64_t>(g_e[1].a);
                guest::call(c, guest::rd<uint64_t>(vt + 0x348), g_e[1].a);
                NXLOG_I(kTag, "E2: stop vt+0x348 called");
            }
            g.step = 3;
        }
        break;
    default: break;
    }
    if (g.step >= 3) {
        drive(c, since);
        if (g_act && g.step == 3 && since >= 24 && g_e[1].a) {
            const uint64_t vt = guest::rd<uint64_t>(g_e[1].a);
            const uint64_t r = guest::call_n<8>(c, guest::rd<uint64_t>(vt + 0x338), {g_e[1].a, static_cast<uint64_t>(g_act), 0, 0, 1, 0, 0, 0});
            NXLOG_I(kTag, "E2: StartAction(%d) -> %llu", g_act, static_cast<unsigned long long>(r));
            g.step = 4;
        }
    }
    // a burst of 4 shots 0.15 s apart at each time
    static int shot_i = 0, burst = 0;
    static double last_t = 0;
    if (shot_i < 5 && since >= shots[shot_i] && (burst == 0 || since >= last_t + 0.15)) {
        shot(std::to_string(static_cast<int>(shots[shot_i])) + static_cast<char>('a' + burst));
        last_t = since;
        if (++burst == 4) {
            burst = 0;
            ++shot_i;
        }
    }
}

void frame(bool in_game, double, play::GameFrame*) { g_in_game.store(in_game, std::memory_order_relaxed); }

void game_frame(::Ctx* c) {
    if (!g_on) return;
    const double t = now();
    if (!g.up && g_in_game.load(std::memory_order_relaxed)) {
        g.up = true;
        g.u0 = t;
        NXLOG_I(kTag, "in_game: U = now");
    }
    if (!g.up) return;
    const double since = t - g.u0;
    step(c, since);
    if (t >= g.next_log) {
        g.next_log = t + 1.0;
        tick_log(since);
    }
}

void install(const FeatureInstall& in) {
    const char* v = std::getenv("NXRT_WS_MOTION");
    g_on = v && *v && *v != '0';
    if (!g_on) return;
    g_base = in.base;
    const char* act = std::getenv("NXRT_WS_MOTION_ACT");
    g_act = act ? std::atoi(act) : 0;
    in.hooks.add_entry(in.base + kResidentUpdate, &on_resident_update);
    in.hooks.add_entry(in.base + kSetStep, &on_set_step);
    NXLOG_I(kTag, "motion probe on (act %d)", g_act);
}

void remove() { g_on = false; g_ai_off = false; }

}  // namespace

const Feature kWsMotionProbeFeature = {.name = "ws_motion_probe", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
