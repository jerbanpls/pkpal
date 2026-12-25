// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode binding engine, see play_engine.h for the rules.
#include "play_engine.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace nxrt::play {

namespace {
constexpr uint64_t kMs = 1000000ull;

InputId key_id(int sc) { return InputId{InKind::Key, sc}; }
InputId mouse_id(int b) { return InputId{InKind::Mouse, b}; }
InputId wheel_id(int dir) { return InputId{InKind::Wheel, dir > 0 ? 1 : -1}; }

void clamp_stick(float& x, float& y) {
    x = std::max(-1.f, std::min(1.f, x));
    y = std::max(-1.f, std::min(1.f, y));
    const float len = std::sqrt(x * x + y * y);
    if (len > 1.f) { x /= len; y /= len; }
}
}  // namespace

Engine::Engine() : Engine(default_settings()) {}

Engine::Engine(const Settings& s) : st_(s) {
    rt_.assign(st_.bindings.size(), BindRt{});
    rebuild();
}

// The bindings that apply to one input in context c: the context's own, else those of the `all` layer. In the menu contexts the left
// click is the menu pointer's click (when menu_cursor is on) and therefore drives no binding.
std::vector<int> Engine::effective(Ctx c, const InputId& id) const {
    if (st_.mouse.menu_cursor &&(c == Ctx::Menu || c == Ctx::Map) && id.kind == InKind::Mouse && id.code == 1) return {};
    std::vector<int> own, all;
    for (size_t i = 0; i < st_.bindings.size(); ++i) {
        const Binding& b = st_.bindings[i];
        if (!(b.in == id)) continue;
        if (b.ctx == c && c != Ctx::All) own.push_back(static_cast<int>(i));
        else if (b.ctx == Ctx::All) all.push_back(static_cast<int>(i));
    }
    std::vector<int>& r = own.empty() ? all : own;
    r.erase(std::remove_if(r.begin(), r.end(), [&](int i) { return st_.bindings[i].act == Act::None; }), r.end());
    return r;
}

void Engine::rebuild() {
    cur_.clear();
    std::vector<InputId> ids;
    for (const Binding& b : st_.bindings)
        if (std::find(ids.begin(), ids.end(), b.in) == ids.end()) ids.push_back(b.in);
    for (const InputId& id : ids) {
        const std::vector<int> e = effective(ctx_, id);
        cur_.insert(cur_.end(), e.begin(), e.end());
    }
    std::sort(cur_.begin(), cur_.end());
}

// What an input does in a context, by content (indices into the binding list move when the list is edited).
std::vector<std::array<int, 3>> Engine::effective_sig(Ctx c, const InputId& id) const {
    std::vector<std::array<int, 3>> r;
    for (int i : effective(c, id)) {
        const Binding& b = st_.bindings[i];
        r.push_back({static_cast<int>(b.act), static_cast<int>(b.trig), b.ms});
    }
    return r;
}

void Engine::set_settings(const Settings& s, uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    // inputs whose effective bindings change are consumed until released
    std::map<InputId, std::vector<std::array<int, 3>>> before;
    for (auto& kv : in_)
        if (kv.second.held) before[kv.first] = effective_sig(ctx_, kv.first);
    st_ = s;
    rt_.assign(st_.bindings.size(), BindRt{});
    for (auto& kv : before)
        if (effective_sig(ctx_, kv.first) != kv.second) in_[kv.first].consumed = true;
    rebuild();
    (void)now;
}

Settings Engine::settings() const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
}

void Engine::set_context(Ctx c, uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    if (c == ctx_ || c == Ctx::All) return;
    step(now);   // edges up to now belong to the old context
    for (auto& kv : in_) {
        if (!kv.second.held) continue;
        if (effective_sig(ctx_, kv.first) != effective_sig(c, kv.first)) kv.second.consumed = true;
    }
    ctx_ = c;
    rebuild();
    for (BindRt& r : rt_) r.prev = false;   // the new context starts with a clean edge state
    for (int b : cur_) rt_[b].prev = binding_active(b, now);   // already-held inputs do not fire an edge on entry
}

Ctx Engine::context() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ctx_;
}

void Engine::press(const InputId& id, uint64_t now) {
    InState& s = in_[id];
    if (s.held && !s.lifted) return;
    if (s.held) lift(id, s.lift_ns, now);   // pressed again before the game saw the first press
    s.held = true;
    s.consumed = false;
    s.seen = false;
    const bool quick_again = s.had_release;
    const uint64_t last_release = s.release_ns;
    s.press_ns = now;
    for (int b : effective(ctx_, id)) {
        const Binding& bind = st_.bindings[b];
        BindRt& r = rt_[b];
        switch (bind.trig) {
            case Trig::Toggle: r.toggled = !r.toggled; break;
            case Trig::DoubleTap: {
                const uint64_t window = static_cast<uint64_t>(bind.ms > 0 ? bind.ms : st_.timing.double_ms) * kMs;
                r.dt_on = quick_again && now >= last_release && now - last_release <= window;
                break;
            }
            default: break;
        }
    }
}

void Engine::release(const InputId& id, uint64_t now) {
    auto it = in_.find(id);
    if (it == in_.end() || !it->second.held || it->second.lifted) return;
    if (frames_used_ && !was_read(it->second)) {
        it->second.lifted = true;
        it->second.lift_ns = now;
        return;
    }
    lift(id, now, now);
}

void Engine::lift(const InputId& id, uint64_t at, uint64_t now) {
    InState& s = in_[id];
    s.held = s.lifted = false;
    s.release_ns = at;
    s.had_release = true;
    if (!s.consumed) {
        for (int b : effective(ctx_, id)) {
            const Binding& bind = st_.bindings[b];
            BindRt& r = rt_[b];
            if (bind.trig == Trig::Tap) {
                const uint64_t window = static_cast<uint64_t>(bind.ms > 0 ? bind.ms : st_.timing.tap_ms) * kMs;
                if (at - s.press_ns <= window) r.pulse_until = now + static_cast<uint64_t>(st_.timing.pulse_ms) * kMs;
            }
            if (bind.trig == Trig::DoubleTap) r.dt_on = false;
        }
    }
    // a double tap that ends with the key up must not stay on
    for (size_t i = 0; i < st_.bindings.size(); ++i)
        if (st_.bindings[i].in == id && st_.bindings[i].trig == Trig::DoubleTap) rt_[i].dt_on = false;
    s.consumed = false;
}

void Engine::key(int scancode, bool down, uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    step(now);
    if (down) press(key_id(scancode), now); else release(key_id(scancode), now);
    step(now);
}

void Engine::mouse_button(int button, bool down, uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    step(now);
    if (down) press(mouse_id(button), now); else release(mouse_id(button), now);
    step(now);
}

void Engine::wheel(int dir, uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    step(now);
    const InputId id = wheel_id(dir);
    for (int b : effective(ctx_, id)) {
        const Binding& bind = st_.bindings[b];
        BindRt& r = rt_[b];
        if (bind.trig == Trig::Toggle) r.toggled = !r.toggled;
        else r.pulse_until = now + static_cast<uint64_t>(st_.timing.pulse_ms) * kMs;
    }
    step(now);
}

void Engine::release_all(uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    step(now);
    for (auto& kv : in_) {
        InState& s = kv.second;
        if (!s.held) continue;
        s.held = s.lifted = false;
        s.release_ns = now;
        s.had_release = true;
        s.consumed = false;
    }
    for (BindRt& r : rt_) { r.dt_on = false; r.pulse_until = 0; }
    sels_.clear();
    step(now);
}

bool Engine::binding_active(int b, uint64_t now) const {
    const Binding& bind = st_.bindings[b];
    const BindRt& r = rt_[b];
    if (bind.in.kind == InKind::Wheel) return bind.trig == Trig::Toggle ? r.toggled : now < r.pulse_until;
    auto it = in_.find(bind.in);
    const bool held = it != in_.end() && it->second.held && !it->second.consumed;
    switch (bind.trig) {
        case Trig::Press: return held;
        case Trig::Tap: return now < r.pulse_until;
        case Trig::Hold: {
            const uint64_t delay = static_cast<uint64_t>(bind.ms > 0 ? bind.ms : st_.timing.hold_ms) * kMs;
            return held && now >= it->second.press_ns && now - it->second.press_ns >= delay;
        }
        case Trig::Toggle: return r.toggled;
        case Trig::DoubleTap: return held && r.dt_on;
    }
    return false;
}

void Engine::set_aux_sticks(float lx, float ly, float rx, float ry) {
    std::lock_guard<std::mutex> lk(mu_);
    aux_[0] = lx; aux_[1] = ly; aux_[2] = rx; aux_[3] = ry;
}

void Engine::set_touch(float lx, float ly, float rx, float ry, uint64_t held) {
    std::lock_guard<std::mutex> lk(mu_);
    touch_[0] = lx; touch_[1] = ly; touch_[2] = rx; touch_[3] = ry;
    touch_held_ = held;
}

void Engine::pulse(Act a, uint64_t now, int ms) {
    std::lock_guard<std::mutex> lk(mu_);
    const uint64_t p = static_cast<uint64_t>(ms > 0 ? ms : st_.timing.pulse_ms) * kMs;
    uint64_t start = now;
    for (const Sel& s : sels_) start = std::max(start, s.end + p);
    sels_.push_back({a, start, start + p});
}

void Engine::on_activate(int b, uint64_t) {
    const Binding& bind = st_.bindings[b];
    acts_[static_cast<int>(bind.act)]++;
    last_ = bind.act;
}

void Engine::step(uint64_t now) {
    for (int b : cur_) {
        const bool a = binding_active(b, now);
        if (a && !rt_[b].prev) on_activate(b, now);
        rt_[b].prev = a;
    }
}

EngineOut Engine::output(uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    step(now);
    EngineOut o;
    float lx = 0, ly = 0, rx = 0, ry = 0;
    auto add = [&](const Output& x) { o.buttons |= x.buttons; lx += x.lx; ly += x.ly; rx += x.rx; ry += x.ry; };
    for (auto& [id, s] : in_)
        if (s.held && !s.seen) s.seen = true, s.seen_frame = frame_;
    bool on[kActCount] = {};
    for (int b : cur_)
        if (binding_active(b, now)) on[static_cast<int>(st_.bindings[b].act)] = true;
    for (int a = 1; a < kActCount; ++a) {
        if (on[a] || (touch_held_ >> a & 1)) add(st_.out[a]);
    }
    bool retired = false;
    for (auto it = sels_.begin(); it != sels_.end();) {
        if (it->seen && now >= it->end && (!frames_used_ || frame_ - it->seen_frame >= kPulseFrames)) { it = sels_.erase(it); retired = true; }
        else ++it;
    }
    if (!retired && !sels_.empty() && now >= sels_.front().start) {       // a poll that retired a pulse shows nothing: the release gap
        add(st_.out[static_cast<int>(sels_.front().act)]);
        if (!sels_.front().seen) sels_.front().seen_frame = frame_;
        sels_.front().seen = true;
    }
    lx += aux_[0] + touch_[0]; ly += aux_[1] + touch_[1]; rx += aux_[2] + touch_[2]; ry += aux_[3] + touch_[3];
    clamp_stick(lx, ly);
    clamp_stick(rx, ry);
    o.lx = lx; o.ly = ly; o.rx = rx; o.ry = ry;
    return o;
}

void Engine::frame_tick(uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    frames_used_ = true;
    ++frame_;
    step(now);
    for (auto& [id, s] : in_)
        if (s.lifted && was_read(s)) lift(id, s.lift_ns, now);
    step(now);
}

bool Engine::input_held(const InputId& id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = in_.find(id);
    return it != in_.end() && it->second.held;
}

bool Engine::act_active(Act a, uint64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    step(now);
    for (int b : cur_)
        if (st_.bindings[b].act == a && binding_active(b, now)) return true;
    return false;
}

uint64_t Engine::activations(Act a) const {
    std::lock_guard<std::mutex> lk(mu_);
    return acts_[static_cast<int>(a)];
}

Act Engine::last_activated() const {
    std::lock_guard<std::mutex> lk(mu_);
    return last_;
}

}  // namespace nxrt::play
