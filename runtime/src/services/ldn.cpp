// SPDX-License-Identifier: GPL-3.0-or-later
// ldn:u: picks the backend per service object (ldn_protocol.h: lan = ldn_lan.cpp, linkplay = ldn_linkplay.cpp, off = its offline answers)
// and holds the service's entry points (the IUserServiceCreator, session_started, ldn_reset, ldnapi). Shared types: ldn_types.h; shared helpers: ldn_internal.h.
#include <atomic>
#include <memory>

#include "nxrt/log.h"
#include "nxrt/services.h"
#include "nxrt/services_api.h"
#include "ldn_backend.h"
#include "ldn_linkplay.h"
#include "ldn_protocol.h"
#include "services_internal.h"

namespace nxrt::services {
using namespace ldn_impl;
namespace {

constexpr uint32_t kCmdInitialize = 400, kCmdFinalize = 401, kCmdInitializeWithVersion = 402;

std::atomic<int> g_started{0};   // service objects between Initialize and Finalize

std::shared_ptr<LdnSession> open_session(ipc::Service& s) {
    switch (protocol()) {
        case Protocol::Lan: return lan_backend().open(s);
        case Protocol::Linkplay: return linkplay_backend().open(s);
        case Protocol::Off: break;
    }
    auto l = std::make_shared<Ldn>(true);
    l->add_commands(s);
    return l;
}

// The service object only forwards: the backend adds the command table and the session it returns is shut down on close. It notes when
// the game has local wireless started (session_started).
class LdnService final : public ipc::Service {
public:
    LdnService() : ipc::Service("nn::ldn::detail::IUserLocalCommunicationService") { session_ = open_session(*this); }
    uint32_t respond(ipc::Incoming& req, ipc::Outgoing& rsp) override {
        const uint32_t cmd = req.number, r = ipc::Service::respond(req, rsp);
        if (r == 0) {
            if (cmd == kCmdInitialize || cmd == kCmdInitializeWithVersion) set_started(true);
            else if (cmd == kCmdFinalize) set_started(false);
        }
        return r;
    }
    void on_unused() override {
        session_->shutdown();
        set_started(false);
    }

private:
    void set_started(bool on) {
        if (started_.exchange(on) != on) g_started.fetch_add(on ? 1 : -1);
    }

    std::shared_ptr<LdnSession> session_;
    std::atomic<bool> started_{false};
};

}  // namespace

namespace ldn_impl {
bool session_started(Protocol p) { return g_started.load(std::memory_order_relaxed) > 0 && protocol() == p; }
}  // namespace ldn_impl

std::shared_ptr<ipc::Service> make_ldn_user_creator() {
    return make_iface("nn::ldn::detail::IUserServiceCreator", [](ipc::Service& s) {
        s.on(0, "CreateUserLocalCommunicationService", [](ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
            note(1000, "IUserServiceCreator CreateUserLocalCommunicationService");
            rsp.put_service(std::make_shared<LdnService>());
            return 0;
        });
        s.on(1, "CreateClientProcessMonitor", [](ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
            note(1001, "IUserServiceCreator CreateClientProcessMonitor");
            rsp.put_service(make_iface("nn::ldn::detail::IClientProcessMonitor", [](ipc::Service& m) {
                m.on(0, "RegisterClient", [](ipc::Incoming&, ipc::Outgoing&) -> uint32_t { return 0; });
            }));
            return 0;
        });
    });
}

void ldn_reset() {
    {
        std::lock_guard<std::mutex> lk(g_seen_mu);
        g_seen.clear();
    }
    ldnapi::set_session_variant(0, "");
    for (LdnBackend* b : {&linkplay_backend(), &lan_backend()}) b->reset();
}

namespace ldnapi {
void set_session_variant(uint8_t v, const char* what) {
    v &= kVariantMask >> kVariantShift;
    Variant& s = variant();
    std::lock_guard<std::mutex> lk(s.mu);
    s.value = v;
    s.what = what ? what : "";
}
uint8_t session_variant() { return own_variant(); }
}  // namespace ldnapi

}  // namespace nxrt::services
