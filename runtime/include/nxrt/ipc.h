// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Services at message level: what a service is, what one of its commands gets, and what it gives back. Reading and writing the messages,
// sessions and domains are the message layer's own (src/ipc/ipc.cpp).
//
//     auto s = std::make_shared<ipc::Service>("example");
//     s->on(3, "Double", [](ipc::Incoming& in, ipc::Outgoing& out) -> uint32_t {
//         out.put(in.read<uint32_t>(0) * 2);
//         return 0;                                   // any other value is the result code, and what was put out is dropped
//     });
#pragma once
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "nxrt/kernel.h"

namespace nxrt::hipc {
struct Message;
}

namespace nxrt::ipc {

class Service;
struct ServiceCounters;

// Memory of the game that a command reads or fills. Both 0: the caller sent none.
struct GuestBuffer {
    uint64_t addr = 0, size = 0;
};

// What came in. It lives, with everything it points to, until the command returns; only the calling game thread sees it.
struct Incoming {
    uint32_t number = 0;                                // of the command
    std::span<const uint8_t> args;                      // the raw arguments
    std::span<const uint32_t> copied;                   // handles the caller lent: the service may look behind them
    std::vector<std::shared_ptr<Service>> services;     // passed in; null for one the caller does not hold
    uint64_t sender = 0;                                // process id, 0 when the caller sent none
    const hipc::Message* message = nullptr;             // where the buffers are (nxrt/hipc.h); null for a request made here

    // The value at a byte offset of the arguments, at any alignment; all zeros when it does not fit completely.
    template <class T>
    T read(size_t offset) const {
        static_assert(std::is_trivially_copyable_v<T>, "arguments are plain bytes");
        alignas(T) std::array<std::byte, sizeof(T)> bytes{};
        if (offset <= args.size() && sizeof(T) <= args.size() - offset) std::memcpy(bytes.data(), args.data() + offset, sizeof(T));
        return std::bit_cast<T>(bytes);
    }

    // The n-th buffer of each direction. The SDK may send the same buffer in one of two ways ("auto select", switchbrew "IPC
    // Marshalling"), so these look at both.
    GuestBuffer input(size_t n) const;                  // the n-th send buffer, else the n-th pointer buffer
    GuestBuffer output(size_t n) const;                 // the n-th receive buffer, else the n-th entry of the receive list
};

// What goes out when the result is 0.
struct Outgoing {
    std::vector<uint8_t> bytes;
    std::vector<uint32_t> copied, moved;                // handles; a moved one is the caller's from here on
    std::vector<std::shared_ptr<Service>> services;

    // Appends the value's bytes, without alignment: a command puts its own padding.
    template <class T>
    void put(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>, "answers are plain bytes");
        const size_t at = bytes.size();
        bytes.resize(at + sizeof(T));
        std::memcpy(bytes.data() + at, &value, sizeof(T));
    }
    void put_service(std::shared_ptr<Service> s) { services.push_back(std::move(s)); }
};

using CommandFn = std::function<uint32_t(Incoming&, Outgoing&)>;   // gives the result code

// A service, or an interface one of its commands returned. Use it as it is, with commands from outside, or derive from it. Always held by
// std::shared_ptr.
class Service : public std::enable_shared_from_this<Service> {
public:
    explicit Service(std::string name) : name_(std::move(name)) {}
    virtual ~Service() = default;
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    const std::string& name() const { return name_; }

    // Adds a command, or replaces the one with this number. Before the first request only: requests look commands up on many threads
    // without a lock. The command's name is there for whoever reads the caller.
    void on(uint32_t number, const char* command_name, CommandFn run);

    // Runs one request. Overridden by a service that answers itself; it may leave the rest to this one.
    virtual uint32_t respond(Incoming& in, Outgoing& out);
    // The last session, domain and request let go of the service, and nothing else holds it.
    virtual void on_unused() {}
    virtual bool is_stand_in() const { return false; }

private:
    friend struct ServiceCounters;                      // the message layer's, one per name

    struct Command {
        uint32_t number;
        CommandFn run;
    };
    std::string name_;
    std::vector<Command> commands_;                     // by number
    std::atomic<ServiceCounters*> counters_{nullptr};   // set once, by the first request: release, and acquire by the others
};

// Answers for a service that does not exist here: logs the command and gives kernel::kStandInAnswered.
class StandInService : public Service {
public:
    using Service::Service;
    uint32_t respond(Incoming& in, Outgoing& out) override;
    bool is_stand_in() const override { return true; }
};

// ---- finding services --------------------------------------------------------------------------------------------------------
using ServiceMaker = std::function<std::shared_ptr<Service>()>;
void offer_service(const std::string& name, ServiceMaker maker);          // replaces an earlier maker of the name
std::shared_ptr<Service> service_by_name(const std::string& name);        // a stand-in when nobody offers the name
std::shared_ptr<Service> make_service_manager();                          // "sm:"

// ---- sessions ----------------------------------------------------------------------------------------------------------------
uint32_t new_session_handle(std::shared_ptr<Service> service);            // a handle to a new session with it; 0: no service, or no room
uint32_t connect_to_port(const char* name, uint32_t* out_handle);         // ConnectToNamedPort
uint32_t send_request(uint32_t session, uint64_t message_addr, uint64_t message_bytes);   // SendSyncRequest: the answer overwrites the message

std::string request_summary();             // one line per service that was asked: requests, unknown commands

}  // namespace nxrt::ipc
