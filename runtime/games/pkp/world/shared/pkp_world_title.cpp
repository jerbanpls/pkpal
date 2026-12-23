// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: past the title with no press (pkp_world_title.h). The title object is found as the getter finds it: the UI list of
// *(main + kUiOwner), entry kTitleClass, two pointers in. It waits for a press while its input is on, its state is 1 and its result is
// still -1; there the hook writes 1 (continue), as a press of A and the title's own animation would, and the getter, which runs on,
// returns it.
#include "world/shared/pkp_world_title.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_hook_set.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::title {
namespace {

using proto::kTag;
namespace L = layout;
constexpr uint32_t kWaiting = 1, kNoResult = 0xffffffffu, kContinue = 1;

uint64_t g_base = 0;
const char* g_who = "";
std::atomic<bool> g_cleared{false}, g_passed{false}, g_name_logged{false}, g_held{false}, g_identity_applied{false};
std::mutex g_id_mu;
bool g_has_identity = false;
std::string g_uuid;
std::string g_name;

uint64_t title_object() {
    const uint64_t owner = guest::rd<uint64_t>(g_base + L::kUiOwner);
    if (!guest::ok(owner, L::kUiCount + 8)) return 0;
    const uint64_t list = guest::rd<uint64_t>(owner + L::kUiList);
    const uint64_t count = guest::rd<uint64_t>(owner + L::kUiCount);
    const uint64_t index = count > L::kTitleClass ? L::kTitleClass : 0;
    if (!guest::ok(list + index * 8, 8)) return 0;
    const uint64_t entry = guest::rd<uint64_t>(list + index * 8);
    if (!guest::ok(entry, 8)) return 0;
    const uint64_t holder = guest::rd<uint64_t>(entry);
    if (!guest::ok(holder, 16) || !guest::rd<uint64_t>(holder + 8)) return 0;
    const uint64_t inner = guest::rd<uint64_t>(holder);
    if (!guest::ok(inner, 8)) return 0;
    const uint64_t obj = guest::rd<uint64_t>(inner);
    return guest::ok(obj, L::kTitleInput + 1) ? obj : 0;
}

void clear_unclean_exit() {
    const uint64_t save = guest::rd<uint64_t>(g_base + L::kSaveRoot);
    if (!guest::ok(save, L::kSaveFlags + 1)) return;
    const uint8_t flags = guest::rd<uint8_t>(save + L::kSaveFlags);
    if (!(flags & L::kSaveUncleanExit)) return;
    guest::wr<uint8_t>(save + L::kSaveFlags, flags & ~L::kSaveUncleanExit);
    if (!g_cleared.exchange(true)) NXLOG_I(kTag, "%s: the world save's \"did not disconnect correctly\" mark cleared in memory", g_who);
}

// Applies the joining player's authoritative handshake name and UUID into the pre-stage save root identity slots
// (outside all 18 kWorldDomains) so UI/name readers (0x5454ac, 0x3af3ec, 0x2cfc88) read this player instead of G00 slot 0.
void apply_handshake_identity() {
    if (g_identity_applied.load(std::memory_order_relaxed)) return;
    std::string uuid, name;
    {
        std::lock_guard<std::mutex> lk(g_id_mu);
        if (!g_has_identity || g_name.empty()) return;
        uuid = g_uuid;
        name = g_name;
    }
    const uint64_t save = guest::deref(g_base + L::kSaveRoot);
    if (!save || !guest::ok(save + L::kOwnPlayerName, L::kOwnIdentityBytes)) return;

    char own_name[L::kOwnPlayerNameSize] = {};
    const size_t n_own = std::min(name.size(), L::kOwnPlayerNameSize - 1);
    std::memcpy(own_name, name.data(), n_own);
    std::memcpy(reinterpret_cast<void*>(save + L::kOwnPlayerName), own_name, sizeof own_name);

    uint8_t uid[L::kUserIdSize] = {};
    if (proto::parse_uuid(uuid, uid))
        std::memcpy(reinterpret_cast<void*>(save + L::kOwnUserId), uid, sizeof uid);

    // Populate the active language slot of the 9-language name table (R + 0x74187c / R + 0x741799).
    uint32_t lang = 0;
    const uint64_t lang_ptr = guest::deref(g_base + L::kLanguage);
    if (lang_ptr && guest::ok(lang_ptr, 4)) {
        const uint32_t v = guest::rd<uint32_t>(lang_ptr);
        if (v < L::kPlayerNameLangs) lang = v;
    }
    const uint64_t raw_off = L::kPlayerNameRaw + uint64_t{lang} * L::kPlayerNameRawStride;
    const uint64_t tbl_off = L::kPlayerNameTable + uint64_t{lang} * L::kPlayerNameTableStride;
    if (guest::ok(save + raw_off, L::kPlayerNameRawStride) && guest::ok(save + tbl_off, L::kPlayerNameTableStride)) {
        char slot_name[L::kPlayerNameRawStride] = {};
        const size_t n_slot = std::min(name.size(), static_cast<size_t>(L::kPlayerNameRawStride - 1));
        std::memcpy(slot_name, name.data(), n_slot);
        std::memcpy(reinterpret_cast<void*>(save + raw_off), slot_name, sizeof slot_name);
        std::memset(reinterpret_cast<void*>(save + tbl_off), 0, L::kPlayerNameTableStride);
        std::memcpy(reinterpret_cast<void*>(save + tbl_off), slot_name, sizeof slot_name);
        guest::wr<uint32_t>(save + tbl_off + L::kPlayerNameLangOff, lang);
    }
    if (!g_identity_applied.exchange(true))
        NXLOG_I(kTag, "%s: join handshake identity '%s' (lang %u) applied before title continue", g_who, name.c_str(), lang);
}

// Wholesale replacement of kTitleNameMissing (0xf71250): when the client has a confirmed handshake identity,
// return 0 without inspecting G00 slot 0's 9-language table (which can differ by language or lack local S00).
int on_title_name_missing(::Ctx* c, uint64_t, void*) {
    if (!g_base) return 0;
    bool have = false;
    {
        std::lock_guard<std::mutex> lk(g_id_mu);
        have = g_has_identity && !g_name.empty();
    }
    if (!have) return 0;
    c->x[0] = 0;
    return 1;
}

// Entry of the title's result getter, game thread.
int on_title_result(::Ctx* c, uint64_t, void*) {
    if (g_held.load(std::memory_order_relaxed) || !g_base) return 0;
    clear_unclean_exit();
    apply_handshake_identity();
    const uint64_t obj = title_object();
    if (!obj || !guest::rd<uint8_t>(obj + L::kTitleInput) || guest::rd<uint32_t>(obj + L::kTitleState) != kWaiting ||
        guest::rd<uint32_t>(obj + L::kTitleResult) != kNoResult)
        return 0;
    if (guest::call(c, g_base + L::kTitleNameMissing, 0) & 1) {
        if (!g_name_logged.exchange(true))
            NXLOG_W(kTag, "%s: the world save's player has no name yet: the title waits for a press (the name entry comes first)", g_who);
        return 0;
    }
    guest::wr<uint32_t>(obj + L::kTitleResult, kContinue);
    if (!g_passed.exchange(true)) NXLOG_I(kTag, "%s: past the title with no press (the world save continues)", g_who);
    return 0;
}

}  // namespace

void install(HookSet& hooks, uint64_t base, const char* who) {
    g_base = base;
    g_who = who;
    hooks.add_entry(base + L::kTitleNameMissing, &on_title_name_missing);
    hooks.add_entry(base + L::kTitleResultGetter, &on_title_result);
}

void set_identity(const std::string& uuid_hex, const std::string& name) {
    std::lock_guard<std::mutex> lk(g_id_mu);
    g_uuid = uuid_hex;
    g_name = name;
    g_has_identity = !name.empty();
    g_identity_applied.store(false, std::memory_order_relaxed);
}

void hold() {
    if (!g_held.exchange(true)) NXLOG_I(kTag, "%s: the title waits for the player's own press from now on", g_who);
}

void reset() {
    g_base = 0;
    g_cleared = g_passed = g_name_logged = g_held = g_identity_applied = false;
    std::lock_guard<std::mutex> lk(g_id_mu);
    g_has_identity = false;
    g_uuid.clear();
    g_name.clear();
}

}  // namespace nxrt::games::pkp::world::title
