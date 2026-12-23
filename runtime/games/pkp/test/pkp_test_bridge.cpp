// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, test tool: a loopback TCP server (127.0.0.1, port from [test] bridge_port = env NXRT_TEST_BRIDGE_PORT; 0: off) speaking JSON
// lines, shared across solo pkp.exe, recompia-world, and recompia-server (tools/world-diff/).
// One request per line:
//   {"id":1,"method":"ping"}   -> {"id":1,"ok":true,"result":{...}}   or   {"id":1,"ok":false,"error":"..."}
// Methods:
//   ping, status, stores, log, pos, bag, ui.screen, talk.text, npcs, target, ability, r_digest, wall.violations, shot,
//   pad.set, pad.press, pad.release, pad.stick, pad.clear, pad.state, tp, time.freeze, weather, npc.hold
#include "test/pkp_test_bridge.h"
#include "test/pkp_test_bridge_probes.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/input_source.h"
#include "nxrt/log.h"
#include "nxrt/screenshot.h"

#ifdef _WIN32
#include "win_sock.h"
#pragma comment(lib, "ws2_32.lib")
#endif

namespace nxrt::games::pkp {

namespace {

constexpr const char* kTag = "pkp";
constexpr auto kRunTimeout = std::chrono::seconds(10);

using test_bridge::b2s;
using test_bridge::field_bool;
using test_bridge::field_int;
using test_bridge::field_raw;
using test_bridge::jstr;

struct Req {
    std::string line, method, reply;
    bool ok = false, done = false;
};

struct VirtualPad {
    std::mutex mu;
    bool active = false;
    uint64_t buttons = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    int32_t frames_left = 0;   // 0 = hold indefinitely until pad.clear; > 0 = decrement per game frame
    bool filter_installed = false;
};

struct Bridge {
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::shared_ptr<Req>> q;
    std::atomic<bool> on{false}, stop{false};
    std::atomic<uint64_t> frame{0};
    uint64_t base = 0;
    test_bridge::Role role;
    VirtualPad vpad;
    std::thread th;
};
Bridge& bridge() {
    static Bridge b;
    return b;
}

void pad_filter(nxrt::hid::InputSnapshot& snap, void*) {
    VirtualPad& vp = bridge().vpad;
    std::lock_guard<std::mutex> lk(vp.mu);
    if (!vp.active) return;
    auto apply_pad = [&](nxrt::hid::NpadInput& n, nxrt::hid::NpadStyle style) {
        n.connected = true;
        n.style = style;
        n.buttons = vp.buttons;
        n.left.x = vp.lx;
        n.left.y = vp.ly;
        n.right.x = vp.rx;
        n.right.y = vp.ry;
    };
    apply_pad(snap.npad[0], nxrt::hid::NpadStyle::FullKey);
    apply_pad(snap.npad[nxrt::hid::kNpadSlotHandheld], nxrt::hid::NpadStyle::Handheld);
}

void ensure_pad_filter(bool want_active) {
    VirtualPad& vp = bridge().vpad;
    if (want_active && !vp.filter_installed) {
        nxrt::hid::set_input_filter(&pad_filter, nullptr);
        vp.filter_installed = true;
    } else if (!want_active && vp.filter_installed) {
        nxrt::hid::set_input_filter(nullptr, nullptr);
        vp.filter_installed = false;
    }
}

uint64_t parse_button_token(const std::string& raw) {
    std::string u;
    for (unsigned char ch : raw)
        if (!std::isspace(ch)) u += static_cast<char>(std::toupper(ch));
    using namespace nxrt::hid;
    if (u == "A") return btn(kBtnA);
    if (u == "B") return btn(kBtnB);
    if (u == "X") return btn(kBtnX);
    if (u == "Y") return btn(kBtnY);
    if (u == "L") return btn(kBtnL);
    if (u == "R") return btn(kBtnR);
    if (u == "ZL") return btn(kBtnZL);
    if (u == "ZR") return btn(kBtnZR);
    if (u == "PLUS" || u == "+") return btn(kBtnPlus);
    if (u == "MINUS" || u == "-") return btn(kBtnMinus);
    if (u == "LEFT" || u == "DPAD_LEFT") return btn(kBtnLeft);
    if (u == "UP" || u == "DPAD_UP") return btn(kBtnUp);
    if (u == "RIGHT" || u == "DPAD_RIGHT") return btn(kBtnRight);
    if (u == "DOWN" || u == "DPAD_DOWN") return btn(kBtnDown);
    if (u == "STICKL" || u == "L3" || u == "LS") return btn(kBtnStickL);
    if (u == "STICKR" || u == "R3" || u == "RS") return btn(kBtnStickR);
    return 0;
}

uint64_t parse_button_list(const std::string& s) {
    uint64_t mask = 0;
    std::string cur;
    for (char ch : s) {
        if (ch == ',' || ch == '+' || ch == ' ' || ch == '[' || ch == ']' || ch == '"') {
            if (!cur.empty()) { mask |= parse_button_token(cur); cur.clear(); }
        } else {
            cur += ch;
        }
    }
    if (!cur.empty()) mask |= parse_button_token(cur);
    return mask;
}

std::string parse_buttons_field(const std::string& line) {
    const std::string b1 = field_raw(line, "button");
    if (!b1.empty()) return b1;
    const size_t p = line.find("\"buttons\"");
    if (p == std::string::npos) return {};
    const size_t c = line.find(':', p + 9);
    if (c == std::string::npos) return {};
    size_t i = c + 1;
    while (i < line.size() && line[i] == ' ') ++i;
    if (i < line.size() && line[i] == '[') {
        const size_t end = line.find(']', i);
        if (end != std::string::npos) return line.substr(i, end - i + 1);
    }
    return field_raw(line, "buttons");
}

int32_t clamp_axis(int64_t v) { return static_cast<int32_t>(std::clamp<int64_t>(v, -32767, 32767)); }

std::string vpad_json() {
    VirtualPad& vp = bridge().vpad;
    std::lock_guard<std::mutex> lk(vp.mu);
    return "{\"active\":" + std::string(b2s(vp.active)) + ",\"buttons\":" + std::to_string(vp.buttons) +
           ",\"lx\":" + std::to_string(vp.lx) + ",\"ly\":" + std::to_string(vp.ly) +
           ",\"rx\":" + std::to_string(vp.rx) + ",\"ry\":" + std::to_string(vp.ry) +
           ",\"frames_left\":" + std::to_string(vp.frames_left) + "}";
}

bool handle_pad(const std::string& method, const std::string& line, bool* ok, std::string* out) {
    Bridge& b = bridge();
    if (!b.role.has_renderer) {
        *out = "virtual pad requires a client/solo renderer";
        *ok = false;
        return true;
    }
    VirtualPad& vp = b.vpad;
    if (method == "pad.state") {
        *out = vpad_json();
        *ok = true;
        return true;
    }
    if (method == "pad.clear") {
        {
            std::lock_guard<std::mutex> lk(vp.mu);
            vp.active = false;
            vp.buttons = 0;
            vp.lx = vp.ly = vp.rx = vp.ry = 0;
            vp.frames_left = 0;
        }
        ensure_pad_filter(false);
        *out = vpad_json();
        *ok = true;
        return true;
    }
    if (method == "pad.set" || method == "pad.press" || method == "pad.release" || method == "pad.stick") {
        const std::string bstr = parse_buttons_field(line);
        const uint64_t mask = parse_button_list(bstr);
        int64_t lx = 0, ly = 0, rx = 0, ry = 0, frames = 0;
        const bool have_lx = field_int(line, "lx", &lx);
        const bool have_ly = field_int(line, "ly", &ly);
        const bool have_rx = field_int(line, "rx", &rx);
        const bool have_ry = field_int(line, "ry", &ry);
        const bool have_frames = field_int(line, "frames", &frames);
        {
            std::lock_guard<std::mutex> lk(vp.mu);
            if (method == "pad.set") {
                vp.buttons = mask;
                vp.lx = have_lx ? clamp_axis(lx) : 0;
                vp.ly = have_ly ? clamp_axis(ly) : 0;
                vp.rx = have_rx ? clamp_axis(rx) : 0;
                vp.ry = have_ry ? clamp_axis(ry) : 0;
                vp.frames_left = have_frames ? static_cast<int32_t>(std::max<int64_t>(0, frames)) : 0;
                vp.active = true;
            } else if (method == "pad.press") {
                vp.buttons |= mask;
                vp.frames_left = have_frames ? static_cast<int32_t>(std::max<int64_t>(0, frames)) : 6;
                vp.active = true;
            } else if (method == "pad.release") {
                vp.buttons &= ~mask;
                if (vp.buttons == 0 && vp.lx == 0 && vp.ly == 0 && vp.rx == 0 && vp.ry == 0) vp.active = false;
            } else if (method == "pad.stick") {
                if (have_lx) vp.lx = clamp_axis(lx);
                if (have_ly) vp.ly = clamp_axis(ly);
                if (have_rx) vp.rx = clamp_axis(rx);
                if (have_ry) vp.ry = clamp_axis(ry);
                if (have_frames) vp.frames_left = static_cast<int32_t>(std::max<int64_t>(0, frames));
                vp.active = true;
            }
        }
        ensure_pad_filter(vp.active);
        *out = vpad_json();
        *ok = true;
        return true;
    }
    return false;
}

// Game thread. true: *out is the result object; false: *out is the error text.
bool run(::Ctx* c, const Req& r, std::string* out) {
    Bridge& b = bridge();
    if (r.method == "ping") {
        *out = "{\"frame\":" + std::to_string(b.frame.load()) + ",\"role\":" + jstr(b.role.name) + "}";
        return true;
    }
    if (r.method == "status") {
        if (b.role.status) return b.role.status(c, b.base, b.frame.load(), out);
        *out = "{\"bridge_role\":" + jstr(b.role.name) + ",\"stage_up\":" + b2s(test_bridge::stage_is_up(b.base)) +
               ",\"area\":" + std::to_string(test_bridge::current_area(b.base)) +
               ",\"title_name_missing\":" + b2s(test_bridge::title_name_missing(c, b.base)) +
               ",\"frame\":" + std::to_string(b.frame.load()) + "}";
        return true;
    }
    if (r.method == "stores") {
        if (b.role.stores) return b.role.stores(c, b.base, out);
        *out = "{}";
        return true;
    }
    if (r.method == "log") {
        const std::string text = field_raw(r.line, "text");
        NXLOG_I(kTag, "Test bridge marker: %s", text.c_str());
        *out = "{}";
        return true;
    }
    if (r.method == "shot") {
        if (!b.role.has_renderer) {
            *out = "no renderer";
            return false;
        }
        const std::string path = field_raw(r.line, "path");
        if (path.empty()) {
            *out = "shot requires path";
            return false;
        }
        bool bare = true;
        field_bool(r.line, "bare", &bare);
        if (!nxrt::screenshot::request(path.c_str(), bare)) {
            *out = "screenshot provider unavailable or failed";
            return false;
        }
        *out = "{\"requested\":true,\"path\":" + jstr(path) + ",\"bare\":" + b2s(bare) + "}";
        return true;
    }
    bool ok = false;
    if (r.method.rfind("pad.", 0) == 0 && handle_pad(r.method, r.line, &ok, out)) return ok;
    if (test_bridge::dispatch_probe(c, b.base, b.role, r.method, r.line, &ok, out)) return ok;
    *out = "unknown method '" + r.method + "'";
    return false;
}

// Game thread, once a frame.
void game_frame(::Ctx* c) {
    Bridge& b = bridge();
    if (!b.on) return;
    b.frame.fetch_add(1);
    test_bridge::probes_game_frame(c, b.base);

    // Tick virtual pad frame countdown (auto-clear once frames_left reaches 0).
    bool release_filter = false;
    {
        std::lock_guard<std::mutex> lk(b.vpad.mu);
        if (b.vpad.active && b.vpad.frames_left > 0) {
            if (--b.vpad.frames_left == 0) {
                b.vpad.active = false;
                b.vpad.buttons = 0;
                b.vpad.lx = b.vpad.ly = b.vpad.rx = b.vpad.ry = 0;
                release_filter = true;
            }
        }
    }
    if (release_filter) ensure_pad_filter(false);

    std::deque<std::shared_ptr<Req>> todo;
    {
        std::lock_guard<std::mutex> lk(b.m);
        todo.swap(b.q);
    }
    for (const auto& r : todo) {
        r->ok = run(c, *r, &r->reply);
        std::lock_guard<std::mutex> lk(b.m);
        r->done = true;
        b.cv.notify_all();
    }
}

// Socket thread: one request line -> its reply line (waits for the game thread).
std::string answer(const std::string& line) {
    Bridge& b = bridge();
    auto r = std::make_shared<Req>();
    r->line = line;
    r->method = field_raw(line, "method");
    std::string id = field_raw(line, "id");
    if (id.empty()) id = "null";
    else if (id.find_first_not_of("0123456789-") != std::string::npos) id = jstr(id);
    const auto t0 = std::chrono::steady_clock::now();
    std::string out;
    {
        std::unique_lock<std::mutex> lk(b.m);
        b.q.push_back(r);
        if (!b.cv.wait_for(lk, kRunTimeout, [&] { return r->done || b.stop.load(); }) || !r->done) {
            std::erase(b.q, r);
            NXLOG_E(kTag, "Test bridge: request %s id %s was not run by the game thread within 10 s", r->method.c_str(), id.c_str());
            return "{\"id\":" + id + ",\"ok\":false,\"error\":\"game thread did not run the request\"}";
        }
    }
    const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    if (r->ok) {
        out = "{\"id\":" + id + ",\"ok\":true,\"result\":" + r->reply + "}";
        NXLOG_I(kTag, "Test bridge: %s id %s ok, result %zu bytes, %ld ms", r->method.c_str(), id.c_str(), r->reply.size(), ms);
    } else {
        out = "{\"id\":" + id + ",\"ok\":false,\"error\":" + jstr(r->reply) + "}";
        NXLOG_W(kTag, "Test bridge: %s id %s refused: %s", r->method.c_str(), id.c_str(), r->reply.c_str());
    }
    return out;
}

#ifdef _WIN32
bool send_all(SOCKET s, const std::string& text) {
    for (size_t off = 0; off < text.size();) {
        const int n = send(s, text.data() + off, static_cast<int>(text.size() - off), 0);
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

void client(SOCKET cs) {
    Bridge& b = bridge();
    std::string buf;
    char tmp[4096];
    while (!b.stop) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(cs, &rd);
        timeval tv{0, 200000};
        const int ready = select(0, &rd, nullptr, nullptr, &tv);
        if (ready < 0) break;
        if (ready == 0) continue;
        const int n = recv(cs, tmp, sizeof tmp, 0);
        if (n <= 0) break;
        buf.append(tmp, static_cast<size_t>(n));
        for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            if (!send_all(cs, answer(line) + "\n")) {
                NXLOG_W(kTag, "Test bridge: the client went away while a reply was sent");
                return;
            }
        }
    }
}

void serve(int port) {
    Bridge& b = bridge();
    if (!nxrt::vnet::ensure_winsock()) {
        NXLOG_E(kTag, "Test bridge: Winsock did not start; no bridge");
        return;
    }
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<u_short>(port));
    if (ls == INVALID_SOCKET || bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(ls, 2) != 0) {
        NXLOG_E(kTag, "Test bridge: cannot listen on 127.0.0.1:%d (Winsock error %d)", port, WSAGetLastError());
        if (ls != INVALID_SOCKET) closesocket(ls);
        return;
    }
    NXLOG_I(kTag, "Test bridge (%s): listening on 127.0.0.1:%d", b.role.name, port);
    b.on = true;
    while (!b.stop) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(ls, &rd);
        timeval tv{0, 200000};
        if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET cs = accept(ls, nullptr, nullptr);
        if (cs == INVALID_SOCKET) continue;
        NXLOG_I(kTag, "Test bridge: client connected");
        client(cs);
        closesocket(cs);
        NXLOG_I(kTag, "Test bridge: client disconnected");
    }
    b.on = false;
    closesocket(ls);
    NXLOG_I(kTag, "Test bridge: stopped");
}
#endif

void install(const FeatureInstall& in) {
    Bridge& b = bridge();
    b.base = in.base;
    const int port = static_cast<int>(nxrt::config_get_int("test", "bridge_port", 0));
    if (port <= 0 || port > 65535) {
        if (port != 0) NXLOG_E(kTag, "Test bridge: port %d is not valid; no bridge", port);
        return;
    }
    test_bridge::probes_install(in.hooks, in.base, b.role.allow_world_mut);
#ifdef _WIN32
    b.stop = false;
    b.th = std::thread(serve, port);
#else
    NXLOG_E(kTag, "Test bridge: only built for Windows; no bridge on port %d", port);
#endif
}

void remove() {
    Bridge& b = bridge();
    b.stop = true;
    b.cv.notify_all();
    if (b.th.joinable()) b.th.join();
    b.on = false;
    ensure_pad_filter(false);
    test_bridge::probes_remove();
    b.base = 0;
}

}  // namespace

namespace test_bridge {
void set_role(const Role& role) { bridge().role = role; }
}  // namespace test_bridge

const Feature kTestBridgeFeature = {.name = "test_bridge", .install = &install, .remove = &remove, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
