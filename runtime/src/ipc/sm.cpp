// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The service manager "sm:" (switchbrew "Services API"): the game's first service, which hands out sessions to all the others by name.
#include <array>
#include <cstring>
#include <string>

#include "nxrt/ipc.h"
#include "nxrt/log.h"

namespace nxrt::ipc {
namespace {

constexpr const char* kTag = "sm";
constexpr uint32_t kInvalidServiceName = kernel::result_code(21, 6);

// The name every command but 0 and 4 starts with: 8 bytes, zero-padded, without a final zero when all 8 are used.
std::string service_name(const Incoming& req) {
    const auto raw = req.read<std::array<char, 8>>(0);
    return std::string(raw.data(), strnlen(raw.data(), raw.size()));
}

uint32_t get_service_handle(Incoming& req, Outgoing& rsp) {
    const std::string name = service_name(req);
    if (name.empty()) return kInvalidServiceName;
    NXLOG_I(kTag, "GetServiceHandle %s", name.c_str());
    rsp.put_service(service_by_name(name));
    return kernel::kOk;
}

// Services provided by the game are not supported.
uint32_t refuse(Incoming& req, Outgoing&) {
    NXLOG_W(kTag, "command %u for \"%s\": the game cannot provide a service of its own", req.number, service_name(req).c_str());
    return kernel::kStandInAnswered;
}

uint32_t register_client(Incoming& req, Outgoing&) {
    NXLOG_D(kTag, "RegisterClient, process id 0x%llx", static_cast<unsigned long long>(req.sender));
    return kernel::kOk;
}

uint32_t detach_client(Incoming&, Outgoing&) { return kernel::kOk; }

// By command number.
constexpr struct {
    const char* name;
    uint32_t (*run)(Incoming&, Outgoing&);
} kCommands[] = {
    {"RegisterClient", register_client},
    {"GetServiceHandle", get_service_handle},
    {"RegisterService", refuse},
    {"UnregisterService", refuse},
    {"DetachClient", detach_client},
};

}  // namespace

std::shared_ptr<Service> make_service_manager() {
    auto sm = std::make_shared<Service>("sm:");
    uint32_t number = 0;
    for (const auto& [name, run] : kCommands) sm->on(number++, name, run);
    return sm;
}

}  // namespace nxrt::ipc
