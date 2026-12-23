// SPDX-License-Identifier: GPL-3.0-or-later
// World server: friendship per player (pkp_world_friends.h).
#include "world/server/pkp_world_friends.h"

#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_player_data.h"

namespace nxrt::games::pkp::world::server::friends {
namespace {

using proto::kTag;
namespace L = layout;
constexpr size_t kRow = proto::kFriendBytes;

uint64_t record(uint64_t root, unsigned chara) { return root + L::kFriendOwn + uint64_t{chara} * L::kFriendSize; }

void read_fields(uint64_t rec, uint8_t* out) {
    size_t o = 0;
    for (const proto::FriendField& f : proto::kFriendFields) {
        std::memcpy(out + o, reinterpret_cast<const void*>(rec + f.at), f.size);
        o += f.size;
    }
}

void write_fields(uint64_t rec, const uint8_t* in) {
    size_t o = 0;
    for (const proto::FriendField& f : proto::kFriendFields) {
        std::memcpy(reinterpret_cast<void*>(rec + f.at), in + o, f.size);
        o += f.size;
    }
}

uint16_t points(const uint8_t* fields) { return static_cast<uint16_t>(fields[0] | (fields[1] << 8)); }   // +0x2c, the first field

uint64_t g_base = 0;
int g_in = -1;   // the slot whose fields are in, -1 outside any scope (game thread)
uint64_t g_gains = 0;
constexpr uint64_t kGainLogMax = 500;

int on_gain(::Ctx* c, uint64_t, void*) {
    if (!g_base || ++g_gains > kGainLogMax) return 0;
    const uint64_t comp = c->x[0];
    const bool real = comp != g_base + L::kNoComponent && guest::ok(comp, L::kFriendGainChara + 4);
    const uint32_t chara = real ? guest::rd<uint32_t>(comp + L::kFriendGainChara) : 0xffffffffu;
    const uint64_t root = guest::deref(g_base + L::kSaveRoot);
    const unsigned before = real && root && chara < L::kFriendCount ? guest::rd<uint16_t>(record(root, chara) + 0x2c) : 0;
    NXLOG_I(kTag, "friends: a gain of %d with creature %d (points %u before) from 0x%llx, flag %u: %s (%llu of %llu logged)",
            static_cast<int16_t>(c->x[1]), real ? static_cast<int>(chara) : -1, before,
            static_cast<unsigned long long>(c->x[30] - g_base), static_cast<unsigned>(c->x[2] & 0xff),
            g_in >= 0 ? (player_data::who(static_cast<unsigned>(g_in)) + "'s fields are in").c_str()
                      : "outside any player's scope: the world's own record takes it",
            static_cast<unsigned long long>(g_gains), static_cast<unsigned long long>(kGainLogMax));
    return 0;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    g_gains = 0;
    hooks.add_entry(base + L::kFriendGain, &on_gain);
}

void swap_in(uint64_t base, unsigned slot, Saved* s) {
    *s = Saved{};
    const uint64_t root = guest::deref(base + L::kSaveRoot);
    if (!root || !guest::ok(record(root, L::kFriendCount - 1), L::kFriendSize) || !player_data::seated(slot)) return;
    s->slot = slot;
    s->world.resize(size_t{L::kFriendCount} * kRow);
    s->player.assign(size_t{L::kFriendCount} * kRow, 0);
    for (const auto& [chara, f] : player_data::friend_rows(slot))
        if (chara < L::kFriendCount) std::memcpy(s->player.data() + size_t{chara} * kRow, f.data(), kRow);
    for (unsigned c = 0; c < L::kFriendCount; ++c) {
        read_fields(record(root, c), s->world.data() + size_t{c} * kRow);
        write_fields(record(root, c), s->player.data() + size_t{c} * kRow);
    }
    s->ok = true;
    g_in = static_cast<int>(slot);
}

void swap_out(uint64_t base, Saved& s) {
    if (!s.ok) return;
    s.ok = false;
    g_in = -1;
    const uint64_t root = guest::deref(base + L::kSaveRoot);
    if (!root) return;
    uint8_t now[kRow];
    for (unsigned c = 0; c < L::kFriendCount; ++c) {
        const uint64_t rec = record(root, c);
        read_fields(rec, now);
        uint8_t* was = s.player.data() + size_t{c} * kRow;
        uint8_t* world = s.world.data() + size_t{c} * kRow;
        if (std::memcmp(now, was, kRow) != 0) {
            player_data::Fields f{};
            std::memcpy(f.data(), now, kRow);
            player_data::set_friend_row(s.slot, static_cast<uint16_t>(c), f);
            const bool tally = points(now) > points(world);
            NXLOG_I(kTag, "friends: %s's friendship with creature %u: points %u -> %u, thanks %u -> %u, present level %u -> %u, gates %02x%02x%02x%02x "
                          "-> %02x%02x%02x%02x; the world's points %u%s",
                    player_data::who(s.slot).c_str(), c, points(was), points(now), was[2] | (was[3] << 8), now[2] | (now[3] << 8), was[4], now[4],
                    was[5], was[7], was[10], was[13], now[5], now[7], now[10], now[13], points(world),
                    tally ? " -> the player's (the island tally takes the highest)" : " stay (another player's or the world's are higher)");
            if (tally) {
                world[0] = now[0];
                world[1] = now[1];
            }
        }
        write_fields(rec, world);
    }
}

}  // namespace nxrt::games::pkp::world::server::friends
