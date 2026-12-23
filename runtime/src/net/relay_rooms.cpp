// SPDX-License-Identifier: GPL-3.0-or-later
#include "relay_rooms.h"

#include <cstdio>
#include <cstring>
#include <iterator>
#include <optional>
#include <utility>

#include "nxrt/log.h"
#include "relay_auth.h"
#include "secure_random.h"

namespace nxrt::vnet::relay_detail {

using namespace wire;
using auth::equal;

namespace {

constexpr size_t kMaxRooms = 64, kSendQueue = 256;
constexpr uint32_t kUdpPacketsPerSec = 2000, kCodeFailsPerConn = 5, kCodeFailsPerIp = 30;
constexpr auto kCodeFailWindow = std::chrono::minutes(10);
constexpr uint32_t kMaxRoomId = 0xFFFF;

std::string clean(const std::string& s) {   // a nickname as the others see it: no control characters
    std::string r;
    for (char ch : s)
        if (static_cast<uint8_t>(ch) >= 0x20 && ch != 0x7F) r.push_back(ch);
    return r;
}

bool same_addr(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }

}  // namespace

std::vector<uint8_t> error_frame(uint16_t code, const char* msg) {
    Out o(kError);
    o.u16(code).str(msg);
    return o.finish();
}

std::string addr_str(uint32_t ip, uint16_t port) {
    char b[32];
    std::snprintf(b, sizeof b, "%u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF, port);
    return b;
}

// ---- sends (caller holds mu) -------------------------------------------------------------------------------------------------------
void Rooms::queue(Client& c, std::vector<uint8_t> f) {
    std::lock_guard<std::mutex> q(c.qmu);
    if (c.qclosed) return;
    if (c.q.size() >= kSendQueue) {   // too slow: dropped (its reader sees the close and cleans up); nobody else waits on it
        ::shutdown(c.sock, SD_BOTH);
        return;
    }
    c.q.push_back(std::move(f));
    c.qcv.notify_one();
}

Client* Rooms::client(uint32_t id) {
    const auto it = clients.find(id);
    return it == clients.end() ? nullptr : it->second.get();
}

// ---- room codes (caller holds mu) --------------------------------------------------------------------------------------------------
bool Rooms::ip_blocked(uint32_t ip) {
    const auto it = ip_fails.find(ip);
    if (it == ip_fails.end()) return false;
    if (Clock::now() - it->second.second >= kCodeFailWindow) {
        ip_fails.erase(it);
        return false;
    }
    return it->second.first >= kCodeFailsPerIp;
}

void Rooms::count_ip_fail(uint32_t ip) {
    const auto now = Clock::now();
    for (auto it = ip_fails.begin(); it != ip_fails.end();) it = now - it->second.second >= kCodeFailWindow ? ip_fails.erase(it) : std::next(it);
    auto it = ip_fails.find(ip);
    if (it == ip_fails.end()) it = ip_fails.emplace(ip, std::make_pair(0u, now)).first;
    ++it->second.first;
}

// A JOIN whose proof is not the room's: the answer, and the end of the connection when there were too many.
Flow Rooms::wrong_code(Client& c) {
    ++c.code_fails;
    count_ip_fail(c.ip);
    if (c.code_fails >= kCodeFailsPerConn || ip_blocked(c.ip)) return too_many_codes(c);
    queue(c, error_frame(kLobbyRoomCode, "Wrong room code."));
    return {};
}

Flow Rooms::too_many_codes(Client& c) {
    queue(c, error_frame(kLobbyRate, "Too many wrong room codes. Try again in a few minutes."));
    return {true, "too many wrong room codes"};
}

// ---- UDP path (caller holds mu) ------------------------------------------------------------------------------------------------------
// A client entered a room: a fresh random token, sent as UDP_OFFER right behind JOINED. No UDP socket or no random bytes: none, the
// client stays on TCP.
void Rooms::udp_grant(Client& c) {
    if (usock == INVALID_SOCKET) return;
    uint64_t t = 0;
    if (!secure_random(&t, sizeof t) || t == 0 || tokens.count(t)) return;
    udp_revoke(c);
    tokens[t] = c.id;
    c.token = t;
    Out o(kUdpOffer);
    o.u64(t).u16(port);
    queue(c, o.finish());
}

void Rooms::udp_revoke(Client& c) {
    const uint64_t t = std::exchange(c.token, 0);
    c.udp_known = c.udp_on = false;
    if (t) tokens.erase(t);
}

// One game datagram to c: over UDP when it proved an endpoint and asked for it and the packet needs no fragments, else a TCP frame. A
// failed UDP send is a lost datagram.
void Rooms::send_datagram(Client& c, uint32_t src_ip, uint16_t src_port, uint32_t dst_ip, uint16_t dst_port, const uint8_t* d, size_t n) {
    if (c.udp_on && c.udp_known && usock != INVALID_SOCKET && kUSDataHdr + n <= kUMaxPacket) {
        std::vector<uint8_t> b;
        b.reserve(kUSDataHdr + n);
        b.push_back(kUSData);
        put_le(b, c.token, 8);
        put_le(b, src_ip, 4);
        put_le(b, src_port, 2);
        put_le(b, dst_ip, 4);
        put_le(b, dst_port, 2);
        b.insert(b.end(), d, d + n);
        ::sendto(usock, reinterpret_cast<const char*>(b.data()), static_cast<int>(b.size()), 0, reinterpret_cast<const sockaddr*>(&c.udp_addr),
                 sizeof c.udp_addr);
        return;
    }
    Out o(kSDatagram);
    o.u32(src_ip).u16(src_port).u32(dst_ip).u16(dst_port).u16(static_cast<uint16_t>(n)).raw(d, n);
    queue(c, o.finish());
}

// A datagram from member n of room (either transport): src_ip is the sender's vip; .255 to every other member, a member's vip to
// that member; anything else dropped.
void Rooms::route(uint32_t room, uint8_t n, uint16_t src_port, uint32_t dst_ip, uint16_t dst_port, const uint8_t* d, size_t len) {
    const auto it = rooms.find(room);
    if (it == rooms.end()) return;
    const uint32_t src_ip = room_vip(room, n);
    if (dst_ip == room_vip(room, 255)) {
        for (const auto& [m, id] : it->second.members)
            if (m != n)
                if (Client* o = client(id)) send_datagram(*o, src_ip, src_port, dst_ip, dst_port, d, len);
    } else if ((dst_ip & ~0xFFu) == room_vip(room, 0) && static_cast<uint8_t>(dst_ip & 0xFF) != n) {
        const auto m = it->second.members.find(static_cast<uint8_t>(dst_ip & 0xFF));
        if (m != it->second.members.end())
            if (Client* o = client(m->second)) send_datagram(*o, src_ip, src_port, dst_ip, dst_port, d, len);
    }
}

// ---- rooms (caller holds mu) ---------------------------------------------------------------------------------------------------------
Room Rooms::info(const RoomS& r) {
    Room i;
    i.room_id = r.id;
    i.local_comm_id = r.lcid;
    i.scene_id = r.scene;
    i.comm_version = r.ver;
    i.node_count_max = r.max;
    i.security_mode = r.sec;
    i.has_code = r.keyed();
    i.game = r.game;
    for (const auto& [n, id] : r.members) {
        const Client* c = client(id);
        i.nodes.push_back({static_cast<uint8_t>(n - 1), room_vip(r.id, n), room_mac(r.id, n), c ? c->nickname : std::string()});
    }
    i.adv = r.adv;
    return i;
}

// c is member n of r now: JOINED, the UDP offer, and the new room state for everyone.
void Rooms::seat(Client& c, RoomS& r, uint8_t n, const std::string& nick) {
    r.members[n] = c.id;
    c.room = r.id;
    c.n = n;
    c.nickname = nick.empty() ? "Player" : nick;
    Out o(kJoined);
    o.u32(r.id).u32(room_vip(r.id, n)).u8(static_cast<uint8_t>(n - 1)).u32(++r.seats).raw(r.salt.data(), 16);
    queue(c, o.finish());
    udp_grant(c);
    push_room_state(r.id);
}

// The next free number after the last one given, so a visitor with an old list does not land in another room. 0: no room left.
uint32_t Rooms::free_room_id() {
    if (rooms.size() >= kMaxRooms) return 0;
    do last_room = last_room % kMaxRoomId + 1;
    while (rooms.count(last_room));
    return last_room;
}

void Rooms::push_room_state(uint32_t room) {
    const auto it = rooms.find(room);
    if (it == rooms.end()) return;
    Out o(kRoomState);
    write_room(o, info(it->second));
    const std::vector<uint8_t> f = o.finish();
    for (const auto& [n, id] : it->second.members)
        if (Client* c = client(id)) queue(*c, f);
}

// Takes c out of its room; notify: LEFT / ROOM_STATE to the others (false while the server stops). The host leaving closes the room
// (LEFT 1 to every guest). Returns a log line when a room closed.
std::string Rooms::leave_room(Client& c, bool notify) {
    if (!c.room) return {};
    const uint32_t room = std::exchange(c.room, 0);
    const uint8_t n = std::exchange(c.n, uint8_t{0});
    udp_revoke(c);
    const auto it = rooms.find(room);
    if (it == rooms.end()) return {};
    if (n == 1) {
        const RoomS r = std::move(it->second);
        rooms.erase(it);
        for (const auto& [m, id] : r.members) {
            Client* o = m == 1 ? nullptr : client(id);
            if (!o) continue;
            o->room = 0;
            o->n = 0;
            udp_revoke(*o);
            if (notify) {
                Out f(kLeft);
                f.u16(static_cast<uint16_t>(LeftReason::HostClosed));
                queue(*o, f.finish());
            }
        }
        return "room " + std::to_string(room) + " closed";
    }
    it->second.members.erase(n);
    if (notify) push_room_state(room);
    return {};
}

// ---- frames (reader thread) ----------------------------------------------------------------------------------------------------------
Flow Rooms::bad(Client& c, uint8_t type) {
    std::lock_guard<std::mutex> lk(mu);
    queue(c, error_frame(kLobbyBadFrame, "Malformed message."));
    char why[40];
    std::snprintf(why, sizeof why, "bad frame (type 0x%02x)", type);
    return {true, why};
}

Flow Rooms::hello(Client& c, uint8_t type, const uint8_t* p, size_t n, bool* done) {
    if (type != kHello) {
        std::lock_guard<std::mutex> lk(mu);
        queue(c, error_frame(kLobbyBadFrame, "HELLO must come first."));
        return {true, "no hello"};
    }
    In in(p, n);
    const uint8_t version = in.u8();
    const char* refuse = nullptr;
    uint16_t code = 0;
    Key16 room_code{};
    if (version != kRelayProto) {   // what follows is that version's own: not read
        code = kLobbyBadProto;
        refuse = version < kRelayProto ? "Update needed: this host or relay is newer than your game. Update your game."
                                       : "Update needed: this host or relay is older than your game. Update the game or the launcher that hosts.";
    } else {
        in.u8();
        in.str();   // the program's build stamp: for a packet trace, not checked
        const std::string pass = in.str();
        room_code = in.b16();
        if (!in.done()) return bad(c, type);
        if (!opt.password.empty() && pass != opt.password) code = kLobbyPassword, refuse = "Wrong server password.";
    }
    std::lock_guard<std::mutex> lk(mu);
    if (refuse) {
        queue(c, error_frame(code, refuse));
        return {true, code == kLobbyPassword ? "wrong password"
                                             : "it speaks relay protocol " + std::to_string(version) + ", this relay " + std::to_string(kRelayProto)};
    }
    if (!secure_random(c.challenge.data(), c.challenge.size())) return {true, "no random source"};
    c.code = room_code;
    Out o(kWelcome);
    o.u32(c.id).raw(c.challenge.data(), 16).str(opt.server_version);
    queue(c, o.finish());
    *done = true;
    return {};
}

// The answer to SCAN: open rooms and the rooms with c's code, not full, that match the filter and run the same game; how many run
// another build or other mods is told as a number only. As many ROOM_LIST frames as it takes, the last with more = 0.
void Rooms::list_rooms(Client& c, uint64_t lcid, uint16_t scene, const GameId& game) {
    struct Page {
        Out body{0};
        uint8_t count = 0;
    };
    std::vector<Page> pages(1);
    uint8_t other_build = 0, other_mods = 0;   // kMaxRooms fits
    for (const auto& [id, r] : rooms) {
        if ((r.keyed() && !equal(r.code, c.code)) || r.members.size() >= r.max) continue;
        if ((lcid && r.lcid != lcid) || (scene != 0xFFFF && r.scene != scene)) continue;
        if (r.game.build != game.build) {
            ++other_build;
            continue;
        }
        if (r.game.mods != game.mods) {
            ++other_mods;
            continue;
        }
        Out one(0);
        write_room(one, info(r));
        const size_t n = one.b.size() - 5;   // without Out's frame header
        if (pages.back().body.b.size() + n > kMaxFrame) pages.emplace_back();
        pages.back().body.raw(one.b.data() + 5, n);
        ++pages.back().count;
    }
    static_assert(kMaxRooms <= kMaxListed);
    for (const Page& pg : pages) {
        Out o(kRoomList);
        o.u8(&pg != &pages.back()).u8(pg.count).u8(other_build).u8(other_mods).raw(pg.body.b.data() + 5, pg.body.b.size() - 5);
        queue(c, o.finish());
    }
}

Flow Rooms::handle(Client& c, uint8_t type, const uint8_t* p, size_t n) {
    In in(p, n);
    switch (type) {
        case kHello: {
            std::lock_guard<std::mutex> lk(mu);
            queue(c, error_frame(kLobbyBadFrame, "HELLO was already sent."));
            return {true, "second hello"};
        }
        case kPing: {
            const uint32_t nonce = in.u32();
            if (!in.done()) return bad(c, type);
            Out o(kPong);
            o.u32(nonce);
            std::lock_guard<std::mutex> lk(mu);
            queue(c, o.finish());
            return {};
        }
        case kUdpMode: {
            const uint8_t on = in.u8();
            if (!in.done() || on > 1) return bad(c, type);
            bool changed, now_on;
            {
                std::lock_guard<std::mutex> lk(mu);
                now_on = on && c.udp_known;   // only with a proven endpoint
                changed = now_on != c.udp_on;
                c.udp_on = now_on;
            }
            if (changed) NXLOG_I("net", "relay: client %u datagrams over %s", c.id, now_on ? "UDP" : "TCP");
            return {};
        }
        case kScan: {
            const uint64_t lcid = in.u64();
            const uint16_t scene = in.u16();
            const GameId game = read_game(in);
            if (!in.done()) return bad(c, type);
            std::lock_guard<std::mutex> lk(mu);
            list_rooms(c, lcid, scene, game);
            return {};
        }
        case kCreate: {
            RoomS r;
            r.lcid = in.u64();
            r.scene = in.u16();
            r.ver = static_cast<int16_t>(in.u16());
            r.max = in.u8();
            r.sec = in.u8();
            r.pass = in.b16();
            r.game = read_game(in);
            r.join_key = in.b16();
            const std::string nick = clean(in.str());
            r.adv = in.blob();
            if (!in.done() || r.max < 1 || r.max > kMaxNodes || nick.size() > kMaxNick || r.adv.size() > kMaxAdvertise) return bad(c, type);
            uint32_t id = 0;
            bool keyed;
            {
                std::lock_guard<std::mutex> lk(mu);
                if (c.room) {
                    queue(c, error_frame(kLobbyBadFrame, "Already in a room."));
                    return {};
                }
                r.code = c.code;
                keyed = r.keyed();
                if (keyed && r.join_key == kNoKey) {
                    queue(c, error_frame(kLobbyBadFrame, "Malformed message."));
                    return {true, "a room code without a join key"};
                }
                id = !keyed || secure_random(r.salt.data(), r.salt.size()) ? free_room_id() : 0;
                if (!id) {
                    queue(c, error_frame(kLobbyRoomFull, "The server has no free room."));
                    return {};
                }
                r.id = id;
                seat(c, rooms[id] = std::move(r), 1, nick);
            }
            NXLOG_I("net", "relay: room %u created by client %u%s", id, c.id, keyed ? " (room code)" : "");
            return {};
        }
        case kJoin: {
            const uint32_t room = in.u32();
            const int16_t ver = static_cast<int16_t>(in.u16());
            const Key16 pass = in.b16();
            const GameId game = read_game(in);
            const Key16 proof = in.b16();
            const std::string nick = clean(in.str());
            if (!in.done() || nick.size() > kMaxNick) return bad(c, type);
            std::lock_guard<std::mutex> lk(mu);
            if (c.room) {
                queue(c, error_frame(kLobbyBadFrame, "Already in a room."));
                return {};
            }
            const auto it = rooms.find(room);
            // a room with a code: the proof is checked before anything else about the room is told
            if (it != rooms.end() && it->second.keyed()) {
                if (ip_blocked(c.ip)) return too_many_codes(c);
                if (!equal(proof, auth::join_proof(it->second.join_key, c.challenge, c.id, room))) return wrong_code(c);
            }
            const char* err = nullptr;
            uint16_t code = 0;
            if (it == rooms.end()) code = kLobbyNoRoom, err = "That room does not exist any more.";
            else if (it->second.rejected.count(c.id)) code = kLobbyRejected, err = "The host turned you away from this room.";
            else if (it->second.members.size() >= it->second.max) code = kLobbyRoomFull, err = "That room is full.";
            else if (it->second.game.build != game.build) code = kLobbyBuild, err = "That room runs another game version.";
            else if (it->second.game.mods != game.mods) code = kLobbyMods, err = "That room has other gameplay mods.";
            else if (it->second.ver != ver) code = kLobbyVersion, err = "That room runs another communication version.";
            else if (!equal(it->second.pass, pass)) code = kLobbyPassword, err = "Wrong room passphrase.";
            if (err) {
                queue(c, error_frame(code, err));
                return {};
            }
            uint8_t node = 2;
            while (it->second.members.count(node)) ++node;   // max <= kMaxNodes, so one is free
            seat(c, it->second, node, nick);
            return {};
        }
        case kLeave: {
            if (!in.done()) return bad(c, type);
            std::string line;
            {
                std::lock_guard<std::mutex> lk(mu);
                if (!c.room) return {};
                line = leave_room(c, true);
                Out o(kLeft);
                o.u16(static_cast<uint16_t>(LeftReason::YouLeft));
                queue(c, o.finish());
            }
            if (!line.empty()) NXLOG_I("net", "relay: %s", line.c_str());
            return {};
        }
        case kAdvertise: {
            std::vector<uint8_t> adv = in.blob();
            if (!in.done() || adv.size() > kMaxAdvertise) return bad(c, type);
            std::lock_guard<std::mutex> lk(mu);
            const auto it = c.n == 1 ? rooms.find(c.room) : rooms.end();
            if (it == rooms.end()) {
                queue(c, error_frame(kLobbyNotHost, "Only the host can do that."));
                return {};
            }
            it->second.adv = std::move(adv);
            push_room_state(c.room);
            return {};
        }
        case kReject: {
            const uint32_t target = in.u32();
            if (!in.done()) return bad(c, type);
            std::lock_guard<std::mutex> lk(mu);
            const auto it = c.n == 1 ? rooms.find(c.room) : rooms.end();
            if (it == rooms.end()) {
                queue(c, error_frame(kLobbyNotHost, "Only the host can do that."));
                return {};
            }
            const uint8_t m = static_cast<uint8_t>(target & 0xFF);
            if ((target & ~0xFFu) != room_vip(c.room, 0) || m == 1) return {};   // unknown vip / the host's own: ignored
            const auto mem = it->second.members.find(m);
            Client* o = mem == it->second.members.end() ? nullptr : client(mem->second);
            if (!o) return {};
            const uint32_t room = c.room;
            leave_room(*o, true);
            if (const auto r = rooms.find(room); r != rooms.end()) r->second.rejected.insert(o->id);
            Out f(kLeft);
            f.u16(static_cast<uint16_t>(LeftReason::Rejected));
            queue(*o, f.finish());
            return {};
        }
        case kDatagram: {
            const uint16_t src_port = in.u16();
            const uint32_t dst_ip = in.u32();
            const uint16_t dst_port = in.u16();
            const size_t len = in.u16();
            if (!in.need(len) || in.o + len != in.n || len > kMaxData) return bad(c, type);
            std::lock_guard<std::mutex> lk(mu);
            if (c.room) route(c.room, c.n, src_port, dst_ip, dst_port, in.p + in.o, len);
            return {};
        }
        default: return bad(c, type);
    }
}

// ---- UDP packets (the UDP thread) ----
void Rooms::udp_packet(const uint8_t* b, size_t n, const sockaddr_in& from) {
    const uint32_t ip = ntohl(from.sin_addr.s_addr);
    if (is_discovery(b, n)) {
        if (is_lan_ipv4(ip)) discovery(b, from);   // the relay may be internet-facing
        return;
    }
    if (n < kUHdr || n > kUMaxPacket) return;
    const uint64_t token = get_le(b + 1, 8);
    const bool is_hello = b[0] == kUHello && n == kUHdr;
    const bool is_data = b[0] == kUData && n >= kUDataHdr;
    if (!is_hello && !is_data) return;
    uint32_t id = 0;
    bool log_ep = false, moved = false;
    {
        std::lock_guard<std::mutex> lk(mu);
        const auto t = tokens.find(token);
        Client* c = t == tokens.end() ? nullptr : client(t->second);
        if (!c || c->ip != ip) return;
        const auto now = Clock::now();
        if (now - c->udp_window >= std::chrono::seconds(1)) c->udp_window = now, c->udp_count = 0;
        if (++c->udp_count > kUdpPacketsPerSec) return;
        if (is_hello) {
            // the endpoint is wherever the latest HELLO came from (a NAT may move it); ACK = the HELLO's size
            const bool same = c->udp_known && same_addr(c->udp_addr, from);
            log_ep = !same;
            moved = c->udp_known && !same;
            c->udp_addr = from;
            c->udp_known = true;
            id = c->id;
            uint8_t ack[kUHdr];
            ack[0] = kUAck;
            std::memcpy(ack + 1, b + 1, 8);
            ::sendto(usock, reinterpret_cast<const char*>(ack), sizeof ack, 0, reinterpret_cast<const sockaddr*>(&from), sizeof from);
        } else if (c->udp_known && same_addr(c->udp_addr, from) && c->room) {
            route(c->room, c->n, static_cast<uint16_t>(get_le(b + 9, 2)), static_cast<uint32_t>(get_le(b + 11, 4)),
                  static_cast<uint16_t>(get_le(b + 15, 2)), b + kUDataHdr, n - kUDataHdr);
        }
    }
    if (log_ep) NXLOG_I("net", "relay: client %u UDP endpoint %s%s", id, addr_str(ip, ntohs(from.sin_port)).c_str(), moved ? " (moved)" : "");
}

void Rooms::discovery(const uint8_t* request, const sockaddr_in& from) {
    size_t open = 0;
    {
        std::lock_guard<std::mutex> lk(mu);
        for (const auto& [id, r] : rooms)
            if (!r.keyed() && r.members.size() < r.max) ++open;
    }
    const std::vector<uint8_t> rep = discovery_reply(request, port, open, opt.nickname);
    ::sendto(usock, reinterpret_cast<const char*>(rep.data()), static_cast<int>(rep.size()), 0, reinterpret_cast<const sockaddr*>(&from), sizeof from);
}

}  // namespace nxrt::vnet::relay_detail
