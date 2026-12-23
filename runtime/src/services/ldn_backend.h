// SPDX-License-Identifier: GPL-3.0-or-later
// The ldn:u backends behind one interface. ldn.cpp's LdnService picks one per service object (ldn_protocol.h) and forwards to it; each
// backend owns its process-wide state and puts it back with reset() (ldn_reset). Backends: lan (the ldn_mitm format on the home network,
// ldn_lan.cpp) and linkplay (Ldn on the relay lobby, ldn_linkplay.cpp; with Link Play off LdnService uses an offline Ldn).
#pragma once
#include <cstdint>
#include <memory>

#include "nxrt/services.h"

namespace nxrt::services::ldn_impl {

// One IUserLocalCommunicationService object's command handlers. shutdown(): the object was released (leave the network, drop links).
class LdnSession {
public:
    virtual ~LdnSession() = default;
    virtual void shutdown() = 0;
};

class LdnBackend {
public:
    virtual ~LdnBackend() = default;
    virtual const char* name() const = 0;
    // A new service object: adds the nn::ldn command table to s and returns the session those commands run on (LdnService keeps it and
    // shuts it down on close).
    virtual std::shared_ptr<LdnSession> open(ipc::Service& s) = 0;
    // Back to the state before the first service object: lobbies, relay clients, discovery cache (whatever the backend made).
    // network_reset calls it on every backend, also the one not in use.
    virtual void reset() = 0;
};

LdnBackend& linkplay_backend();   // ldn_linkplay.cpp
LdnBackend& lan_backend();        // ldn_lan.cpp: the ldn_mitm home-network format ([net] protocol = lan)

// Whether the game has local wireless started (nn::ldn Initialize, until Finalize) on protocol p: sockets it makes then are its local
// play's (network_bsd.cpp). ldn.cpp.
enum class Protocol : uint8_t;
bool session_started(Protocol p);

}  // namespace nxrt::services::ldn_impl
