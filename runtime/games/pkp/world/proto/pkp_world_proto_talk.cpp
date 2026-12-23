// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: talks, Present and Answer (pkp_world_proto.h, P5a).
//
// Present: u32 talk, u8 type, u8 flags, u8 causer, u8 lane, then by type: Start u16 chara; Message u32 seq, u8 mode, u16 length, the
// message bytes; Choices u32 seq, u8 n, n x (u32 kind, u16 id), the tail bytes, u32 value; Close u8 mode; Cue u32 value, u32 track,
// u32 argc, u16 n + n bytes of args, u16 n + n bytes of the image (P6d; n 0: a cue for the log only); End str why;
// Queued u32 value, str why; Ui u32 seq, u32 value, u32 track, u32 argc, u16 n + n bytes of args, u16 n + n bytes of the image. Message
// and Choices end with u8 n texts (str raw, str expanded each; P5b). Answer: u32 talk, u32 seq, u8 type, u8 index, u16 text id, str text;
// UiDone adds u16 n patches (u16 at, u16 k, k bytes), u8 n items (u32 item, i32 count), i32 money, u8 n fields (u32 at, u8 size, u32 value).
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::proto {
namespace {

bool finish(const Reader& r, const char* what, std::string* why) {
    if (r.done()) return true;
    *why = std::string(what) + (r.ok ? " has bytes after its end" : " is cut short");
    return false;
}

std::string cut(const std::string& s) { return s.size() <= kTextMax ? s : s.substr(0, kTextMax); }

void put_texts(Writer& w, const std::vector<TextPair>& t) {
    const size_t k = t.size() < 8 ? t.size() : 8;
    w.u8(static_cast<uint8_t>(k));
    for (size_t i = 0; i < k; ++i) w.str(cut(t[i].raw)).str(cut(t[i].expanded));
}

void get_texts(Reader& r, std::vector<TextPair>* t) {
    const size_t k = r.u8();
    t->resize(k);
    for (size_t i = 0; i < k && r.ok; ++i) {
        (*t)[i].raw = r.str();
        (*t)[i].expanded = r.str();
    }
}

void put_blob(Writer& w, const std::vector<uint8_t>& b) {
    const size_t k = b.size() < 0xffff ? b.size() : 0xffff;
    w.u16(static_cast<uint16_t>(k)).bytes(b.data(), k);
}

bool get_blob(Reader& r, std::vector<uint8_t>* b, size_t max) {
    const size_t k = r.u16();
    if (k > max || !r.need(k)) return false;
    b->resize(k);
    r.bytes(b->data(), k);
    return true;
}

}  // namespace

const char* present_name(PresentType t) {
    switch (t) {
        case PresentType::Start: return "start";
        case PresentType::Message: return "message";
        case PresentType::Choices: return "choices";
        case PresentType::Close: return "close";
        case PresentType::Cue: return "cue";
        case PresentType::End: return "end";
        case PresentType::Queued: return "queued";
        case PresentType::RemoteUi: return "remote-ui";
    }
    return "?";
}

std::vector<uint8_t> encode(const Present& p) {
    Writer w;
    w.u32(p.talk).u8(static_cast<uint8_t>(p.type)).u8(p.flags).u8(p.causer).u8(p.lane);
    switch (p.type) {
        case PresentType::Start: w.u16(p.chara); break;
        case PresentType::Message: {
            const size_t k = p.msg.size() < kMessageBytes ? p.msg.size() : kMessageBytes;
            w.u32(p.seq).u8(p.mode).u16(static_cast<uint16_t>(k)).bytes(p.msg.data(), k);
            put_texts(w, p.texts);
            break;
        }
        case PresentType::Choices: {
            const size_t k = p.choice_ids.size() < kChoiceMax ? p.choice_ids.size() : kChoiceMax;
            w.u32(p.seq).u8(static_cast<uint8_t>(k));
            for (size_t i = 0; i < k; ++i) w.u32(i < p.choice_kinds.size() ? p.choice_kinds[i] : 0).u16(p.choice_ids[i]);
            w.bytes(p.choice_tail, sizeof p.choice_tail).u32(p.value);
            put_texts(w, p.texts);
            break;
        }
        case PresentType::Close: w.u8(p.mode); break;
        case PresentType::Cue:
            w.u32(p.value).u32(p.ui_track).u32(p.ui_argc);
            put_blob(w, p.ui_args);
            put_blob(w, p.ui_image);
            break;
        case PresentType::End: w.str(p.why); break;
        case PresentType::Queued: w.u32(p.value).str(p.why); break;
        case PresentType::RemoteUi:
            w.u32(p.seq).u8(static_cast<uint8_t>(p.ui_kind));
            for (uint32_t v : p.ui_p) w.u32(v);
            put_blob(w, p.ui_blob);
            break;
    }
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Present* p, std::string* why) {
    Reader r(body, n);
    p->talk = r.u32();
    const uint8_t t = r.u8();
    p->type = static_cast<PresentType>(t);
    p->flags = r.u8();
    p->causer = r.u8();
    p->lane = r.u8();
    switch (p->type) {
        case PresentType::Start: p->chara = r.u16(); break;
        case PresentType::Message: {
            p->seq = r.u32();
            p->mode = r.u8();
            const size_t k = r.u16();
            if (k > kMessageBytes || !r.need(k)) {
                *why = "a message present of " + std::to_string(k) + " bytes";
                return false;
            }
            p->msg.resize(k);
            r.bytes(p->msg.data(), k);
            get_texts(r, &p->texts);
            break;
        }
        case PresentType::Choices: {
            p->seq = r.u32();
            const size_t k = r.u8();
            if (k > kChoiceMax) {
                *why = "a choices present of " + std::to_string(k) + " entries";
                return false;
            }
            p->choice_kinds.resize(k);
            p->choice_ids.resize(k);
            for (size_t i = 0; i < k; ++i) {
                p->choice_kinds[i] = r.u32();
                p->choice_ids[i] = r.u16();
            }
            r.bytes(p->choice_tail, sizeof p->choice_tail);
            p->value = r.u32();
            get_texts(r, &p->texts);
            break;
        }
        case PresentType::Close: p->mode = r.u8(); break;
        case PresentType::Cue:
            p->value = r.u32();
            p->ui_track = r.u32();
            p->ui_argc = r.u32();
            if (!get_blob(r, &p->ui_args, kUiArgsMax * 8) || !get_blob(r, &p->ui_image, kRunnerImage)) {
                *why = "a cue present with arguments or an image too long";
                return false;
            }
            break;
        case PresentType::End: p->why = r.str(); break;
        case PresentType::Queued:
            p->value = r.u32();
            p->why = r.str();
            break;
        case PresentType::RemoteUi:
            p->seq = r.u32();
            p->ui_kind = static_cast<RemoteUiKind>(r.u8());
            for (uint32_t& v : p->ui_p) v = r.u32();
            if (!get_blob(r, &p->ui_blob, 64)) {
                *why = "a remote-ui present blob too long";
                return false;
            }
            break;
        default:
            *why = "unknown present type " + std::to_string(t);
            return false;
    }
    return finish(r, "a present", why);
}

std::vector<uint8_t> encode(const Answer& a) {
    Writer w;
    w.u32(a.talk).u32(a.seq).u8(static_cast<uint8_t>(a.type)).u8(a.index).u16(a.text_id).str(a.text);
    if (a.type == AnswerType::UiResult) {
        const uint8_t cnt = a.ui_count <= 6 ? a.ui_count : 6;
        w.u8(a.ui_status).u8(cnt);
        for (uint8_t i = 0; i < cnt; ++i) w.u32(a.ui_vals[i]);
    }
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Answer* a, std::string* why) {
    Reader r(body, n);
    a->talk = r.u32();
    a->seq = r.u32();
    const uint8_t t = r.u8();
    a->type = static_cast<AnswerType>(t);
    a->index = r.u8();
    a->text_id = r.u16();
    a->text = r.str();
    if (r.ok && (t < 1 || t > 4)) {
        *why = "unknown answer type " + std::to_string(t);
        return false;
    }
    if (r.ok && a->type == AnswerType::UiResult) {
        a->ui_status = r.u8();
        a->ui_count = r.u8();
        if (a->ui_count > 6) {
            *why = "ui-result answer has too many values";
            return false;
        }
        for (uint8_t i = 0; i < a->ui_count; ++i) a->ui_vals[i] = r.u32();
    }
    return finish(r, "an answer", why);
}

}  // namespace nxrt::games::pkp::world::proto
