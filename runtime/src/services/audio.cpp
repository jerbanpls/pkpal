// SPDX-License-Identifier: GPL-3.0-or-later
// audren:u and aud:u (S3c): the audio devices. The game mixes its own sound and plays it through audout:u (audio_out.cpp), so there is no
// audio renderer: opening one is refused.
#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string_view>

#include "nxrt/config.h"
#include "services_internal.h"
#include "typed_cmd.h"

namespace nxrt::services {

using ipc::Incoming;
using ipc::Outgoing;
using ipc::Service;

namespace {

constexpr uint32_t kNotOffered = res(153, 513);   // 0x40299

// ---- the audio devices ------------------------------------------------------------------------------------------------------------
enum Device : size_t { kHeadphones, kSpeaker, kTv, kUsb, kDeviceCount };
constexpr std::string_view kDeviceNames[] = {"AudioStereoJackOutput", "AudioBuiltInSpeakerOutput", "AudioTvOutput", "AudioUsbDeviceOutput"};
static_assert(std::size(kDeviceNames) == kDeviceCount);
constexpr size_t kListed = kUsb;                  // the USB device answers to its name but is not listed

using DeviceName = std::array<char, 0x100>;       // as it lies in a buffer: zero filled

DeviceName padded_name(size_t device) {
    DeviceName name{};
    kDeviceNames[device].copy(name.data(), name.size());
    return name;
}

// The device a buffer names, kDeviceCount when it is none of ours.
size_t device_named(const ipc::GuestBuffer& b) {
    DeviceName name;
    const std::string_view text(name.data(), strnlen(name.data(), buf_read(b, name.data(), name.size())));
    return static_cast<size_t>(std::find(std::begin(kDeviceNames), std::end(kDeviceNames), text) - std::begin(kDeviceNames));
}

// What the process keeps about its devices. The volumes are only read back; the events have nothing to report, so nobody signals them.
struct DeviceState {
    DeviceState() { volume.fill(1.0f); }
    std::array<float, kDeviceCount> volume;
    ServiceEvent any_change, input_change, output_change;
};
std::mutex g_devices_mu;
DeviceState& devices() {   // the caller holds g_devices_mu
    static DeviceState s;
    return s;
}

int32_t list_names(typed::OutBuf out) {
    std::array<DeviceName, kListed> names;
    for (size_t i = 0; i < names.size(); ++i) names[i] = padded_name(i);
    const uint64_t fit = std::min<uint64_t>(out.size / sizeof(DeviceName), names.size());
    return static_cast<int32_t>(buf_write(out, names.data(), fit * sizeof(DeviceName)) / sizeof(DeviceName));
}

void set_volume(typed::InBuf<0> name, float volume) {
    const size_t device = device_named(name);
    if (device == kDeviceCount) return;
    std::lock_guard lock(g_devices_mu);
    devices().volume[device] = volume;
}

float get_volume(typed::InBuf<0> name) {
    const size_t device = device_named(name);
    if (device == kDeviceCount) return 0.0f;
    std::lock_guard lock(g_devices_mu);
    return devices().volume[device];
}

void active_name(typed::OutBuf out) {
    if (out.size < sizeof(DeviceName)) return;
    const DeviceName name = padded_name(profile().docked ? kTv : kSpeaker);
    buf_write(out, name.data(), name.size());
}

template <ServiceEvent DeviceState::*event>
typed::Handle event_handle() {
    std::lock_guard lock(g_devices_mu);
    return {(devices().*event).new_handle()};
}

int32_t channel_count() { return config_get_int("audio", "channels", 2) == 6 ? 6 : 2; }

using typed::call, typed::refused;

// The ...Auto commands and the "output device" ones are later names for the same questions.
constexpr typed::Row kDeviceCommands[] = {
    call<list_names>(0, "ListAudioDeviceName"),
    call<list_names>(6, "ListAudioDeviceNameAuto"),
    call<list_names>(14, "ListAudioOutputDeviceName"),
    call<set_volume>(1, "SetAudioDeviceOutputVolume"),
    call<set_volume>(7, "SetAudioDeviceOutputVolumeAuto"),
    call<get_volume>(2, "GetAudioDeviceOutputVolume"),
    call<get_volume>(8, "GetAudioDeviceOutputVolumeAuto"),
    call<active_name>(3, "GetActiveAudioDeviceName"),
    call<active_name>(10, "GetActiveAudioDeviceNameAuto"),
    call<active_name>(13, "GetActiveAudioOutputDeviceName"),
    call<event_handle<&DeviceState::any_change>>(4, "QueryAudioDeviceSystemEvent"),
    call<event_handle<&DeviceState::input_change>>(11, "QueryAudioDeviceInputEvent"),
    call<event_handle<&DeviceState::output_change>>(12, "QueryAudioDeviceOutputEvent"),
    call<channel_count>(5, "GetActiveChannelCount"),
    refused(15, "AcquireAudioOutputDeviceNotification", kNotOffered),
    refused(16, "ReleaseAudioOutputDeviceNotification", kNotOffered),
    refused(17, "AcquireAudioInputDeviceNotification", kNotOffered),
};

// ---- audren:u ---------------------------------------------------------------------------------------------------------------------
std::shared_ptr<Service> open_devices() { return make_iface("nn::audio::detail::IAudioDevice", typed::add_rows<kDeviceCommands>); }

constexpr typed::Row kRendererCommands[] = {
    refused(0, "OpenAudioRenderer", kNotOffered),
    refused(1, "GetWorkBufferSize", kNotOffered),
    refused(3, "OpenAudioRendererForManualExecution", kNotOffered),
    call<open_devices>(2, "GetAudioDeviceService"),
    call<open_devices>(4, "GetAudioDeviceServiceWithRevisionInfo"),   // the revision makes no difference
};

std::shared_ptr<Service> make_audren() { return make_iface("audren:u", typed::add_rows<kRendererCommands>); }

}  // namespace

// aud:u (Switch 2): the SDK's user client session (nn::audio::CreateUserClientSessionByHipc). nn::audio::CreateAudioRendererManager(false)
// asks it for the renderer manager with cmd 2 instead of opening audren:u; the answer is the same IAudioRendererManager object.
std::shared_ptr<Service> make_aud_user() {
    auto s = std::make_shared<Service>("aud:u");
    // cmds 0/1: inferred from OpenAudioOut asking for cmd 1 (in, out, renderer in that order).
    s->on(0, "CreateAudioInManager", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put_service(audio_in_manager());
        return 0;
    });
    s->on(1, "CreateAudioOutManager", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put_service(audio_out_manager());
        return 0;
    });
    s->on(2, "CreateAudioRendererManager", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put_service(make_audren());
        return 0;
    });
    return s;
}

void register_audio() {
    add("audren:u", [] { return make_audren(); });
    add("aud:u", [] { return make_aud_user(); });
    register_audio_out();
}

void audio_reset() {
    {
        std::lock_guard lock(g_devices_mu);
        devices() = DeviceState{};
    }
    audio_out_reset();
}

}  // namespace nxrt::services
