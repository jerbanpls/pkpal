// SPDX-License-Identifier: GPL-3.0-or-later
// Stub services: every command is logged and answered with kernel::kStandInAnswered (see include/nxrt/ipc.h).
#include <cstdio>

#include "nxrt/config.h"
#include "nxrt/hipc.h"
#include "nxrt/ipc.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"

namespace nxrt::ipc {

namespace detail {
uint64_t note_unhandled(Service& s, uint32_t cmd);   // ipc.cpp: counts the command, returns the per-(service, cmd) count

// Bring-up probe ([ipc] stub_result / NXRT_IPC_STUB_RESULT): the Result of every command nobody answers. The default is the recognisable
// kStandInAnswered; 0 makes them "succeed" with an empty reply so the boot goes on past the first refused command and lists the next
// ones (the guest then reads zeros for every output, so what follows is only a map of which services it asks for, in what order).
uint32_t unanswered_result() {
    static const uint32_t answer = static_cast<uint32_t>(config_get_int("ipc", "stub_result", kernel::kStandInAnswered));
    return answer;
}
}  // namespace detail

uint32_t StandInService::respond(Incoming& req, Outgoing&) {
    const uint32_t answer = detail::unanswered_result();
    const uint64_t n = detail::note_unhandled(*this, req.number);
    // Logged at Warn once per (service, command); the end-of-run summary has the counts.
    if (n == 1) {
        char hex[2 * 32 + 1] = "";                              // the first 32 bytes of the raw arguments: what is needed to name the command
        for (size_t i = 0; i < req.args.size() && i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", req.args[i]);
        const hipc::Message& m = req.message ? *req.message : hipc::Message{};
        NXLOG_W("ipc",
                "STUB SERVICE %s cmd %u (in %zu bytes [%s], %zu copy, %zu move handles, buffers a%zu b%zu x%zu c%zu w%zu) -> 0x%x",
                name().c_str(), req.number, req.args.size(), hex, req.copied.size(), m.move.size(), m.send.size(), m.recv.size(),
                m.ptrs.size(), m.recv_list.size(), m.exch.size(), answer);
    }
    return answer;
}

}  // namespace nxrt::ipc
