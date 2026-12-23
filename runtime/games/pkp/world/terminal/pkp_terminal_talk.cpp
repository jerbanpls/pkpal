// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client native talk & choice presentation (pkp_terminal_talk.h).
#include "world/terminal/pkp_terminal_talk.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/terminal/pkp_terminal_talk_remote.h"

namespace nxrt::games::pkp::world::terminal::talk {
namespace {

namespace L = layout;
using proto::kTag;

constexpr uint64_t kMsgScratchRoom = 0x2000;
constexpr uint64_t kChoiceScratchRoom = 0x5000;
constexpr uint64_t kScratchObjOff = 0x10;
constexpr uint64_t kMsgStrOff = 0x400;
constexpr uint64_t kChoiceStrOff = 0x1500;
constexpr uint64_t kChoiceStrStride = 0x400;

struct State {
    std::mutex mu;
    bool is_open = false;
    bool is_choices = false;
    uint32_t talk_id = 0;
    uint32_t seq = 0;
    uint16_t chara = 0;
    std::string message;
    std::vector<std::string> choices;
    std::deque<proto::Present> inbox;
    std::vector<proto::Answer> out;

    // Game-thread only: native 0xa9 / 0x27 polling state.
    bool waiting_advance = false;
    bool waiting_choice = false;
    uint32_t wait_talk = 0;
    uint32_t wait_seq = 0;
    int wait_frames = 0;
    int can_open_waits = 0;
    std::vector<uint16_t> wait_choice_ids;
};

State& st() {
    static State s;
    return s;
}

void write_text_ref_utf8(uint64_t ref_addr, uint64_t str_addr, size_t str_cap, const std::string& utf8) {
    const size_t n = std::min(utf8.size(), str_cap > 0 ? str_cap - 1 : size_t{0});
    if (n) std::memcpy(reinterpret_cast<void*>(str_addr), utf8.data(), n);
    guest::wr<uint8_t>(str_addr + n, 0);

    guest::wr<uint32_t>(ref_addr, 0);
    guest::wr<uint16_t>(ref_addr + L::kTextRefTextId, static_cast<uint16_t>(L::kStringText));
    const uint64_t args_addr = ref_addr + proto::kMessageArgs;
    guest::wr<uint64_t>(ref_addr + proto::kMessageArgsPtr, args_addr);
    guest::wr<uint64_t>(ref_addr + L::kTextRefArgsCount, 1);
    guest::wr<uint64_t>(ref_addr + L::kTextRefArgsCap, proto::kMessageArgCount);
    guest::wr<uint32_t>(args_addr, L::kTextArgTypePtr);
    guest::wr<uint64_t>(args_addr + L::kTextArgPtrOff, str_addr);
}

bool show_native_message(::Ctx* c, uint64_t base, const proto::Present& p) {
    const uint64_t win_up = guest::call(c, base + L::kWinUp, 0) & 1;
    if (p.mode != 1 && !win_up) {
        const uint64_t can_open = guest::call(c, base + L::kWinCanOpen, 0) & 1;
        if (!can_open) {
            State& s = st();
            if (++s.can_open_waits == 1 || s.can_open_waits % 60 == 0)
                NXLOG_W(kTag, "terminal talk: talk %u seq %u waiting for kWinCanOpen(0) (%d frames)", p.talk, p.seq, s.can_open_waits);
            return false;   // wait for previous window close animation to settle
        }
    }
    st().can_open_waits = 0;

    const uint64_t sp = guest::scratch(c, kMsgScratchRoom);
    const uint64_t msg_addr = sp + kScratchObjOff;
    const uint64_t str_addr = sp + kMsgStrOff;
    std::memset(reinterpret_cast<void*>(msg_addr), 0, proto::kMessageBytes);

    if (p.msg.size() == proto::kMessageBytes) {
        std::memcpy(reinterpret_cast<void*>(msg_addr), p.msg.data(), proto::kMessageBytes);
    }

    const std::string* expanded = (!p.texts.empty() && !p.texts[0].expanded.empty()) ? &p.texts[0].expanded : nullptr;
    if (expanded) {
        write_text_ref_utf8(msg_addr, str_addr, kMsgScratchRoom - kMsgStrOff, *expanded);
    } else if (p.msg.size() == proto::kMessageBytes) {
        // Rebase the server's relative args offset into our scratch Message copy.
        const uint64_t off = guest::rd<uint64_t>(msg_addr + proto::kMessageArgsPtr);
        if (off && off < proto::kMessageBytes) guest::wr<uint64_t>(msg_addr + proto::kMessageArgsPtr, msg_addr + off);
    }
    // Always allow kWinClose(0) to dismiss cleanly when the server ends the talk.
    guest::wr<uint8_t>(msg_addr + L::kMsgClosable, 1);

    if (win_up) {
        guest::call(c, base + L::kWinNext, 0, msg_addr, 0, 0, 0, sp);
    } else if (p.mode == 2) {
        guest::call_nf<4, 1>(c, base + L::kWinOpenTimed, {0, msg_addr, 1, 1}, {L::kWinTimedSeconds}, nullptr, sp);
    } else {
        guest::call(c, base + L::kWinOpen, 0, msg_addr, 0, 0, 0, sp);
    }
    NXLOG_I(kTag, "terminal talk: native %s talk %u seq %u (mode=%u, expanded=%zu B)",
            win_up ? "kWinNext" : (p.mode == 2 ? "kWinOpenTimed" : "kWinOpen"), p.talk, p.seq, p.mode, expanded ? expanded->size() : size_t{0});
    return true;
}

void show_native_choices(::Ctx* c, uint64_t base, const proto::Present& p) {
    const uint64_t sp = guest::scratch(c, kChoiceScratchRoom);
    const uint64_t list_addr = sp + kScratchObjOff;
    guest::call(c, base + L::kChoiceListInit, list_addr, 0, 0, 0, 0, sp);

    std::memcpy(reinterpret_cast<void*>(list_addr + proto::kChoiceTailAt), p.choice_tail, proto::kChoiceTail);

    const size_t n = std::min<size_t>(p.choice_ids.size(), proto::kChoiceMax);
    for (size_t i = 0; i < n; ++i) {
        const uint64_t entry = list_addr + static_cast<uint64_t>(i) * proto::kChoiceEntry;
        const uint64_t ref = entry + proto::kChoiceKind;
        guest::wr<uint32_t>(list_addr + L::kChoiceIds + static_cast<uint64_t>(i) * 4, p.choice_ids[i]);
        if (i < p.texts.size() && !p.texts[i].expanded.empty()) {
            const uint64_t str_addr = sp + kChoiceStrOff + static_cast<uint64_t>(i) * kChoiceStrStride;
            write_text_ref_utf8(ref, str_addr, kChoiceStrStride, p.texts[i].expanded);
        } else {
            const uint32_t kind = i < p.choice_kinds.size() ? p.choice_kinds[i] : 0;
            guest::wr<uint32_t>(ref, kind);
            guest::wr<uint16_t>(ref + L::kTextRefTextId, p.choice_ids[i]);
        }
    }

    guest::call(c, base + L::kWinChoices, 0, list_addr, 0, 0, 0, sp);
    if (p.value != 0) guest::call(c, base + L::kWinChoiceArg, 0, p.value, 0, 0, 0, sp);
    NXLOG_I(kTag, "terminal talk: native kWinChoices talk %u seq %u (%zu choices, arg=%u)", p.talk, p.seq, n, p.value);
}

void close_native_window(::Ctx* c, uint64_t base, uint8_t mode) {
    if (guest::call(c, base + L::kWinChoiceDone, 0) & 1) guest::call(c, base + L::kWinChoiceClose, 0);
    if (guest::call(c, base + L::kWinUp, 0) & 1) guest::call(c, base + (mode ? L::kWinCloseStyle : L::kWinClose), 0);
}

void push_answer(State& s, proto::Answer a) {
    std::lock_guard<std::mutex> lk(s.mu);
    s.out.push_back(std::move(a));
}

}  // namespace

void clear() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.is_open = false;
    s.is_choices = false;
    s.talk_id = 0;
    s.seq = 0;
    s.chara = 0;
    s.message.clear();
    s.choices.clear();
    s.inbox.clear();
    s.out.clear();
    s.waiting_advance = false;
    s.waiting_choice = false;
    s.wait_talk = 0;
    s.wait_seq = 0;
    s.wait_frames = 0;
    s.can_open_waits = 0;
    s.wait_choice_ids.clear();
    talk_remote::clear();
}

bool open() {
    std::lock_guard<std::mutex> lk(st().mu);
    return st().is_open;
}

#if NXRT_TESTTOOLS
Snapshot snapshot() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    return {s.is_open, s.is_choices, s.talk_id, s.chara, s.message, s.choices};
}
#endif

void on_present(const proto::Present& p) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    switch (p.type) {
        case proto::PresentType::Start:
            s.is_open = true;
            s.is_choices = false;
            s.talk_id = p.talk;
            s.seq = p.seq;
            s.chara = p.chara;
            s.message.clear();
            s.choices.clear();
            break;
        case proto::PresentType::Message:
            s.is_open = true;
            s.is_choices = false;
            s.talk_id = p.talk;
            s.seq = p.seq;
            s.choices.clear();
            if (!p.texts.empty() && !p.texts[0].expanded.empty()) s.message = p.texts[0].expanded;
            else if (!p.texts.empty() && !p.texts[0].raw.empty()) s.message = p.texts[0].raw;
            else s.message.clear();
            s.inbox.push_back(p);
            break;
        case proto::PresentType::Choices:
            s.is_open = true;
            s.is_choices = true;
            s.talk_id = p.talk;
            s.seq = p.seq;
            s.choices.clear();
            for (size_t i = 0; i < p.choice_ids.size(); ++i) {
                if (i < p.texts.size() && !p.texts[i].expanded.empty()) s.choices.push_back(p.texts[i].expanded);
                else if (i < p.texts.size() && !p.texts[i].raw.empty()) s.choices.push_back(p.texts[i].raw);
                else s.choices.push_back("Choice " + std::to_string(i + 1));
            }
            s.inbox.push_back(p);
            break;
        case proto::PresentType::Close:
        case proto::PresentType::End:
            if (p.talk == 0 || p.talk == s.talk_id) {
                s.is_open = false;
                s.is_choices = false;
                s.message.clear();
                s.choices.clear();
            }
            s.inbox.push_back(p);
            break;
        case proto::PresentType::Queued:
            NXLOG_I(kTag, "terminal talk: talk %u queued (#%u)", p.talk, p.value);
            break;
        case proto::PresentType::RemoteUi:
            s.inbox.push_back(p);
            break;
        default:
            break;
    }
}

void game_frame(::Ctx* c, uint64_t base, bool stage_up) {
    if (!c || !base || !stage_up) return;
    State& s = st();

    // 1. Drain server Presents and drive native 0xa9 / 0x27 windows.
    for (;;) {
        proto::Present p;
        {
            std::lock_guard<std::mutex> lk(s.mu);
            if (s.inbox.empty()) break;
            p = s.inbox.front();
        }
        bool consumed = true;
        switch (p.type) {
            case proto::PresentType::Message:
                consumed = show_native_message(c, base, p);
                if (consumed) {
                    s.waiting_advance = true;
                    s.waiting_choice = false;
                    s.wait_talk = p.talk;
                    s.wait_seq = p.seq;
                    s.wait_frames = 0;
                }
                break;
            case proto::PresentType::Choices:
                show_native_choices(c, base, p);
                s.waiting_choice = true;
                s.waiting_advance = false;
                s.wait_talk = p.talk;
                s.wait_seq = p.seq;
                s.wait_frames = 0;
                s.wait_choice_ids = p.choice_ids;
                break;
            case proto::PresentType::Close:
            case proto::PresentType::End:
                if (p.type == proto::PresentType::End) talk_remote::on_talk_end(c, base);
                if (p.talk == 0 || p.talk == s.wait_talk || !s.wait_talk) {
                    close_native_window(c, base, p.type == proto::PresentType::Close ? p.mode : 0);
                    s.waiting_advance = false;
                    s.waiting_choice = false;
                    s.wait_talk = 0;
                    s.wait_seq = 0;
                    s.wait_choice_ids.clear();
                }
                break;
            case proto::PresentType::RemoteUi:
                talk_remote::on_present(c, base, p);
                break;
            default:
                break;
        }
        if (!consumed) break;
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.inbox.empty()) s.inbox.pop_front();
    }

    // 2. Poll native 0xa9 / 0x27 completion and emit Answer (Advance / Choice).
    if (s.waiting_advance) {
        if (++s.wait_frames >= 2) {
            const int32_t showing = static_cast<int32_t>(guest::call(c, base + L::kWinShowing, 0));
            const uint64_t up = guest::call(c, base + L::kWinUp, 0) & 1;
            if (showing != -1 || !up) {
                NXLOG_I(kTag, "terminal talk: advance talk %u seq %u (showing=%d, up=%llu)", s.wait_talk, s.wait_seq, showing,
                        static_cast<unsigned long long>(up));
                proto::Answer a;
                a.talk = s.wait_talk;
                a.seq = s.wait_seq;
                a.type = proto::AnswerType::Advance;
                push_answer(s, std::move(a));
                s.waiting_advance = false;
            }
        }
    } else if (s.waiting_choice) {
        if (++s.wait_frames >= 2) {
            const int32_t picked = static_cast<int32_t>(guest::call(c, base + L::kWinPicked, 0));
            const uint64_t ch_open = guest::call(c, base + L::kWinChoiceDone, 0) & 1;
            if (picked >= 0 || !ch_open) {
                const int32_t idx = static_cast<int32_t>(guest::call(c, base + L::kWinPickedIndex, 0));
                if (ch_open) guest::call(c, base + L::kWinChoiceClose, 0);
                if (guest::call(c, base + L::kWinChoiceDone2, 0) & 1) guest::call(c, base + L::kWinChoiceClose2, 0);
                proto::Answer a;
                a.talk = s.wait_talk;
                a.seq = s.wait_seq;
                a.type = proto::AnswerType::Choice;
                a.index = idx >= 0 ? static_cast<uint8_t>(idx) : 0;
                if (picked >= 0) {
                    a.text_id = static_cast<uint16_t>(picked);
                } else if (idx >= 0 && static_cast<size_t>(idx) < s.wait_choice_ids.size()) {
                    a.text_id = s.wait_choice_ids[static_cast<size_t>(idx)];
                }
                NXLOG_I(kTag, "terminal talk: choice talk %u seq %u picked idx=%d id=0x%x (ch_open=%llu)", s.wait_talk, s.wait_seq, idx, a.text_id,
                        static_cast<unsigned long long>(ch_open));
                push_answer(s, std::move(a));
                s.waiting_choice = false;
                {
                    std::lock_guard<std::mutex> lk(s.mu);
                    s.is_choices = false;
                }
            }
        }
    }
    proto::Answer remote_ans;
    if (talk_remote::poll(c, base, &remote_ans)) {
        push_answer(s, std::move(remote_ans));
    }
}

std::vector<proto::Answer> take_answers() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::vector<proto::Answer> r;
    r.swap(s.out);
    return r;
}

}  // namespace nxrt::games::pkp::world::terminal::talk
