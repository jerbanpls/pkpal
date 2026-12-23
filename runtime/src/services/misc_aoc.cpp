// SPDX-License-Identifier: GPL-3.0-or-later
// aoc:u: add-on content (see misc.cpp).
#include "misc_internal.h"

namespace nxrt::services::miscsvc {

namespace {

// ---- aoc:u ------------------------------------------------------------------------------------------------------------------------
// The add-on content (DLC) of [fs] aoc_dir is installed (add_on_contents(), services.h); without it, none. The base id of the title's
// add-on content is its program id + 0x1000, an add-on's index its id minus that. fsp-srv OpenDataStorageByDataId serves their RomFS.
// List*: ListAddOnContent (u32 offset, u32 count, pid placeholder), ListAddOnContentByApplicationId (u64 application id, u32
// offset, u32 count; [1.0.0-6.2.0]) -> u32 written, the indices in a u32 array (Switchbrew aoc:u, Ryujinx IAddOnContentManager).
// `at`: the byte offset of the u32 offset argument (0 or 8).
uint32_t aoc_list(Incoming& req, Outgoing& rsp, size_t at, bool this_title, const char* what) {
    const ipc::GuestBuffer b = req.output(0);
    zero_buffer(b);
    const auto& list = add_on_contents();
    const uint32_t offset = req.read<uint32_t>(at), count = req.read<uint32_t>(at + 4);
    const uint64_t room = b.addr ? b.size / sizeof(uint32_t) : 0;
    const uint64_t want = std::min<uint64_t>(count, room);
    uint32_t n = 0;
    for (size_t i = offset; this_title && i < list.size() && n < want; ++i, ++n)
        std::memcpy(buf_mut(b) + n * sizeof(uint32_t), &list[i].index, sizeof(uint32_t));
    rsp.put<uint32_t>(n);
    NXLOG_I("aoc", "%s(offset %u, count %u): %u of %zu add-ons", what, offset, count, n, this_title ? list.size() : size_t{0});
    return 0;
}

std::shared_ptr<Service> make_purchase_manager() {
    return make_iface("IPurchaseEventManager", [](Service& s) {
        s.on(2, "GetPurchasedEventReadableHandle", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().aoc_purchased.new_handle());
            return 0;
        });
        s.on(3, "PopPurchasedProductInfo", refuse(kAocNoPurchase, "aoc", "PopPurchasedProductInfo"));
        s.on(4, "PopPurchasedProductInfoWithUid", refuse(kAocNoPurchase, "aoc", "PopPurchasedProductInfoWithUid"));
    });
}
std::shared_ptr<Service> make_contents_manager() {
    return make_iface("IContentsServiceManager", [](Service& s) {
        // The authorization token comes from the network, which this console does not have.
        s.on(0, "RequestContentsAuthorizationToken", refuse(kAocNotConnected, "aoc", "RequestContentsAuthorizationToken"));
    });
}

}  // namespace

std::shared_ptr<Service> make_aoc() {
    return make_iface("IAddOnContentManager", [](Service& s) {
        // Count and list answer the add-ons of [fs] aoc_dir (the ByApplicationId forms only for this title).
        s.on(0, "CountAddOnContentByApplicationId", [](Incoming& req, Outgoing& rsp) -> uint32_t {
            const bool ours = req.read<uint64_t>(0) == profile().program_id;
            const auto n = static_cast<int32_t>(ours ? add_on_contents().size() : 0);
            rsp.put<int32_t>(n);
            NXLOG_I("aoc", "CountAddOnContentByApplicationId(0x%016llX): %d", static_cast<unsigned long long>(req.read<uint64_t>(0)), n);
            return 0;
        });
        s.on(1, "ListAddOnContentByApplicationId", [](Incoming& req, Outgoing& rsp) -> uint32_t {
            return aoc_list(req, rsp, 8, req.read<uint64_t>(0) == profile().program_id, "ListAddOnContentByApplicationId");
        });
        s.on(2, "CountAddOnContent", [](Incoming&, Outgoing& rsp) -> uint32_t {
            const auto n = static_cast<int32_t>(add_on_contents().size());
            rsp.put<int32_t>(n);
            NXLOG_I("aoc", "CountAddOnContent: %d", n);
            return 0;
        });
        s.on(3, "ListAddOnContent", [](Incoming& req, Outgoing& rsp) -> uint32_t {
            return aoc_list(req, rsp, 0, true, "ListAddOnContent");
        });
        s.on(4, "GetAddOnContentBaseIdByApplicationId", [](Incoming& req, Outgoing& rsp) -> uint32_t {
            rsp.put<uint64_t>(req.read<uint64_t>(0) + kAocBaseIdOffset);
            return 0;
        });
        s.on(5, "GetAddOnContentBaseId", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint64_t>(profile().program_id + kAocBaseIdOffset);
            NXLOG_I("aoc", "GetAddOnContentBaseId: 0x%016llX", static_cast<unsigned long long>(profile().program_id + kAocBaseIdOffset));
            return 0;
        });
        s.on(6, "PrepareAddOnContentByApplicationId", accept("aoc", "PrepareAddOnContentByApplicationId"));
        s.on(7, "PrepareAddOnContent", accept("aoc", "PrepareAddOnContent"));
        const CommandFn list_event = [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().aoc_list_changed.new_handle());
            return 0;
        };
        s.on(8, "GetAddOnContentListChangedEvent", list_event);
        s.on(9, "GetAddOnContentLostErrorCode", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint64_t>(0);   // no add-on content was lost
            return 0;
        });
        s.on(10, "GetAddOnContentListChangedEventWithProcessId", list_event);
        s.on(11, "NotifyMountAddOnContent", accept("aoc", "NotifyMountAddOnContent"));
        s.on(12, "NotifyUnmountAddOnContent", accept("aoc", "NotifyUnmountAddOnContent"));
        s.on(13, "IsAddOnContentMountedForDebug", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
        s.on(50, "CheckAddOnContentMountStatus", accept("aoc", "CheckAddOnContentMountStatus"));
        const CommandFn purchase = [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put_service(make_purchase_manager());
            return 0;
        };
        s.on(100, "CreateEcPurchasedEventManager", purchase);
        s.on(101, "CreatePermanentEcPurchasedEventManager", purchase);
        s.on(110, "CreateContentsServiceManager", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put_service(make_contents_manager());
            return 0;
        });
        s.on(200, "SetRequiredAddOnContentsOnContentsAvailabilityTransition",
                  accept("aoc", "SetRequiredAddOnContentsOnContentsAvailabilityTransition"));
    });
}

}  // namespace nxrt::services::miscsvc
