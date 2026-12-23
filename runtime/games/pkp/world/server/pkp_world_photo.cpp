// SPDX-License-Identifier: GPL-3.0-or-later
// World server: photo histories and island photo slots (pkp_world_photo.h).
#include "world/server/pkp_world_photo.h"

#include <cstring>
#include <deque>
#include <map>
#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_actions.h"
#include "world/shared/pkp_world_trip.h"

namespace nxrt::games::pkp::world::server::photo {
namespace {

using proto::kTag;
namespace L = layout;

struct Pending {
    unsigned slot = 0;
    std::string who;
    proto::Photo photo;
};

struct State {
    uint64_t base = 0;
    std::mutex mu;
    std::deque<Pending> queue;
    std::vector<Broadcast> broadcasts;
    // H19: island photo slots placed since this server started, per stage (stage -> island_slot -> Photo::PlaceSlot). Slots
    // placed before are not kept here: 0x610188 writes the slot images into STGDAT, so the join/arrival snapshot carries them;
    // this cache only covers placements between a joiner's save ask and its stream start (it is "awaiting" then and gets no
    // broadcast). Worst case 40 x 25 KB per join.
    std::map<uint8_t, std::map<uint16_t, proto::Photo>> stage_slots;
    uint8_t live_stage = 0;
    bool was_up = false;
    uint64_t ok_subject = 0;
    uint64_t ok_slot = 0;
    uint64_t refused = 0;
};

State& st() {
    static State s;
    return s;
}

uint8_t current_stage(uint64_t base) {
    const int s = trip::stage(base);
    return s > 0 && s <= 0xff ? static_cast<uint8_t>(s) : 0;
}

void replay_one(::Ctx* c, uint64_t base, Pending& p) {
    State& s = st();
    if (p.photo.type == proto::PhotoType::TookSubject) {
        const uint16_t subject = p.photo.subject_or_slot;
        if (subject < 1u || subject >= L::kPhotoHistoryBytes) {
            ++s.refused;
            NXLOG_W(kTag, "photo: refused TookSubject seq %u from %s (slot %u): subject %u out of range",
                    p.photo.seq, p.who.c_str(), p.slot, static_cast<unsigned>(subject));
            return;
        }
        std::string why;
        const bool ran = actions::act(c, p.slot, 0, "photo subject", [&]() {
            const uint64_t r = guest::deref(base + L::kSaveRoot);
            if (!r) return;
            const uint8_t before = guest::rd<uint8_t>(r + L::kPhotoHistory + subject);
            const uint8_t after = static_cast<uint8_t>(before | 0x1u);
            guest::wr<uint8_t>(r + L::kPhotoHistory + subject, after);
            guest::call(c, base + L::kHistoryReport, 4u, subject);
            NXLOG_I(kTag, "photo: replayed TookSubject seq %u for %s (slot %u): subject %u history 0x%02x->0x%02x",
                    p.photo.seq, p.who.c_str(), p.slot, static_cast<unsigned>(subject),
                    static_cast<unsigned>(before), static_cast<unsigned>(after));
        }, &why);
        if (ran) ++s.ok_subject;
        else {
            ++s.refused;
            NXLOG_W(kTag, "photo: TookSubject seq %u from %s failed: %s", p.photo.seq, p.who.c_str(), why.c_str());
        }
        return;
    }

    if (p.photo.type == proto::PhotoType::PlaceSlot) {
        const uint16_t slot = p.photo.subject_or_slot;
        const uint8_t stage = current_stage(base);
        if (slot >= L::kPhotoSlotCount || p.photo.image.size() > proto::kPhotoSlotMaxBytes) {
            ++s.refused;
            NXLOG_W(kTag, "photo: refused PlaceSlot seq %u from %s (slot %u): stage %u island_slot %u size %zu invalid",
                    p.photo.seq, p.who.c_str(), p.slot, static_cast<unsigned>(p.photo.stage), static_cast<unsigned>(slot), p.photo.image.size());
            return;
        }
        if (p.photo.stage != 0 && stage != 0 && p.photo.stage != stage) {
            ++s.refused;
            NXLOG_W(kTag, "photo: refused PlaceSlot seq %u from %s (slot %u): client stage %u != server stage %u (island_slot %u, %zu B)",
                    p.photo.seq, p.who.c_str(), p.slot, static_cast<unsigned>(p.photo.stage), static_cast<unsigned>(stage),
                    static_cast<unsigned>(slot), p.photo.image.size());
            return;
        }
        p.photo.stage = stage;
        bool wrote = false;
        std::string why;
        const bool ran = actions::act(c, p.slot, 0, "photo place slot", [&]() {
            const uint64_t r = guest::deref(base + L::kSaveRoot);
            if (!r) return;
            const uint64_t mgr = r + L::kPhotoSlots;
            if (!guest::ok(mgr + L::kPhotoSlotSizes + uint64_t{slot} * 8, 8)) return;
            const uint64_t buf = guest::rd<uint64_t>(mgr + L::kPhotoSlotBuf);
            if (!buf || !guest::ok(buf + uint64_t{slot} * proto::kPhotoSlotMaxBytes, proto::kPhotoSlotMaxBytes)) return;
            const uint64_t old_size = guest::rd<uint64_t>(mgr + L::kPhotoSlotSizes + uint64_t{slot} * 8);
            guest::wr<uint8_t>(mgr + L::kPhotoSlotValid + slot, p.photo.image.empty() ? 0u : 1u);
            guest::wr<uint64_t>(mgr + L::kPhotoSlotSizes + uint64_t{slot} * 8, static_cast<uint64_t>(p.photo.image.size()));
            if (!p.photo.image.empty()) {
                std::memcpy(reinterpret_cast<void*>(buf + uint64_t{slot} * proto::kPhotoSlotMaxBytes),
                            p.photo.image.data(), p.photo.image.size());
            }
            wrote = true;
            NXLOG_I(kTag, "photo: KEPT PlaceSlot stage=%u slot=%u size=%zu B (was %llu B) seq=%u from %s (pm_slot %u)",
                    static_cast<unsigned>(stage), static_cast<unsigned>(slot), p.photo.image.size(),
                    static_cast<unsigned long long>(old_size), p.photo.seq, p.who.c_str(), p.slot);
        }, &why);
        if (ran && wrote) {
            ++s.ok_slot;
            std::lock_guard<std::mutex> lk(s.mu);
            s.stage_slots[stage][slot] = p.photo;   // an empty image (slot cleared) is kept too: the catch-up clears it
            s.broadcasts.push_back(Broadcast{p.slot, stage, p.who, std::move(p.photo)});
        } else {
            ++s.refused;
            NXLOG_W(kTag, "photo: PlaceSlot seq %u from %s failed (stage %u, ran=%d wrote=%d): %s",
                    p.photo.seq, p.who.c_str(), static_cast<unsigned>(stage), ran ? 1 : 0, wrote ? 1 : 0, why.c_str());
        }
    }
}

}  // namespace

void start(uint64_t base) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.base = base;
    s.queue.clear();
    s.broadcasts.clear();
    s.stage_slots.clear();
    s.live_stage = 0;
    s.was_up = false;
    s.ok_subject = s.ok_slot = s.refused = 0;
    NXLOG_I(kTag, "photo: server replay ready (kind %u, stage-scoped PlaceSlot)", static_cast<unsigned>(proto::Kind::Photo));
}

void stop() {
    State& s = st();
    uint64_t os = 0, ol = 0, rf = 0;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        os = s.ok_subject;
        ol = s.ok_slot;
        rf = s.refused;
        s.queue.clear();
        s.broadcasts.clear();
        s.stage_slots.clear();
        s.live_stage = 0;
        s.was_up = false;
        s.base = 0;
    }
    NXLOG_I(kTag, "photo: server off (%llu subjects replayed, %llu island slots replayed, %llu refused)",
            static_cast<unsigned long long>(os), static_cast<unsigned long long>(ol),
            static_cast<unsigned long long>(rf));
}

void push(unsigned pm_slot, const std::string& who, proto::Photo p) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.base) return;
    NXLOG_I(kTag, "photo: queued %s seq %u stage %u from %s (slot %u, arg %u, %zu B)",
            proto::photo_type_name(p.type), p.seq, static_cast<unsigned>(p.stage), who.c_str(), pm_slot,
            static_cast<unsigned>(p.subject_or_slot), p.image.size());
    s.queue.push_back(Pending{pm_slot, who, std::move(p)});
}

std::vector<Broadcast> take_broadcasts() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::vector<Broadcast> v;
    v.swap(s.broadcasts);
    return v;
}

std::vector<proto::Photo> catchup_for_current_stage(uint8_t* out_stage) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (out_stage) *out_stage = s.live_stage;
    std::vector<proto::Photo> v;
    const auto it = s.stage_slots.find(s.live_stage);
    if (it == s.stage_slots.end()) return v;
    v.reserve(it->second.size());
    for (const auto& [slot, ph] : it->second) v.push_back(ph);
    return v;
}

void game_frame(::Ctx* c, bool stage_up) {
    State& s = st();
    if (!s.base) return;
    if (!stage_up) {
        s.was_up = false;
        return;
    }
    const uint8_t cur = current_stage(s.base);
    if (!s.was_up || cur != s.live_stage) {
        s.was_up = true;
        std::lock_guard<std::mutex> lk(s.mu);
        if (cur != s.live_stage)
            NXLOG_I(kTag, "photo: server stage %u -> %u (%zu island slots placed on stage %u this run)", static_cast<unsigned>(s.live_stage),
                    static_cast<unsigned>(cur), s.stage_slots.count(cur) ? s.stage_slots[cur].size() : size_t{0}, static_cast<unsigned>(cur));
        s.live_stage = cur;
    }
    std::deque<Pending> work;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.queue.empty()) return;
        work.swap(s.queue);
    }
    for (Pending& p : work) replay_one(c, s.base, p);
}

}  // namespace nxrt::games::pkp::world::server::photo
