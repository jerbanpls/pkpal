// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Prints tests/v4-vectors.txt from the game's own code (relay_wire.h, relay_auth.cpp), so the relay's tests hold both sides to the same
// bytes. After a change of the format, on Linux, from the repository's root:
//   c++ -std=c++20 -Iruntime/include launcher/relay/tests/v4_vectors.cpp runtime/src/net/relay_auth.cpp -o /tmp/v4-vectors && /tmp/v4-vectors > launcher/relay/tests/v4-vectors.txt
#include <cstdio>
#include <numeric>

#include "../../../runtime/src/net/relay_auth.h"
#include "../../../runtime/src/net/relay_wire.h"

using namespace nxrt::vnet;

namespace {

template <size_t N = 16>
std::array<uint8_t, N> run(uint8_t first) {   // first, first + 1, ...
    std::array<uint8_t, N> a;
    std::iota(a.begin(), a.end(), first);
    return a;
}

void line(const char* name, auth::Bytes b) {
    std::printf("%s ", name);
    for (const uint8_t x : b) std::printf("%02x", x);
    std::printf("\n");
}

}  // namespace

int main() {
    const auth::RoomKeys keys = auth::room_keys(run(0x00));
    line("room_id", keys.room_id);
    line("join_key", keys.join_key);
    line("proof", auth::join_proof(keys.join_key, run(0x40), 7, 300));

    const std::vector<uint8_t> payload{'h', 'e', 'l', 'l', 'o'};
    const auth::Route route{room_vip(300, 2), 1000, room_vip(300, 1), 2000};
    line("tag", auth::Tagger(keys, run(0x50)).tag((uint64_t{3} << 32) | 9, route, payload));
    line("mods", mods_fingerprint("Interact everywhere"));

    Room r;
    r.room_id = 300;
    r.local_comm_id = 0x0123456789ABCDEF;
    r.scene_id = 5;
    r.comm_version = 0x1002;
    r.node_count_max = 4;
    r.security_mode = 1;
    r.has_code = true;
    r.game = {run(0x60), run<8>(0x70)};
    r.adv = {1, 2, 3};
    for (const uint8_t n : {1, 3}) r.nodes.push_back({static_cast<uint8_t>(n - 1), room_vip(300, n), room_mac(300, n), n == 1 ? "Host" : "Guest"});
    wire::Out info(wire::kRoomState);
    wire::write_room(info, r);
    line("room_state", info.finish());
}
