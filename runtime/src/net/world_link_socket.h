// SPDX-License-Identifier: GPL-3.0-or-later
// The world link's one UDP socket (net/world_link.cpp): unconnected, non-blocking, IPv4, sendto / recvfrom to any address, and a wait
// for readability. Winsock calls; the POSIX build gets the same calls from the shim (src/os/compat/winsock2.h).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace nxrt::world_link {

struct Addr {
    uint32_t ip = 0;     // host order, 1.2.3.4 = 0x01020304
    uint16_t port = 0;
    bool operator==(const Addr& o) const { return ip == o.ip && port == o.port; }
    bool operator<(const Addr& o) const { return ip != o.ip ? ip < o.ip : port < o.port; }
    std::string str() const;
};

// "host:port", "host" (default_port) or "[...]" is refused: IPv4 and names that resolve to IPv4 only. False with *err.
bool resolve(const std::string& address, uint16_t default_port, Addr* out, std::string* err);

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // Bound to 0.0.0.0:port (0: any free port). False with *err.
    bool open(uint16_t port, std::string* err);
    void close();
    bool send_to(const Addr& to, const uint8_t* p, size_t n);   // false: not sent (logged by the caller as a drop)
    // One datagram: its size, 0 when none is waiting, -1 when the socket failed. A datagram longer than cap is reported as cap + 1.
    int recv_from(uint8_t* p, size_t cap, Addr* from);
    // Waits at most ms for a datagram; true when one is waiting.
    bool wait(int ms);
    uint16_t port() const { return port_; }

private:
    uintptr_t s_ = ~uintptr_t{0};
    uint16_t port_ = 0;
};

}  // namespace nxrt::world_link
