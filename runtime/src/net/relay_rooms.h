// SPDX-License-Identifier: GPL-3.0-or-later
// The rules of the embedded relay (RELAY_PROTOCOL.md): its clients and rooms, what each message does, the limits, and the way of a game datagram.
// relay_server.cpp owns the sockets and threads and calls in here. Internal to net/.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "relay_server.h"
#include "relay_wire.h"

namespace nxrt::vnet::relay_detail {

using Clock = std::chrono::steady_clock;

constexpr size_t kMaxClients = 32;
constexpr Key16 kNoKey{};

std::vector<uint8_t> error_frame(uint16_t code, const char* msg);
std::string addr_str(uint32_t ip, uint16_t port);

struct Client {
    uint32_t id = 0;
    SOCKET sock = INVALID_SOCKET;
    uint32_t ip = 0;            // the TCP peer, host order
    // under Rooms::mu
    Key16 challenge{};          // WELCOME's: what a JOIN proof is made for
    Key16 code{};               // HELLO's room id: the rooms with this code are listed to it (zeros: none)
    std::string nickname;       // CREATE's or JOIN's: only a player who enters a room gives one
    uint32_t room = 0;          // 0: in none
    uint8_t n = 0;              // host octet N of 169.254.R.N (1 = the host)
    uint32_t code_fails = 0;
    uint64_t token = 0;         // UDP token while in a room (0: none)
    bool udp_known = false;     // udp_addr proved the token (a HELLO came from it)
    bool udp_on = false;        // UDP_MODE 1: datagrams to udp_addr
    sockaddr_in udp_addr{};
    Clock::time_point udp_window{};
    uint32_t udp_count = 0;
    // the writer's queue (qmu; taken under Rooms::mu, never the other way round)
    std::mutex qmu;
    std::condition_variable qcv;
    std::deque<std::vector<uint8_t>> q;
    bool qclosed = false;
};

struct RoomS {
    uint32_t id = 0;
    uint64_t lcid = 0;
    uint16_t scene = 0;
    int16_t ver = 0;
    uint8_t max = 0, sec = 0;
    Key16 pass{};
    GameId game;
    Key16 code{};                // the host's room id; zeros: an open room (listed to everyone)
    Key16 join_key{};            // checks the visitors' proofs
    Key16 salt{};                // JOINED's; zeros in an open room
    uint32_t seats = 0;          // seats given so far: each entry gets the next
    std::vector<uint8_t> adv;
    std::map<uint8_t, uint32_t> members;   // host octet N -> client id; N = 1 is the host
    std::set<uint32_t> rejected;           // client ids the host rejected
    bool keyed() const { return code != kNoKey; }
};

struct Flow {
    bool close = false;
    std::string why;
};

struct Rooms {
    RelayServerOptions opt;
    SOCKET usock = INVALID_SOCKET;
    uint16_t port = 0;

    std::mutex mu;   // everything up to the functions
    uint32_t last_room = 0;
    std::map<uint32_t, std::shared_ptr<Client>> clients;
    std::map<uint32_t, RoomS> rooms;
    std::map<uint64_t, uint32_t> tokens;                                    // UDP token -> client id
    std::map<uint32_t, std::pair<uint32_t, Clock::time_point>> ip_fails;   // wrong room codes per address: count, window start

    // The reader thread of c: one message (HELLO until *done, then the others).
    Flow hello(Client& c, uint8_t type, const uint8_t* p, size_t n, bool* done);
    Flow handle(Client& c, uint8_t type, const uint8_t* p, size_t n);
    // The UDP thread: one packet.
    void udp_packet(const uint8_t* b, size_t n, const sockaddr_in& from);

    // Caller holds mu.
    static void queue(Client& c, std::vector<uint8_t> f);
    std::string leave_room(Client& c, bool notify);
    void udp_revoke(Client& c);

private:
    // Caller holds mu, except for bad() and discovery().
    Client* client(uint32_t id);
    bool ip_blocked(uint32_t ip);
    void count_ip_fail(uint32_t ip);
    Flow wrong_code(Client& c);
    static Flow too_many_codes(Client& c);
    void udp_grant(Client& c);
    void send_datagram(Client& c, uint32_t src_ip, uint16_t src_port, uint32_t dst_ip, uint16_t dst_port, const uint8_t* d, size_t n);
    void route(uint32_t room, uint8_t n, uint16_t src_port, uint32_t dst_ip, uint16_t dst_port, const uint8_t* d, size_t len);
    Room info(const RoomS& r);
    void seat(Client& c, RoomS& r, uint8_t n, const std::string& nick);
    uint32_t free_room_id();
    void push_room_state(uint32_t room);
    Flow bad(Client& c, uint8_t type);
    void list_rooms(Client& c, uint64_t lcid, uint16_t scene, const GameId& game);
    void discovery(const uint8_t* request, const sockaddr_in& from);
};

}  // namespace nxrt::vnet::relay_detail
