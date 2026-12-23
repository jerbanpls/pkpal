// SPDX-License-Identifier: GPL-3.0-or-later
// World server: proper single-player save import (pkp_world_import.h).
#include "world/server/pkp_world_import.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_files.h"
#include "nxrt/log.h"
#include "nxrt/text.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_player_data.h"
#include "world/server/pkp_world_records.h"
#include "world/server/pkp_world_snapshot.h"
#include "world/shared/pkp_world_bag.h"

namespace nxrt::games::pkp::world::server::world_import {
namespace {

using proto::kTag;
namespace L = layout;

constexpr uint64_t kPlayerNameOffset = 0x1400f38;  // R9-SLOTS.md 3.2: m_PlayerName (SYDAT, up to 0x21 bytes)
constexpr size_t kPlayerNameMax = 32;
constexpr uint64_t kFriendParentOffset = 0x08;      // R9-SLOTS.md 5.3: live friend record parent UUID (16 bytes)

std::mutex g_mu;
uint64_t g_base = 0;
std::string g_configured_uuid;
bool g_auto_checked = false;
bool g_pending = false;
std::string g_override_uuid;
std::string g_reason;
std::vector<std::string> g_notes;

std::string hex16(const uint8_t raw[16]) {
    char buf[33];
    for (int i = 0; i < 16; ++i) std::snprintf(buf + i * 2, 3, "%02x", raw[i]);
    buf[32] = '\0';
    return buf;
}

bool all_zero(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (p[i]) return false;
    return true;
}

void push_note(std::string line) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_notes.push_back(std::move(line));
}

std::string read_player_name(uint64_t root) {
    if (!guest::ok(root + kPlayerNameOffset, kPlayerNameMax)) return "Importer";
    char buf[kPlayerNameMax + 1] = {};
    std::memcpy(buf, reinterpret_cast<const void*>(root + kPlayerNameOffset), kPlayerNameMax);
    buf[kPlayerNameMax] = '\0';
    const std::string name = text::trim(std::string(buf));
    return name.empty() ? std::string("Importer") : name;
}

void run_import(uint64_t base, const std::string& uuid_in, const std::string& reason, double now_s) {
    const uint64_t root = guest::deref(base + L::kSaveRoot);
    if (!root || !guest::ok(root + L::kOwnUserId, 16)) {
        NXLOG_W(kTag, "import (%s): save root not ready; skipped", reason.c_str());
        push_note("import failed: save root not ready");
        return;
    }

    uint8_t save_uid_raw[16] = {};
    std::memcpy(save_uid_raw, reinterpret_cast<const void*>(root + L::kOwnUserId), 16);
    std::string uuid = text::lower(text::trim(uuid_in));
    uint8_t target_uid_raw[16] = {};
    if (uuid.empty()) {
        if (!all_zero(save_uid_raw, 16)) {
            uuid = hex16(save_uid_raw);
            std::memcpy(target_uid_raw, save_uid_raw, 16);
        }
    } else if (!proto::parse_uuid(uuid, target_uid_raw)) {
        NXLOG_W(kTag, "import (%s): invalid UUID '%s' (must be 32 hex digits)", reason.c_str(), uuid.c_str());
        push_note("import failed: UUID must be 32 hex digits");
        return;
    }
    if (!proto::valid_uuid(uuid)) {
        NXLOG_W(kTag, "import (%s): no valid importer UUID in config or save (R+0x13d3a89 is zero); pass world_import_uuid or 'import <uuid>'",
                reason.c_str());
        push_note("import skipped: no valid UUID found in save (pass 'import <32-hex-uuid>')");
        return;
    }

    const std::string name = read_player_name(root);
    records::touch(uuid, name);

    // 1. Cut look (m_CharacterCreate[0])
    if (guest::ok(root + L::kLookRecords + L::kLookPayload, L::kLookBytes)) {
        std::vector<uint8_t> look(L::kLookBytes);
        std::memcpy(look.data(), reinterpret_cast<const void*>(root + L::kLookRecords + L::kLookPayload), L::kLookBytes);
        if (!all_zero(look.data(), look.size())) records::set_look(uuid, look, "world import");
    }

    // 2. Cut bag + money out of the world singleton into the importer's record, then clear the world singleton
    int items_moved = 0;
    uint32_t money_moved = 0;
    bag::Contents b;
    if (bag::read(base, &b)) {
        items_moved = bag::used(b.slots);
        money_moved = b.money;
        records::set_bag(uuid, b, "world import");
        bag::Contents empty;
        empty.money = 0;
        empty.slots.assign(proto::kBagSlots, proto::BagSlot{});
        bag::write(base, empty);
    }

    // 3. Copy friendship per-player fields for every creature with non-zero fields or matching parent UUID
    int friends_moved = 0;
    if (guest::ok(root + L::kFriendOwn + uint64_t{L::kFriendCount - 1} * L::kFriendSize, L::kFriendSize)) {
        for (unsigned c = 0; c < L::kFriendCount; ++c) {
            const uint64_t rec = root + L::kFriendOwn + uint64_t{c} * L::kFriendSize;
            player_data::Fields f{};
            size_t o = 0;
            for (const proto::FriendField& ff : proto::kFriendFields) {
                std::memcpy(f.data() + o, reinterpret_cast<const void*>(rec + ff.at), ff.size);
                o += ff.size;
            }
            const bool parent_match = std::memcmp(reinterpret_cast<const void*>(rec + kFriendParentOffset), target_uid_raw, 16) == 0 ||
                                      (!all_zero(save_uid_raw, 16) &&
                                       std::memcmp(reinterpret_cast<const void*>(rec + kFriendParentOffset), save_uid_raw, 16) == 0);
            if (!all_zero(f.data(), f.size()) || parent_match) {
                player_data::seed_friend_row(uuid, static_cast<uint16_t>(c), f);
                ++friends_moved;
            }
        }
    }

    records::flush(now_s, true, "world import");
    player_data::flush(now_s, true, "world import");
    snapshot::ask("world import");

    NXLOG_I(kTag, "import (%s): moved %s (%s): %d bag stacks, %u coins, %d friendship rows into player record; cleared world singleton bag/money",
            reason.c_str(), name.c_str(), uuid.c_str(), items_moved, money_moved, friends_moved);
    char note[256];
    std::snprintf(note, sizeof note, "import: moved %s (%s): %d bag stacks, %u coins, %d friendships",
                  name.c_str(), uuid.substr(0, 8).c_str(), items_moved, money_moved, friends_moved);
    push_note(note);
}

}  // namespace

void start(uint64_t base, const std::string& configured_uuid) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_base = base;
    g_configured_uuid = text::lower(text::trim(configured_uuid));
    g_auto_checked = false;
    g_pending = false;
    g_override_uuid.clear();
    g_reason.clear();
    g_notes.clear();
}

void stop() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_base = 0;
    g_pending = false;
}

std::string request(const std::string& uuid_override) {
    const std::string clean = text::lower(text::trim(uuid_override));
    if (!clean.empty() && !proto::valid_uuid(clean))
        return "import: UUID must be 32 hex digits (or omit it to use the save's own UUID)";
    std::lock_guard<std::mutex> lk(g_mu);
    g_pending = true;
    g_override_uuid = clean;
    g_reason = "console";
    return "importing save into player record on the next game frame (the result follows)";
}

void game_frame(bool world_up, double now_s) {
    if (!world_up) return;
    uint64_t base = 0;
    std::string uuid, reason;
    bool run = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_base) return;
        base = g_base;
        if (!g_auto_checked) {
            g_auto_checked = true;
            std::error_code ec;
            const bool has_players = std::filesystem::exists(save_files::from_u8(records::path()), ec);
            if (!has_players && !g_pending) {
                g_pending = true;
                g_override_uuid.clear();
                g_reason = "first boot";
                NXLOG_I(kTag, "import: world-server/players.txt not found (first boot or removed): running automatic save import");
            }
        }
        if (g_pending) {
            g_pending = false;
            run = true;
            uuid = !g_override_uuid.empty() ? g_override_uuid : g_configured_uuid;
            reason = g_reason;
            g_override_uuid.clear();
        }
    }
    if (run) run_import(base, uuid, reason, now_s);
}

std::vector<std::string> take_notes() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<std::string> out;
    out.swap(g_notes);
    return out;
}

}  // namespace nxrt::games::pkp::world::server::world_import
