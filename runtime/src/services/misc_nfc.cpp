// SPDX-License-Identifier: GPL-3.0-or-later
// irs, nfc:user, nfc:mf:u and nfp:user: no IR camera, NFC switched off (see misc.cpp).
#include "misc_internal.h"

namespace nxrt::services::miscsvc {

// ---- irs --------------------------------------------------------------------------------------------------------------------------
// No IR camera is connected: sessions are accepted, processors accept and do nothing, and the camera handle is 0.
std::shared_ptr<Service> make_irs() {
    return make_iface("IIrSensorServer", [](Service& s) {
        s.on(302, "ActivateIrsensor", accept("irs", "ActivateIrsensor"));
        s.on(303, "DeactivateIrsensor", accept("irs", "DeactivateIrsensor"));
        s.on(304, "GetIrsensorSharedMemoryHandle", [](Incoming&, Outgoing& rsp) -> uint32_t {
            services::ServiceSharedMemory sm(kIrsSharedMemorySize, "irs");
            if (!sm.ok()) return kNotSupported;
            rsp.copied.push_back(sm.new_handle());
            return 0;
        });
        s.on(305, "StopImageProcessor", accept("irs", "StopImageProcessor"));
        s.on(306, "RunMomentProcessor", accept("irs", "RunMomentProcessor"));
        s.on(307, "RunClusteringProcessor", accept("irs", "RunClusteringProcessor"));
        s.on(308, "RunImageTransferProcessor", accept("irs", "RunImageTransferProcessor"));
        s.on(309, "GetImageTransferProcessorState", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint32_t>(0);
            return 0;
        });
        s.on(310, "RunTeraPluginProcessor", accept("irs", "RunTeraPluginProcessor"));
        s.on(311, "GetNpadIrCameraHandle", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint32_t>(0);   // no camera: handle 0
            return 0;
        });
        s.on(314, "CheckFirmwareVersion", accept("irs", "CheckFirmwareVersion"));
        s.on(318, "StopImageProcessorAsync", accept("irs", "StopImageProcessorAsync"));
        s.on(319, "ActivateIrsensorWithFunctionLevel", accept("irs", "ActivateIrsensorWithFunctionLevel"));
    });
}

namespace {

// ---- nfc:user, nfc:mf:u, nfp:user -------------------------------------------------------------------------------------------------
// NFC is switched off: the state is NonInitialized, nothing is enabled, and there are no devices. Commands that need a device answer
// the no-device result.
CommandFn nfc_no_device(const char* tag, const char* what) { return refuse(kNfcNoDevice, tag, what); }
CommandFn nfp_no_device(const char* tag, const char* what) { return refuse(kNfpNoDevice, tag, what); }

}  // namespace

std::shared_ptr<Service> make_nfc_user() {
    return make_iface("nn::nfc::detail::IUser", [](Service& s) {
        s.on(0, "InitializeOld", accept("nfc", "InitializeOld"));
        s.on(1, "FinalizeOld", accept("nfc", "FinalizeOld"));
        s.on(2, "GetStateOld", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint32_t>(0);   // NonInitialized
            return 0;
        });
        s.on(3, "IsNfcEnabledOld", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
        s.on(400, "Initialize", accept("nfc", "Initialize"));
        s.on(401, "Finalize", accept("nfc", "Finalize"));
        s.on(402, "GetState", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint32_t>(0);
            return 0;
        });
        s.on(403, "IsNfcEnabled", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
        s.on(404, "ListDevices", [](Incoming& req, Outgoing& rsp) -> uint32_t {
            zero_buffer(req.output(0));
            rsp.put<int32_t>(0);
            return 0;
        });
        s.on(405, "GetDeviceState", nfc_no_device("nfc", "GetDeviceState"));
        s.on(406, "GetNpadId", nfc_no_device("nfc", "GetNpadId"));
        s.on(407, "GetAvailabilityChangeEventHandle", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().nfc_available.new_handle());
            return 0;
        });
        s.on(408, "StartDetection", nfc_no_device("nfc", "StartDetection"));
        s.on(409, "StopDetection", nfc_no_device("nfc", "StopDetection"));
        s.on(410, "GetTagInfo", nfc_no_device("nfc", "GetTagInfo"));
        s.on(411, "GetActivateEventHandle", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().nfc_activate.new_handle());
            return 0;
        });
        s.on(412, "GetDeactivateEventHandle", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().nfc_deactivate.new_handle());
            return 0;
        });
        s.on(1000, "ReadMifare", nfc_no_device("nfc", "ReadMifare"));
        s.on(1001, "WriteMifare", nfc_no_device("nfc", "WriteMifare"));
        s.on(1300, "SendCommandByPassThrough", nfc_no_device("nfc", "SendCommandByPassThrough"));
        s.on(1301, "KeepPassThroughSession", nfc_no_device("nfc", "KeepPassThroughSession"));
        s.on(1302, "ReleasePassThroughSession", nfc_no_device("nfc", "ReleasePassThroughSession"));
    });
}

std::shared_ptr<Service> make_nfp_user() {
    return make_iface("nn::nfp::detail::IUser", [](Service& s) {
        // The object's State (Ryujinx IUser: NonInitialized 0, Initialized 1): GetState reports it, so a caller that checks it
        // before nn::nfp::Initialize does not initialise twice (the SDK aborts on a second Initialize).
        auto state = std::make_shared<std::atomic<uint32_t>>(0);
        s.on(0, "Initialize", [state](Incoming&, Outgoing&) -> uint32_t {
            state->store(1);
            NXLOG_D("nfp", "Initialize: state Initialized");
            return 0;
        });
        s.on(1, "Finalize", [state](Incoming&, Outgoing&) -> uint32_t {
            state->store(0);
            NXLOG_D("nfp", "Finalize: state NonInitialized");
            return 0;
        });
        s.on(2, "ListDevices", [](Incoming& req, Outgoing& rsp) -> uint32_t {
            zero_buffer(req.output(0));
            rsp.put<int32_t>(0);
            return 0;
        });
        s.on(3, "StartDetection", nfp_no_device("nfp", "StartDetection"));
        s.on(4, "StopDetection", nfp_no_device("nfp", "StopDetection"));
        s.on(5, "Mount", nfp_no_device("nfp", "Mount"));
        s.on(6, "Unmount", nfp_no_device("nfp", "Unmount"));
        s.on(7, "OpenApplicationArea", nfp_no_device("nfp", "OpenApplicationArea"));
        s.on(8, "GetApplicationArea", nfp_no_device("nfp", "GetApplicationArea"));
        s.on(9, "SetApplicationArea", nfp_no_device("nfp", "SetApplicationArea"));
        s.on(10, "Flush", nfp_no_device("nfp", "Flush"));
        s.on(11, "Restore", nfp_no_device("nfp", "Restore"));
        s.on(12, "CreateApplicationArea", nfp_no_device("nfp", "CreateApplicationArea"));
        s.on(13, "GetTagInfo", nfp_no_device("nfp", "GetTagInfo"));
        s.on(14, "GetRegisterInfo", nfp_no_device("nfp", "GetRegisterInfo"));
        s.on(15, "GetCommonInfo", nfp_no_device("nfp", "GetCommonInfo"));
        s.on(16, "GetModelInfo", nfp_no_device("nfp", "GetModelInfo"));
        s.on(17, "AttachActivateEvent", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().nfp_activate.new_handle());
            return 0;
        });
        s.on(18, "AttachDeactivateEvent", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().nfp_deactivate.new_handle());
            return 0;
        });
        s.on(19, "GetState", [state](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint32_t>(state->load());
            return 0;
        });
        s.on(20, "GetDeviceState", nfp_no_device("nfp", "GetDeviceState"));
        s.on(21, "GetNpadId", nfp_no_device("nfp", "GetNpadId"));
        s.on(22, "GetApplicationAreaSize", nfp_no_device("nfp", "GetApplicationAreaSize"));
        s.on(23, "GetAvailabilityChangeEventHandle", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(events().nfp_available.new_handle());
            return 0;
        });
        s.on(24, "RecreateApplicationArea", nfp_no_device("nfp", "RecreateApplicationArea"));
        s.on(25, "StartDetectionWithFilter", nfp_no_device("nfp", "StartDetectionWithFilter"));
    });
}

// IUserManager of nfc:user, nfc:mf:u and nfp:user: CreateUserInterface returns the user object for that service. The nfc:mf:u
// IUser has no command table here (its ids are not in the sources read), so its commands answer kStandInAnswered.
std::shared_ptr<Service> make_user_manager(const char* name, std::shared_ptr<Service> (*make_user)()) {
    return make_iface(name, [make_user](Service& s) {
        s.on(0, "CreateUserInterface", [make_user](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put_service(make_user());
            return 0;
        });
    });
}
std::shared_ptr<Service> make_mifare_user() { return make_iface("nn::nfc::mifare::detail::IUser", [](Service&) {}); }

}  // namespace nxrt::services::miscsvc
