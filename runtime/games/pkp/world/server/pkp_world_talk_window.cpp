// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the message window of a talk the server runs for a player (pkp_world_talk_window.h).
#include "world/server/pkp_world_talk_window.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_talk_text.h"

namespace nxrt::games::pkp::world::server::talk_window {
namespace {

using proto::kTag;
namespace L = layout;

enum Fn : unsigned {
    CanOpen, Open, OpenTimed, CanNext, Next, Showing, Auto, Choices, ChoiceArg, Picked, PickedIndex,
    ChoiceDone, ChoiceClose, ChoiceDone2, ChoiceClose2, Up, UpClosable, Close, CloseStyle, kFns
};
constexpr const char* kFnNames[kFns] = {"can-open", "open", "open-timed", "can-next", "next", "showing", "auto", "choices", "choice-arg",
                                        "picked", "picked-index", "choice-done", "choice-close", "choice-done2", "choice-close2", "up",
                                        "up-closable", "close", "close-style"};
constexpr uint64_t kFnAddr[kFns] = {L::kWinCanOpen, L::kWinOpen, L::kWinOpenTimed, L::kWinCanNext, L::kWinNext, L::kWinShowing, L::kWinAuto,
                                    L::kWinChoices, L::kWinChoiceArg, L::kWinPicked, L::kWinPickedIndex, L::kWinChoiceDone,
                                    L::kWinChoiceClose, L::kWinChoiceDone2, L::kWinChoiceClose2, L::kWinUp, L::kWinUpClosable, L::kWinClose,
                                    L::kWinCloseStyle};

struct Window {
    unsigned lane = 0;
    std::string name;   // the causer's, for the texts' name tags
    bool up = false, showing = false, choosing = false, timed = false;
    int32_t picked = -1;
    uint32_t picked_index = 0, seq = 0;
    std::vector<uint16_t> ids;
    unsigned cancel = 0;
    std::array<uint64_t, kFns> calls{};
    uint64_t text_fails = 0;
};

uint64_t g_base = 0;
std::map<uint32_t, Window> g_windows;      // by talk
std::array<uint32_t, kLanes> g_live{};     // the talk whose window answers the lane's calls (0: none, the game's own window)
std::vector<Shown> g_shown;
uint32_t g_seq = 0;

Window* live(unsigned lane) {
    if (lane >= kLanes || !g_live[lane]) return nullptr;
    auto it = g_windows.find(g_live[lane]);
    return it == g_windows.end() ? nullptr : &it->second;
}

std::string text_line(const proto::TextPair& t) {
    std::string s = t.expanded.size() > 160 ? t.expanded.substr(0, 160) + "..." : t.expanded;
    for (char& ch : s)
        if (ch == '\n' || ch == '\r') ch = '|';
    return s;
}

// The text ref at `ref` resolved for the talk's causer (pkp_world_talk_text.h), logged when it changed anything or failed.
void add_text(::Ctx* c, uint32_t talk, Window& w, uint64_t ref, std::vector<proto::TextPair>* out) {
    proto::TextPair t;
    std::string why;
    if (!talk_text::resolve(c, g_base, w.lane, ref, w.name, &t, &why)) {
        if (++w.text_fails <= 5)
            NXLOG_I(kTag, "talk window: talk %u: text kind 0x%x id 0x%x not resolved (%s): the client expands it itself", talk, guest::rd<uint32_t>(ref),
                    guest::rd<uint16_t>(ref + 8), why.c_str());
        return;
    }
    if (t.raw != t.expanded && t.raw.find('<') != std::string::npos)
        NXLOG_I(kTag, "talk window: talk %u: text kind 0x%x id 0x%x resolved for %s%s%s: \"%s\"", talk, guest::rd<uint32_t>(ref),
                guest::rd<uint16_t>(ref + 8), w.name.empty() ? "the server" : w.name.c_str(), why.empty() ? "" : ", ", why.c_str(), text_line(t).c_str());
    out->push_back(std::move(t));
}

// The message object as sent: its bytes, the args pointer made an offset into them (a client points it at its own copy).
std::vector<uint8_t> copy_message(uint64_t m, std::string* line) {
    std::vector<uint8_t> b(proto::kMessageBytes);
    std::memcpy(b.data(), reinterpret_cast<const void*>(m), b.size());
    const uint64_t args = guest::rd<uint64_t>(m + proto::kMessageArgsPtr);
    const uint64_t off = args >= m && args < m + proto::kMessageBytes ? args - m : 0;
    std::memcpy(b.data() + proto::kMessageArgsPtr, &off, sizeof off);
    const uint64_t n = guest::rd<uint64_t>(m + 0x18);
    char t[160];
    std::snprintf(t, sizeof t, "text kind 0x%x id 0x%x (%u), %llu args%s", guest::rd<uint32_t>(m), guest::rd<uint16_t>(m + 8), guest::rd<uint16_t>(m + 8),
                  static_cast<unsigned long long>(n), off ? "" : " (the args pointer is not inside the object: sent as 0)");
    *line = t;
    for (uint64_t i = 0; i < n && i < proto::kMessageArgCount && off; ++i) {
        std::snprintf(t, sizeof t, "%s arg %llu type %u", i ? "," : ":", static_cast<unsigned long long>(i),
                      guest::rd<uint32_t>(m + off + i * proto::kMessageArgSize));
        *line += t;
    }
    return b;
}

void show_message(::Ctx* c, uint32_t talk, Window& w, uint64_t m, uint8_t mode) {
    Shown s;
    s.talk = talk;
    s.lane = w.lane;
    s.type = proto::PresentType::Message;
    s.seq = ++g_seq;
    s.mode = mode;
    std::string line;
    s.msg = copy_message(m, &line);
    add_text(c, talk, w, m, &s.texts);
    w.up = w.showing = true;
    w.timed = mode == 2;
    w.picked = -1;
    w.seq = s.seq;
    NXLOG_I(kTag, "talk window: talk %u lane %u message %u (%s): %s; \"%s\"; waits for the causer's advance", talk, w.lane, s.seq,
            mode == 0 ? "new window" : mode == 1 ? "next text" : "timed window", line.c_str(),
            s.texts.empty() ? "(no text)" : text_line(s.texts[0]).c_str());
    g_shown.push_back(std::move(s));
}

void show_choices(::Ctx* c, uint32_t talk, Window& w, uint64_t list) {
    Shown s;
    s.talk = talk;
    s.lane = w.lane;
    s.type = proto::PresentType::Choices;
    s.seq = ++g_seq;
    const uint32_t n = guest::rd<uint8_t>(list + proto::kChoiceTailAt);   // u8 (0x4506e0)
    std::string line;
    char t[48];
    for (uint32_t i = 0; i < n && i < proto::kChoiceMax; ++i) {
        const uint64_t e = list + i * proto::kChoiceEntry;
        s.kinds.push_back(guest::rd<uint32_t>(e + proto::kChoiceKind));
        s.ids.push_back(guest::rd<uint16_t>(e + proto::kChoiceId));
        add_text(c, talk, w, e + proto::kChoiceKind, &s.texts);   // the entry's text ref starts at its kind
        std::snprintf(t, sizeof t, "%s0x%x (kind 0x%x)", i ? ", " : "", s.ids.back(), s.kinds.back());
        line += t;
    }
    std::memcpy(s.tail, reinterpret_cast<const void*>(list + proto::kChoiceTailAt), sizeof s.tail);
    w.ids = s.ids;
    w.cancel = guest::rd<uint32_t>(list + proto::kChoiceTailAt + 4);
    w.choosing = true;
    w.picked = -1;
    w.seq = s.seq;
    std::string texts;
    for (const proto::TextPair& p : s.texts) texts += (texts.empty() ? "\"" : ", \"") + text_line(p) + "\"";
    NXLOG_I(kTag, "talk window: talk %u lane %u choices %u: %u entries [%s] %s, cancel index %u%s; waits for the causer's pick", talk, w.lane, s.seq, n,
            line.c_str(), texts.c_str(), w.cancel, n > proto::kChoiceMax ? " (more than the list holds: cut)" : "");
    g_shown.push_back(std::move(s));
}

void close(uint32_t talk, Window& w, uint8_t mode, bool tell) {
    if (!w.up) return;
    w.up = w.showing = w.choosing = false;
    NXLOG_I(kTag, "talk window: talk %u lane %u window closed (%s%s)", talk, w.lane, mode ? "close style" : "close", tell ? "" : ", already down for the causer");
    if (!tell) return;
    Shown s;
    s.talk = talk;
    s.lane = w.lane;
    s.type = proto::PresentType::Close;
    s.mode = mode;
    g_shown.push_back(std::move(s));
}

template <unsigned F>
int on_win(::Ctx* c, uint64_t, void*) {
    if (!g_base) return 0;
    const unsigned lane = static_cast<unsigned>(c->x[0] & 0xff);
    Window* wp = live(lane);
    if (!wp) return 0;
    Window& w = *wp;
    const uint32_t talk = g_live[lane];
    ++w.calls[F];
    uint64_t r = 0;
    switch (F) {
        case CanOpen: r = w.up ? 0 : 1; break;
        case Open:
        case OpenTimed:
        case Next:
            if (!guest::ok(c->x[1], proto::kMessageBytes)) {
                NXLOG_W(kTag, "talk window: talk %u lane %u %s with no message object (x1 0x%llx): nothing shown", talk, lane, kFnNames[F],
                        static_cast<unsigned long long>(c->x[1]));
                break;
            }
            show_message(c, talk, w, c->x[1], F == Open ? 0 : F == Next ? 1 : 2);
            r = F == Next ? 1 : w.seq;
            break;
        case CanNext: r = w.up ? 1 : 0; break;
        case Showing: r = w.showing ? 1 : 0; break;
        case Auto: r = 0; break;
        case Choices:
            if (!guest::ok(c->x[1], proto::kChoiceListBytes)) {
                NXLOG_W(kTag, "talk window: talk %u lane %u choices with no list (x1 0x%llx): refused", talk, lane, static_cast<unsigned long long>(c->x[1]));
                break;
            }
            show_choices(c, talk, w, c->x[1]);
            r = 1;
            break;
        case ChoiceArg:
            for (auto it = g_shown.rbegin(); it != g_shown.rend(); ++it)
                if (it->talk == talk) {
                    if (it->type == proto::PresentType::Choices) it->value = static_cast<uint32_t>(c->x[1]);
                    break;
                }
            break;
        case Picked: r = static_cast<uint32_t>(w.picked); break;
        case PickedIndex: r = w.picked_index; break;
        case ChoiceDone:
        case ChoiceDone2: r = 0; break;   // the pick already took the list down here
        case ChoiceClose:
        case ChoiceClose2: break;
        case Up:
        case UpClosable: r = w.up ? 1 : 0; break;
        case Close: close(talk, w, 0, true); break;
        case CloseStyle: close(talk, w, 1, true); break;
        default: break;
    }
    c->x[0] = r;
    return 1;
}

template <unsigned... F>
void add_all(HookSet& hooks, uint64_t base, std::integer_sequence<unsigned, F...>) {
    (hooks.add_entry(base + kFnAddr[F], &on_win<F>), ...);
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    add_all(hooks, base, std::make_integer_sequence<unsigned, kFns>{});
    NXLOG_I(kTag, "talk window: up (%u window functions answered for the talks the server runs; other lanes run the game's window)", kFns);
}

void stop() {
    g_base = 0;
    g_windows.clear();
    g_live = {};
    g_shown.clear();
}

void bind(unsigned lane, uint32_t talk, const std::string& causer_name) {
    if (lane >= kLanes) return;
    Window w;
    w.lane = lane;
    w.name = causer_name;
    g_windows[talk] = std::move(w);
    g_live[lane] = talk;
}

void select(unsigned lane, uint32_t talk) {
    if (lane < kLanes) g_live[lane] = g_windows.count(talk) ? talk : 0;
}

void release(unsigned lane) {
    if (lane < kLanes) g_live[lane] = 0;
}

void unbind(uint32_t talk) {
    auto it = g_windows.find(talk);
    if (it == g_windows.end()) return;
    close(talk, it->second, 0, true);
    for (uint32_t& l : g_live)
        if (l == talk) l = 0;
    g_windows.erase(it);
}

std::vector<Shown> take() {
    std::vector<Shown> v;
    v.swap(g_shown);
    return v;
}

bool waiting(uint32_t talk, Wait* w) {
    auto it = g_windows.find(talk);
    if (it == g_windows.end()) return false;
    const Window& l = it->second;
    if (l.choosing && l.picked < 0) {
        *w = Wait{proto::PresentType::Choices, l.seq, l.ids.size(), l.cancel};
        return true;
    }
    if (l.showing || (l.timed && l.picked < 0)) {
        *w = Wait{proto::PresentType::Message, l.seq, 0, 0};
        return true;
    }
    return false;
}

bool answer(uint32_t talk, const proto::Answer& a, std::string* why) {
    Wait w;
    if (!waiting(talk, &w)) {
        *why = "the talk's window waits for nothing";
        return false;
    }
    if (a.seq != w.seq) {
        *why = "it answers " + std::to_string(a.seq) + ", the window waits on " + std::to_string(w.seq);
        return false;
    }
    Window& l = g_windows[talk];
    if (w.type == proto::PresentType::Message) {
        if (a.type != proto::AnswerType::Advance) {
            *why = "a message waits for an advance";
            return false;
        }
        l.showing = false;
        if (l.timed) {
            l.picked = 0;
            l.picked_index = 0;
        }
        return true;
    }
    if (a.type != proto::AnswerType::Choice || a.index >= w.n) {
        *why = a.type != proto::AnswerType::Choice ? "a choice list waits for a pick" : "index " + std::to_string(a.index) + " of " + std::to_string(w.n);
        return false;
    }
    if (a.text_id != l.ids[a.index])
        NXLOG_I(kTag, "talk window: talk %u pick %u says text 0x%x, the list has 0x%x there (the server's list wins)", talk, a.index, a.text_id,
                l.ids[a.index]);
    l.picked = l.ids[a.index];
    l.picked_index = a.index;
    l.choosing = false;
    return true;
}

void closed_by_causer(uint32_t talk) {
    auto it = g_windows.find(talk);
    if (it != g_windows.end()) close(talk, it->second, 0, false);
}

bool up(uint32_t talk) {
    auto it = g_windows.find(talk);
    return it != g_windows.end() && it->second.up;
}

std::string census(uint32_t talk) {
    auto it = g_windows.find(talk);
    if (it == g_windows.end()) return "no window";
    std::string s;
    char t[48];
    for (unsigned f = 0; f < kFns; ++f) {
        if (!it->second.calls[f]) continue;
        std::snprintf(t, sizeof t, "%s%s %llu", s.empty() ? "" : ", ", kFnNames[f], static_cast<unsigned long long>(it->second.calls[f]));
        s += t;
    }
    return s.empty() ? "no window calls" : s;
}

}  // namespace nxrt::games::pkp::world::server::talk_window
