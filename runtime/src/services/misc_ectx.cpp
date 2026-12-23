// SPDX-License-Identifier: GPL-3.0-or-later
// ectx:aw (error context writer) (see misc.cpp).
#include "misc_internal.h"

namespace nxrt::services::miscsvc {

namespace {

// ---- ectx:aw ----------------------------------------------------------------------------------------------------------------------
// Error-context writer: the registrar takes the context and drops it.
std::shared_ptr<Service> make_ectx_registrar() {
    return make_iface("nn::err::context::IContextRegistrar", [](Service& s) {
        s.on(0, "Complete", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<int32_t>(0);   // context_descriptor
            return 0;
        });
    });
}

}  // namespace

std::shared_ptr<Service> make_ectx() {
    return make_iface("nn::err::context::IWriterForApplication", [](Service& s) {
        s.on(0, "CreateContextRegistrar", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put_service(make_ectx_registrar());
            return 0;
        });
    });
}

}  // namespace nxrt::services::miscsvc
