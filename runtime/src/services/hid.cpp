// SPDX-License-Identifier: GPL-3.0-or-later
// hid service (IHidServer, S3c): the applet resource, the thread that samples, and the commands of nn::hid::IHidServer. One sample: hid_sampling.cpp.
// The numbers of the accepted commands come from ScarletNX src/nx/hle/services/hid.swipc (GPL-3.0-or-later).
// Command semantics: Switchbrew "HID services" (https://switchbrew.org/wiki/HID_services).
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <type_traits>

#include "hid_internal.h"
#include "nxrt/gauge.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/platform_facts.h"

namespace nxrt::services {

namespace hidsvc {

// Never destroyed: the sampler thread is joined by hid_reset(), so no static destructor has to deal with it.
HidState& st() {
    static HidState* s = new HidState();
    return *s;
}

}  // namespace hidsvc

using namespace hidsvc;

namespace {

void sampler_main(HidState* s) {
    log_set_thread_name("hid-sampler");
    while (!s->stop.load()) {
        if (s->background.load() && s->resources.load() > 0) hid_sample_once();
        // Phones (facts::kPhone) sample every 8 ms: a sample writes every npad's rings (about 75 us on a Tensor G2 (Mali-G710), 0.6 % of all the
        // game's CPU at 5 ms), and the latest one is read once per frame, which on a phone is 40 ms or more.
        std::this_thread::sleep_for(std::chrono::milliseconds(facts::kPhone ? 8 : 5));
    }
}

// Caller holds st().mu.
void ensure_sampler(HidState& s) {
    if (!s.sampler.joinable()) s.sampler = std::thread(sampler_main, &s);
}

// VibrationDeviceHandle and SixAxisSensorHandle: one byte each, from the lowest.
struct DeviceHandle {
    uint8_t type, npad_id, position;
};
constexpr DeviceHandle decode_handle(uint32_t h) {
    return {static_cast<uint8_t>(h), static_cast<uint8_t>(h >> 8), static_cast<uint8_t>(h >> 16)};
}

// The InputSnapshot slot of a handle's pad, -1 when its pad id is invalid.
int slot_of_handle(uint32_t h) {
    const auto entry = entry_of_npad_id(decode_handle(h).npad_id);
    return entry ? static_cast<int>(slot_of_entry(*entry)) : -1;
}

// Forwards a stored value to the vibration sink: the handle's npad slot and its position (0 left or the only device, 1 right). Handles
// whose npad is invalid or whose position is past 1 are not forwarded. Called without st().mu held.
void forward_vibration(uint32_t h, const VibValue& v) {
    const int slot = slot_of_handle(h);
    const uint32_t hand = decode_handle(h).position;
    if (slot < 0 || hand > 1) return;
    nxrt::hid::VibrationValue out;
    out.amp_low = v.amp_low;
    out.freq_low = v.freq_low;
    out.amp_high = v.amp_high;
    out.freq_high = v.freq_high;
    vibration_dispatch(static_cast<uint32_t>(slot), static_cast<int>(hand), out);
}

// ---- commands ---------------------------------------------------------------------------------------------------------------------------
// A command that is accepted and does nothing (Switchbrew: stubbed, or nothing to do here). Writes `out_bytes` zero bytes as its reply.
void ignore_cmd(ipc::Service& svc, uint32_t id, const char* name, size_t out_bytes = 0) {
    svc.on(id, name, [name, out_bytes](ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
        NXLOG_D("hid", "%s: accepted and ignored", name);
        rsp.bytes.resize(rsp.bytes.size() + out_bytes, 0);
        return 0;
    });
}

// A command whose handle output is 0 on hardware (Switchbrew: "[10.0.0+] Stubbed, just returns 0").
void zero_handle_cmd(ipc::Service& svc, uint32_t id, const char* name) {
    svc.on(id, name, [name](ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
        NXLOG_D("hid", "%s: stubbed, returns handle 0", name);
        rsp.copied.push_back(0);
        return 0;
    });
}

// Gauge (include/nxrt/gauge.h): IAppletResource objects alive (the sampler runs while any is).
GaugeCounter g_hid_resources("hid.applet_resources");

// IAppletResource (nn::hid::IAppletResource): one per CreateAppletResource. While one is alive the sampler runs.
class AppletResource : public ipc::Service {
public:
    AppletResource() : ipc::Service("nn::hid::IAppletResource") {
        st().resources++;
        g_hid_resources.add(1);
        on(0, "GetSharedMemoryHandle", [](ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
            HidState& s = st();
            std::lock_guard<std::mutex> lk(s.mu);
            if (!shm_ready(s)) return kernel::kOutOfMemory;
            const uint32_t h = s.shm->new_handle();
            if (!h) return kResultNoHandle;
            rsp.copied.push_back(h);
            return 0;
        });
    }
    ~AppletResource() override {
        st().resources--;
        g_hid_resources.sub(1);
    }
};

std::shared_ptr<ipc::Service> make_vibration_list() {
    return make_iface("nn::hid::IActiveVibrationDeviceList", [](ipc::Service& svc) {
        ignore_cmd(svc, 0, "ActivateVibrationDevice");   // the devices are activated and never vibrate (ScarletNX hid.swipc)
    });
}

// ---- the commands that keep or answer something. Each is a plain function; kCommands below gives it its number and name. An applet user
// id among the arguments is not looked at.
template <class T>
struct MemberType;
template <class V>
struct MemberType<V HidState::*> {
    using type = V;
};

// Keeps the argument at raw offset `At` in one field of the state. A bool travels as a byte.
template <auto Field, size_t At = 0>
uint32_t keep(ipc::Incoming& req, ipc::Outgoing&) {
    using V = typename MemberType<decltype(Field)>::type;
    std::lock_guard<std::mutex> lk(st().mu);
    if constexpr (std::is_same_v<V, bool>)
        st().*Field = req.read<uint8_t>(At) != 0;
    else
        st().*Field = req.read<V>(At);
    return 0;
}

template <auto Field>
uint32_t answer(ipc::Incoming&, ipc::Outgoing& rsp) {
    std::lock_guard<std::mutex> lk(st().mu);
    rsp.put(st().*Field);
    return 0;
}
static_assert(sizeof(bool) == 1, "answer() sends a bool as one byte");

template <bool HidState::*Device, bool On = true>
uint32_t activate(ipc::Incoming&, ipc::Outgoing&) {
    std::lock_guard<std::mutex> lk(st().mu);
    st().*Device = On;
    return 0;
}

uint32_t set_supported_ids(ipc::Incoming& req, ipc::Outgoing&) {
    std::array<uint32_t, kNpadCount> ids{};
    const size_t n = buf_read(req.input(0), ids.data(), sizeof ids) / sizeof ids[0];
    uint32_t mask = 0;
    for (size_t i = 0; i < n; ++i)
        if (const auto entry = entry_of_npad_id(ids[i])) mask |= 1u << *entry;
    std::lock_guard<std::mutex> lk(st().mu);
    st().supported_index_mask = mask;
    return 0;
}

// The event is signalled at once: a game waits on it once before it looks at the styles for the first time.
uint32_t style_event_handle(ipc::Incoming& req, ipc::Outgoing& rsp) {
    const auto entry = entry_of_npad_id(req.read<uint32_t>(0));
    if (!entry) return kResultInvalidNpadId;
    std::lock_guard<std::mutex> lk(st().mu);
    ServiceEvent& changed = st().style_event[*entry];
    const uint32_t handle = changed.new_handle();
    if (!handle) return kResultNoHandle;
    changed.signal();
    rsp.copied.push_back(handle);
    return 0;
}

// The four lights on a pad, bit 0 the first. Handheld and "other" have none lit.
uint32_t player_leds(ipc::Incoming& req, ipc::Outgoing& rsp) {
    static constexpr uint64_t kLights[kNpadCount] = {0b0001, 0b0011, 0b0111, 0b1111, 0b1001, 0b0101, 0b1101, 0b0110, 0, 0};
    const auto entry = entry_of_npad_id(req.read<uint32_t>(0));
    if (!entry) return kResultInvalidNpadId;
    rsp.put(kLights[*entry]);
    return 0;
}

// Written straight into the block; the next change of the pad's style sets it again.
template <uint32_t Mode>
uint32_t assign_joy(ipc::Incoming& req, ipc::Outgoing&) {
    const auto entry = entry_of_npad_id(req.read<uint32_t>(0));
    if (!entry) return 0;
    std::lock_guard<std::mutex> lk(st().mu);
    if (uint8_t* host = host_of(st())) w32(host, kNpads + *entry * kNpadEntrySize + kJoyAssignmentMode, Mode);
    return 0;
}

// Also answers whether the other half became a pad of its own (u8), and which (u32 at 4): never.
uint32_t assign_joy_with_destination(ipc::Incoming& req, ipc::Outgoing& rsp) {
    rsp.put<uint64_t>(0);
    return assign_joy<1>(req, rsp);
}

uint32_t motion_at_rest(ipc::Incoming& req, ipc::Outgoing& rsp) {
    const int slot = slot_of_handle(req.read<uint32_t>(0));
    rsp.put<uint8_t>(slot < 0 || read_input().npad[slot].six_axis.at_rest);
    return 0;
}

// ---- rumble
static_assert(sizeof(VibValue) == 16, "VibrationValue");

void deliver_rumble(std::span<const uint32_t> handles, std::span<const VibValue> values) {
    {
        std::lock_guard<std::mutex> lk(st().mu);
        for (size_t i = 0; i < handles.size(); ++i) st().vibration[handles[i]] = values[i];
    }
    for (size_t i = 0; i < handles.size(); ++i) forward_vibration(handles[i], values[i]);
}

// The two buffers of the commands that send several values: as many pairs as both hold, at most 16.
struct RumbleBatch {
    static constexpr uint32_t kMax = 16;
    uint32_t count;
    explicit RumbleBatch(const ipc::Incoming& req) {
        const ipc::GuestBuffer h = req.input(0), v = req.input(1);
        count = static_cast<uint32_t>(std::min<uint64_t>({h.size / sizeof(uint32_t), v.size / sizeof(VibValue), kMax}));
        buf_read(h, handles_.data(), count * sizeof(uint32_t));
        buf_read(v, values_.data(), count * sizeof(VibValue));
    }
    std::span<const uint32_t> handles() const { return {handles_.data(), count}; }
    std::span<const VibValue> values() const { return {values_.data(), count}; }

private:
    std::array<uint32_t, kMax> handles_{};
    std::array<VibValue, kMax> values_{};
};

uint32_t send_rumble(ipc::Incoming& req, ipc::Outgoing&) {
    const uint32_t handle = req.read<uint32_t>(0);
    const VibValue value = req.read<VibValue>(4);
    deliver_rumble({&handle, 1}, {&value, 1});
    return 0;
}

uint32_t send_rumble_batch(ipc::Incoming& req, ipc::Outgoing&) {
    const RumbleBatch batch(req);
    deliver_rumble(batch.handles(), batch.values());
    return 0;
}

uint32_t last_rumble(ipc::Incoming& req, ipc::Outgoing& rsp) {
    std::lock_guard<std::mutex> lk(st().mu);
    const auto it = st().vibration.find(req.read<uint32_t>(0));
    rsp.put(it != st().vibration.end() ? it->second : VibValue{});
    return 0;
}

uint32_t rumble_device_info(ipc::Incoming& req, ipc::Outgoing& rsp) {
    struct Info {
        uint32_t kind, place;   // kind: 0 unknown, 1 linear motor, 2 GameCube motor; place: 0 none, 1 left, 2 right
    };
    const uint32_t handle = req.read<uint32_t>(0);
    const DeviceHandle dev = decode_handle(handle);
    if (slot_of_handle(handle) < 0) return kResultInvalidNpadId;
    if (dev.position > 1) return kResultInvalidDeviceIndex;
    Info info{};
    if ((dev.type >= 3 && dev.type <= 7) || dev.type == 32 || dev.type == 33) info = {1, dev.position + 1u};
    if (dev.type == 8) info = {2, 0};
    rsp.put(info);
    return 0;
}

uint32_t rumble_device_mounted(ipc::Incoming& req, ipc::Outgoing& rsp) {
    const auto entry = entry_of_npad_id(decode_handle(req.read<uint32_t>(0)).npad_id);
    std::lock_guard<std::mutex> lk(st().mu);
    rsp.put<uint8_t>(entry && st().connected[*entry]);
    return 0;
}

uint32_t open_vibration_list(ipc::Incoming&, ipc::Outgoing& rsp) {
    rsp.put_service(make_vibration_list());
    return 0;
}

struct Command {
    uint32_t id;
    const char* name;
    uint32_t (*run)(ipc::Incoming&, ipc::Outgoing&);
};
constexpr Command kCommands[] = {
    {1, "ActivateDebugPad", activate<&HidState::debug_pad_active>},
    {11, "ActivateTouchScreen", activate<&HidState::touch_active>},
    {21, "ActivateMouse", activate<&HidState::mouse_active>},
    {31, "ActivateKeyboard", activate<&HidState::keyboard_active>},
    {68, "IsSixAxisSensorFusionEnabled", answer<&HidState::sixaxis_fusion>},
    {69, "EnableSixAxisSensorFusion", keep<&HidState::sixaxis_fusion>},
    {82, "IsSixAxisSensorAtRest", motion_at_rest},
    {100, "SetSupportedNpadStyleSet", keep<&HidState::supported_styles>},
    {101, "GetSupportedNpadStyleSet", answer<&HidState::supported_styles>},
    {102, "SetSupportedNpadIdType", set_supported_ids},
    {103, "ActivateNpad", activate<&HidState::npad_active>},
    {104, "DeactivateNpad", activate<&HidState::npad_active, false>},
    {106, "AcquireNpadStyleSetUpdateEventHandle", style_event_handle},
    {108, "GetPlayerLedPattern", player_leds},
    {109, "ActivateNpadWithRevision", activate<&HidState::npad_active>},
    {120, "SetNpadJoyHoldType", keep<&HidState::joy_hold, 8>},
    {121, "GetNpadJoyHoldType", answer<&HidState::joy_hold>},
    {122, "SetNpadJoyAssignmentModeSingleByDefault", assign_joy<1>},
    {123, "SetNpadJoyAssignmentModeSingle", assign_joy<1>},
    {124, "SetNpadJoyAssignmentModeDual", assign_joy<0>},
    {128, "SetNpadHandheldActivationMode", keep<&HidState::handheld_activation, 8>},
    {129, "GetNpadHandheldActivationMode", answer<&HidState::handheld_activation>},
    {131, "IsUnintendedHomeButtonInputProtectionEnabled", answer<&HidState::unintended_home_protection>},
    {132, "EnableUnintendedHomeButtonInputProtection", keep<&HidState::unintended_home_protection>},
    {133, "SetNpadJoyAssignmentModeSingleWithDestination", assign_joy_with_destination},
    {200, "GetVibrationDeviceInfo", rumble_device_info},
    {201, "SendVibrationValue", send_rumble},
    {202, "GetActualVibrationValue", last_rumble},
    {203, "CreateActiveVibrationDeviceList", open_vibration_list},
    {204, "PermitVibration", keep<&HidState::vibration_permitted>},
    {205, "IsVibrationPermitted", answer<&HidState::vibration_permitted>},
    {206, "SendVibrationValues", send_rumble_batch},
    {211, "IsVibrationDeviceMounted", rumble_device_mounted},
    {1000, "SetNpadCommunicationMode", keep<&HidState::npad_communication>},
    {1001, "GetNpadCommunicationMode", answer<&HidState::npad_communication>},
};

// Accepted without any effect; answered with this many zero bytes.
struct Accepted {
    uint32_t id;
    const char* name;
    uint32_t reply_bytes = 0;
};
constexpr Accepted kAccepted[] = {
    {32, "SendKeyboardLockKeyEvent"},
    {51, "ActivateXpad"},
    {55, "GetXpadIds", 8},
    {56, "ActivateJoyXpad"},
    {59, "GetJoyXpadIds", 8},
    {60, "ActivateSixAxisSensor"},
    {61, "DeactivateSixAxisSensor"},
    {63, "ActivateJoySixAxisSensor"},
    {64, "DeactivateJoySixAxisSensor"},
    {66, "StartSixAxisSensor"},
    {67, "StopSixAxisSensor"},
    {70, "SetSixAxisSensorFusionParameters"},
    {71, "GetSixAxisSensorFusionParameters", 8},
    {72, "ResetSixAxisSensorFusionParameters"},
    {73, "SetAccelerometerParameters"},
    {74, "GetAccelerometerParameters", 8},
    {75, "ResetAccelerometerParameters"},
    {76, "SetAccelerometerPlayMode"},
    {77, "GetAccelerometerPlayMode", 4},
    {78, "ResetAccelerometerPlayMode"},
    {79, "SetGyroscopeZeroDriftMode"},
    {80, "GetGyroscopeZeroDriftMode", 4},
    {81, "ResetGyroscopeZeroDriftMode"},
    {83, "IsFirmwareUpdateAvailableForSixAxisSensor", 1},
    {91, "ActivateGesture"},
    {107, "DisconnectNpad"},
    {125, "MergeSingleJoyAsDualJoy"},
    {126, "StartLrAssignmentMode"},
    {127, "StopLrAssignmentMode"},
    {130, "SwapNpadAssignment"},
    {134, "SetNpadAnalogStickUseCenterClamp"},
    {207, "SendVibrationGcErmCommand"},
    {208, "GetActualVibrationGcErmCommand", 8},
    {209, "BeginPermitVibrationSession"},
    {210, "EndPermitVibrationSession"},
    {212, "SendVibrationValueInBool"},
    {300, "ActivateConsoleSixAxisSensor"},
    {301, "StartConsoleSixAxisSensor"},
    {302, "StopConsoleSixAxisSensor"},
    {303, "ActivateSevenSixAxisSensor"},
    {304, "StartSevenSixAxisSensor"},
    {305, "StopSevenSixAxisSensor"},
    {306, "InitializeSevenSixAxisSensor"},
    {307, "FinalizeSevenSixAxisSensor"},
    {308, "SetSevenSixAxisSensorFusionStrength"},
    {309, "GetSevenSixAxisSensorFusionStrength", 4},
    {310, "ResetSevenSixAxisSensorTimestamp"},
    {400, "IsUsbFullKeyControllerEnabled", 1},
    {1002, "SetTouchScreenConfiguration"},
    {1003, "IsFirmwareUpdateNeededForNotification", 1},
    {1004, "SetTouchScreenOutputRanges"},
};
constexpr Accepted kZeroHandles[] = {
    {40, "AcquireXpadIdEventHandle"},
    {58, "GetJoyXpadLifoHandle"},
    {62, "GetSixAxisSensorLifoHandle"},
    {65, "GetJoySixAxisSensorLifoHandle"},
};

void setup_hid(ipc::Service& svc) {
    // ---- resource and the device activations
    svc.on(0, "CreateAppletResource", [](ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
        {
            std::lock_guard<std::mutex> lk(st().mu);
            ensure_sampler(st());
        }
        rsp.put_service(std::make_shared<AppletResource>());
        NXLOG_I("hid", "CreateAppletResource");
        return 0;
    });
    for (const Command& c : kCommands) svc.on(c.id, c.name, c.run);
    for (const Accepted& c : kAccepted) ignore_cmd(svc, c.id, c.name, c.reply_bytes);
    for (const Accepted& c : kZeroHandles) zero_handle_cmd(svc, c.id, c.name);
    svc.on(214, "SendVibrationValues2", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        // Switch 2: nn::hid::detail::SendVibrationValues (sdk 0x750064d360) sends this instead of 206 unless the Switch 1 compatible
        // mode is set, with the same two buffers (handles, VibrationValues) and an extra u16 (2). Forwarded like 206.
        const RumbleBatch batch(req);
        deliver_rumble(batch.handles(), batch.values());
        std::lock_guard<std::mutex> lk(st().mu);
        if (!st().vib214_logged && batch.count) {
            st().vib214_logged = true;
            NXLOG_I("hid", "SendVibrationValues2 (214): %u values, first handle %x, routed to the pad rumble", batch.count, batch.handles()[0]);
        }
        return 0;
    });

    // ---- Switch 2 Joy-Con 2 mouse (Nmouse / Jcms). Ids from the sdk proxy thunks (0x75006701b4..0x75006702ec, IHidServer vtable
    // slots 0x538..0x5B8) matched to the nn::hid::detail callers; raw-data layouts from the thunks' CMIF writers. docs/hid_mouse_sw2.md.
    // The game imports only the wrappers behind 3110, 3111, 3112, 3131 and 3136-3139; the others get the answer a server with the two
    // listed devices gives. There is no 3114-3129 or 3134 in the SDK's table.
    svc.on(3110, "InitializeJcms", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        const uint64_t size = req.read<uint64_t>(8);   // aruid at 0
        std::lock_guard<std::mutex> lk(st().mu);
        HidState& s = st();
        s.jcms_addr = tm_addr(req, size, kJcmsMinSize, "InitializeJcms");
        s.jcms_size = s.jcms_addr ? size : 0;
        if (s.jcms_addr) jcms_setup(s);
        NXLOG_I("hid", "InitializeJcms(size %llx) -> block %llx", static_cast<unsigned long long>(size), static_cast<unsigned long long>(s.jcms_addr));
        return 0;
    });
    svc.on(3111, "FinalizeJcms", [](ipc::Incoming&, ipc::Outgoing&) -> uint32_t {
        std::lock_guard<std::mutex> lk(st().mu);
        st().jcms_addr = st().jcms_size = 0;
        NXLOG_I("hid", "FinalizeJcms");
        return 0;
    });
    svc.on(3112, "StartJcms", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        // u32 JcmsHandle @0, aruid @8. The game calls it every frame for each Joy-Con 2 mouse it found, so a call proves it read the
        // Nmouse handle table. The Jcms rings are sampled whether started or not.
        std::lock_guard<std::mutex> lk(st().mu);
        if (st().jcms_starts < 3) NXLOG_I("hid", "StartJcms(handle %x): the game found the Joy-Con 2 mouse", req.read<uint32_t>(0));
        st().jcms_starts++;
        return 0;
    });
    // u32 JcmsHandle @0, aruid @8. Not imported by the game; the rings keep sampling (nothing to stop).
    ignore_cmd(svc, 3113, "StopJcms");
    // InitializeNmouse with an NmouseStateRange (sdk 0x75006576c0): the width and height come from the SDK's range table (720p, 1080p,
    // 1440p, 4K), the pointer type is 0. The SDK sends SetMergedNmouseSourceTypes(6) right after it.
    svc.on(3130, "InitializeNmouseWithStateRange", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        return nm_initialize(req, "InitializeNmouseWithStateRange");
    });
    svc.on(3131, "FinalizeNmouse", [](ipc::Incoming&, ipc::Outgoing&) -> uint32_t {
        std::lock_guard<std::mutex> lk(st().mu);
        st().nm_addr = st().nm_size = 0;
        g_jc2_listed.store(false);
        g_jc2_active.store(false);
        NXLOG_I("hid", "FinalizeNmouse");
        return 0;
    });
    // SetNmousePointerRanges / SetNmouseStateRanges (sdk 0x7500656cc0, 0x75006578c0): s32 width @0, s32 height @4, aruid @8. The new
    // range applies from the next sample (pointer position and the state's range fields).
    svc.on(3132, "SetNmousePointerRanges", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        const int32_t w = req.read<int32_t>(0), h = req.read<int32_t>(4);
        std::lock_guard<std::mutex> lk(st().mu);
        if (w > 0) st().nm_w = w;
        if (h > 0) st().nm_h = h;
        NXLOG_I("hid", "SetNmousePointerRanges(%d, %d)", w, h);
        return 0;
    });
    // GetNmousePointerRanges / GetNmouseStateRanges (sdk 0x7500656d40, 0x7500657960): aruid in; out s32 width @0, s32 height @4.
    svc.on(3133, "GetNmousePointerRanges", [](ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
        std::lock_guard<std::mutex> lk(st().mu);
        rsp.put<int32_t>(st().nm_w);
        rsp.put<int32_t>(st().nm_h);
        return 0;
    });
    // EnableShowingCursor (sdk 0x750065719c): bool @0, aruid @8. Stored where the client reads it back
    // (NmouseTransferMemoryAccessor::IsEnabledShowingCursor, block +0x8E68).
    svc.on(3135, "EnableShowingCursor", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        std::lock_guard<std::mutex> lk(st().mu);
        if (st().nm_addr) reinterpret_cast<uint8_t*>(st().nm_addr)[kNmShowCursor] = req.read<uint8_t>(0) ? 1 : 0;
        return 0;
    });
    svc.on(3136, "SetNmouseButtonConfigJoyLeftJcms", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        std::lock_guard<std::mutex> lk(st().mu);
        st().nm_btn_left = req.read<uint64_t>(8);   // aruid at 0
        return 0;
    });
    svc.on(3137, "SetNmouseButtonConfigJoyRightJcms", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        std::lock_guard<std::mutex> lk(st().mu);
        st().nm_btn_right = req.read<uint64_t>(8);
        return 0;
    });
    svc.on(3138, "SetMergedNmouseSourceTypes", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        std::lock_guard<std::mutex> lk(st().mu);
        st().nm_merged_types = req.read<uint32_t>(0);   // aruid at 8
        return 0;
    });
    // InitializeNmouse (sdk 0x75006569e0, the form the game uses: 0xC000 bytes, 1920x1080).
    svc.on(3139, "InitializeNmouse", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t { return nm_initialize(req, "InitializeNmouse"); });
    // SetNmousePointerPosition (sdk 0x7500657410): s32 x @0, s32 y @4, aruid @8, NmouseHandle @0x10. The pointer is the PC mouse, which
    // the game cannot move: accepted and logged.
    svc.on(3140, "SetNmousePointerPosition", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        NXLOG_I("hid", "SetNmousePointerPosition(%d, %d, handle %llx): the pointer is the PC mouse, not moved", req.read<int32_t>(0),
                req.read<int32_t>(4), static_cast<unsigned long long>(req.read<uint64_t>(0x10)));
        return 0;
    });
    // EnableNmousePointer (sdk 0x75006572b0): bool @0, aruid @8, NmouseHandle @0x10. Stored in that handle's info byte, which the client
    // reads back (IsEnableNmousePointer, info +0x10).
    svc.on(3141, "EnableNmousePointer", [](ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
        const bool on = req.read<uint8_t>(0) != 0;
        const uint64_t handle = req.read<uint64_t>(0x10);
        std::lock_guard<std::mutex> lk(st().mu);
        HidState& s = st();
        if (!s.nm_addr) return 0;
        uint8_t* b = reinterpret_cast<uint8_t*>(s.nm_addr);
        for (uint32_t i = 0; i < kNmSlots; ++i)
            if (b[kNmHandles + i * 16 + 8] && std::memcmp(b + kNmHandles + i * 16, &handle, 8) == 0) b[kNmInfo + i * kNmInfoSize + 0x10] = on ? 1 : 0;
        return 0;
    });
    // RestrictNmousePointer (sdk 0x7500657630): four floats @0..0xC, aruid @0x10. The PC pointer is not restricted: accepted.
    ignore_cmd(svc, 3142, "RestrictNmousePointer");
    // 3143 (vtable slot 0x5B8): aruid @0, u64 @8; no nn::hid::detail caller in the SDK, name unknown. Accepted.
    ignore_cmd(svc, 3143, "Cmd3143");
}

void hid_stop_sampler(HidState& s) {
    s.stop.store(true);
    if (s.sampler.joinable()) s.sampler.join();
    s.stop.store(false);
}

}  // namespace


void register_hid() {
    add("hid", [] { return make_iface("nn::hid::IHidServer", setup_hid); });
}

void hid_reset() {
    HidState& s = st();
    hid_stop_sampler(s);
    std::lock_guard<std::mutex> lk(s.mu);
    s.supported_styles = kDefaultStyles;
    s.supported_index_mask = kDefaultIdMask;
    s.npad_active = s.debug_pad_active = s.touch_active = s.mouse_active = s.keyboard_active = false;
    s.sixaxis_fusion = false;
    s.vibration_permitted = true;
    s.unintended_home_protection = false;
    s.joy_hold = 0;
    s.handheld_activation = 0;
    s.npad_communication = 0;
    std::memset(s.last_tag, 0, sizeof s.last_tag);
    std::memset(s.connected, 0, sizeof s.connected);
    s.vibration.clear();
    s.nm_addr = s.nm_size = s.jcms_addr = s.jcms_size = 0;
    s.nm_w = 1920;
    s.nm_h = 1080;
    s.nm_merged_types = 0;
    s.nm_btn_left = s.nm_btn_right = 0;
    s.nm_x = s.nm_y = -1;
    s.nm_logged = s.jcms_starts = s.active_logs = 0;
    s.vib214_logged = false;
    g_jc2_listed.store(false);
    g_jc2_active.store(false);
    s.background.store(true);
    for (auto& e : s.style_event) e = ServiceEvent();
    if (s.shm && s.shm->ok() && mem::is_mapped(s.shm->host(), kSize)) {
        init_shm(reinterpret_cast<uint8_t*>(s.shm->host()));
    } else {
        s.shm.reset();   // created again on first use
    }
}

void hid_set_background_sampling(bool enabled) {
    st().background.store(enabled);
}

}  // namespace nxrt::services
