// SPDX-License-Identifier: GPL-3.0-or-later
// World server bot client: the save bytes the field deltas brought (pkp_world_bot_view.h).
#include "world/bot/pkp_world_bot_view.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <vector>

#include "core/pkp_layout.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::world::bot {
namespace {

constexpr const char* kTag = "bot";
namespace L = layout;
constexpr uint32_t kCommonStore = 0x1402e40u, kCommonStoreEnd = 0x1408c90u,
                   kStageStore = 0x1417e78u, kStageStoreEnd = 0x1492d08u;

// One thing the bot can name in the save: a general entry (chara), a unique record (id) or a quest word (id).
struct Key {
    char what;   // 'g' general, 'u' unique, 'q' quest
    uint32_t id;
    bool operator<(const Key& o) const { return what != o.what ? what < o.what : id < o.id; }
};

void keys_of(uint32_t at, std::set<Key>* out) {
    const uint32_t g0 = static_cast<uint32_t>(L::kGeneralRequests), g1 = g0 + L::kGeneralRequestCount * static_cast<uint32_t>(L::kGeneralRequestSize);
    const uint32_t u0 = static_cast<uint32_t>(L::kSaveUniqueRequests) + 4, u1 = u0 + L::kUniqueRequestCount * 4;
    if (at >= g0 && at < g1) out->insert({'g', (at - g0) / static_cast<uint32_t>(L::kGeneralRequestSize)});
    else if (at >= u0 && at < u1) out->insert({'u', (at - u0) / 4 + 1});
    else if (at >= L::kQuestWords && at < L::kQuestWords + L::kQuestBaseCount * 2) out->insert({'q', (at - static_cast<uint32_t>(L::kQuestWords)) / 2 + 1});
    else if (at >= L::kQuestDlcWords && at < L::quest_word(L::kQuestDlcLast) + 2) out->insert({'q', (at - static_cast<uint32_t>(L::kQuestDlcWords)) / 2 + L::kQuestBaseCount + 1});
    else if (at >= L::kQuestNewWords && at < L::kQuestWordsEnd) out->insert({'q', (at - static_cast<uint32_t>(L::kQuestNewWords)) / 2 + L::kQuestDlcLast + 1});
}

}  // namespace

unsigned View::byte(uint32_t at) const {
    auto it = bytes_.find(at);
    return it == bytes_.end() ? 0u : it->second;
}

void View::log_store_run(const proto::FieldDelta& d, const proto::FieldRun& r) {
    const uint32_t base = r.at >= kStageStore ? kStageStore : kCommonStore;
    std::string slots;
    for (uint32_t s = (r.at - base) / 16; s * 16 + base < r.at + r.bytes.size(); ++s) {
        const uint32_t o = base + s * 16;
        const unsigned item = byte(o + 8) | (byte(o + 9) << 8) | (byte(o + 10) << 16) | (byte(o + 11) << 24), cnt = byte(o + 12);
        char b[64];
        std::snprintf(b, sizeof b, " [%s slot %u: 0x%x x%u]", base == kCommonStore ? "common" : "stage", s, item, cnt);
        slots += b;
    }
    NXLOG_I(kTag, "%s: field %s %u: run save root + 0x%x, %zu bytes%s", name_.c_str(), (d.flags & proto::kFieldCatchUp) ? "catch-up" : "delta", d.seq,
            r.at, r.bytes.size(), slots.c_str());
}

void View::field_delta(const proto::FieldDelta& d) {
    const bool catch_up = d.flags & proto::kFieldCatchUp;
    // The named things these runs touch, read before and after the runs go in.
    std::set<Key> keys;
    for (const proto::FieldRun& r : d.runs)
        for (size_t i = 0; i < r.bytes.size(); ++i) keys_of(r.at + static_cast<uint32_t>(i), &keys);
    auto read = [&](const Key& k) -> std::string {
        char b[160];
        if (k.what == 'g') {
            const uint32_t e = static_cast<uint32_t>(L::kGeneralRequests + k.id * L::kGeneralRequestSize);
            if (!have(e + L::kGeneralState) && !have(e + L::kGeneralActive)) return "unknown";
            std::snprintf(b, sizeof b, "state %u active %u type 0x%x request %u progress %u/%u reward 0x%x x%u", byte(e + L::kGeneralState),
                          byte(e + L::kGeneralActive), byte(e + L::kGeneralType), byte(e + L::kGeneralId) | (byte(e + L::kGeneralId + 1) << 8),
                          byte(e + L::kGeneralProgress), byte(e + L::kGeneralTarget), byte(e + L::kGeneralReward) | (byte(e + L::kGeneralReward + 1) << 8),
                          byte(e + L::kGeneralRewardCount));
        } else if (k.what == 'u') {
            const uint32_t e = static_cast<uint32_t>(L::kSaveUniqueRequests) + k.id * 4;
            if (!have(e)) return "unknown";
            std::snprintf(b, sizeof b, "state %u progress %u", byte(e), byte(e + 2));
        } else {
            const uint32_t e = static_cast<uint32_t>(L::quest_word(k.id));
            if (!have(e)) return "unknown";
            std::snprintf(b, sizeof b, "state %u flag %u", byte(e), byte(e + 1) & 1);
        }
        return b;
    };
    std::vector<std::pair<Key, std::string>> before;
    for (const Key& k : keys) before.push_back({k, read(k)});
    size_t bytes = 0;
    for (const proto::FieldRun& r : d.runs) {
        bytes += r.bytes.size();
        for (size_t i = 0; i < r.bytes.size(); ++i) bytes_[r.at + static_cast<uint32_t>(i)] = r.bytes[i];
        const bool store = (r.at >= kCommonStore && r.at < kCommonStoreEnd) || (r.at >= kStageStore && r.at < kStageStoreEnd);
        if (store) log_store_run(d, r);
        else if (d.runs.size() <= 24)
            NXLOG_I(kTag, "%s: field %s %u: run save root + 0x%x, %zu bytes", name_.c_str(), catch_up ? "catch-up" : "delta", d.seq, r.at, r.bytes.size());
    }
    size_t logged = 0, left = 0;
    for (const auto& [k, was] : before) {
        const std::string now = read(k);
        if (now == was) continue;
        if (catch_up && logged >= kCatchUpLines) {
            ++left;
            continue;
        }
        ++logged;
        NXLOG_I(kTag, "%s: view (%s %u): %s %u: %s -> %s", name_.c_str(), catch_up ? "catch-up" : "delta", d.seq,
                k.what == 'g' ? "general request of chara" : k.what == 'u' ? "unique request" : "quest", k.id, was.c_str(), now.c_str());
    }
    if (left) NXLOG_I(kTag, "%s: view (catch-up %u): %zu more request / quest changes not logged", name_.c_str(), d.seq, left);
    NXLOG_I(kTag, "%s: field %s %u: %zu runs, %zu bytes", name_.c_str(), catch_up ? "catch-up" : "delta", d.seq, d.runs.size(), bytes);
}

void View::player_data(const proto::PlayerData& p) {
    std::string ids, rows, changed;
    for (uint16_t id : p.claimed) ids += (ids.empty() ? "" : ",") + std::to_string(id);
    std::map<uint16_t, std::array<uint8_t, proto::kFriendBytes>> now;
    for (const proto::FriendRow& f : p.friends) {
        std::array<uint8_t, proto::kFriendBytes> b{};
        std::copy(std::begin(f.bytes), std::end(f.bytes), b.begin());
        now[f.chara] = b;
        char t[48];
        std::snprintf(t, sizeof t, "%s%u: points %u", rows.empty() ? "" : ", ", f.chara, f.bytes[0] | (f.bytes[1] << 8));
        rows += t;
        auto it = friends_.find(f.chara);
        const unsigned was = it == friends_.end() ? 0u : (it->second[0] | (it->second[1] << 8));
        if (it == friends_.end() || it->second != b) {
            std::snprintf(t, sizeof t, "%s%u: %u -> %u", changed.empty() ? "" : ", ", f.chara, was, f.bytes[0] | (f.bytes[1] << 8));
            changed += t;
        }
    }
    friends_ = std::move(now);
    NXLOG_I(kTag, "%s: player data: claims [%s], %zu friendship rows [%s]; changed rows [%s]", name_.c_str(), ids.c_str(), p.friends.size(), rows.c_str(),
            changed.c_str());
}

void View::peek(uint32_t at, size_t n) const {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n && i < 256; ++i) {
        auto it = bytes_.find(at + static_cast<uint32_t>(i));
        if (it == bytes_.end()) s += "..";
        else {
            std::snprintf(b, sizeof b, "%02x", it->second);
            s += b;
        }
    }
    NXLOG_I(kTag, "%s: peek save root + 0x%x (%zu bytes, from the field deltas): %s", name_.c_str(), at, n, s.c_str());
}

}  // namespace nxrt::games::pkp::world::bot
