// SPDX-License-Identifier: GPL-3.0-or-later
// Settings services set (nn::settings::ISettingsServer) and set:sys (nn::settings::ISystemSettingsServer), IPC level (S3c).
// Adapted from ScarletNX src/nx/hle/services/set.c and set.swipc (GPL-3.0-or-later): the language order, the region mapping, the
// firmware version layout and the settings-item lookup.
// Adapted from Ryujinx src/Ryujinx.HLE/HOS/Services/Settings/ISettingsServer.cs, ISystemSettingsServer.cs, ResultCode.cs and
// NxSettings.cs (MIT): the not-found and buffer-size handling, the settings table, result module 105.
// Command ids, layouts and enum values follow https://switchbrew.org/wiki/Settings_services and
// https://switchbrew.org/wiki/System_Version_Title (SDK 12.x era).
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>

#include "nxrt/log.h"
#include "services_internal.h"
#include "typed_cmd.h"

namespace nxrt::services {
namespace {

// ---- constants ----------------------------------------------------------------------------------------------------------------
constexpr uint32_t kSetModule = 105;                  // set, set:sys (ScarletNX RC(105, ...), Ryujinx ResultCode ModuleId 105)
constexpr uint32_t kLanguageOutOfRange = 625;         // MakeLanguageCode with an invalid Language (ScarletNX, Ryujinx)
constexpr uint32_t kNullDeviceNicknameBuffer = 808;   // GetDeviceNickName without an output buffer (Ryujinx)

// Language::Count, the nn::settings::Language order of Switchbrew: 18 entries, the last one BrazilianPortuguese (10.1.0+).
constexpr uint32_t kLanguageCount = static_cast<uint32_t>(Language::Count);
// GetAvailableLanguageCodes and its count answer at most 0xF entries (Switchbrew: max_entries 0xF; ScarletNX and Ryujinx cap at 15).
constexpr uint32_t kLanguageCountV1 = 15;
constexpr size_t kNickNameSize = 0x80;                // nn::settings::system::DeviceNickName
constexpr size_t kFirmwareSize = 0x100;               // nn::settings::system::FirmwareVersion (user processes: hard-coded 0x100)
constexpr size_t kSerialSize = 0x18;                  // nn::settings::factory::SerialNumber (Switchbrew: 0x18-byte string)
constexpr size_t kSettingsNameSize = 0x48;            // nn::settings::SettingsName and SettingsItemKey
constexpr int32_t kProductModelNx = 1;                // nn::settings::system::ProductModel: 1 Nx ("HAC", Switch 1)

// ---- state -----------------------------------------------------------------------------------------------------------------------
// The state set:sys keeps for the run and that its getters report: the theme (ColorSetId: 0 Basic White, 1 Basic Black, Switchbrew)
// and the lock screen flag (false by default). Process-wide; every session object shares it. settings_reset() puts it back.
struct State {
    std::atomic<int32_t> color_set{0};
    std::atomic<bool> lock_screen{false};
};
State& state() {
    static State s;
    return s;
}

// ---- helpers ----------------------------------------------------------------------------------------------------------------------
// The codes of the first `limit` languages, as many as fit; answers how many that were.
template <uint32_t limit>
int32_t list_languages(typed::OutBuf out) {
    static_assert(limit <= kLanguageCount);
    std::array<uint64_t, limit> codes;
    for (uint32_t i = 0; i < limit; ++i) codes[i] = language_code_u64(static_cast<Language>(i));
    const uint64_t fit = std::min<uint64_t>(out.size / sizeof codes[0], limit);
    return static_cast<int32_t>(buf_write(out, codes.data(), fit * sizeof codes[0]) / sizeof codes[0]);
}

uint64_t current_language() { return language_code_u64(profile().language); }

typed::Answer<uint64_t> code_of_language(uint32_t language) {
    if (language < kLanguageCount) return language_code_u64(static_cast<Language>(language));
    NXLOG_W("set", "MakeLanguageCode: there is no language %u", language);
    return typed::Code{res(kSetModule, kLanguageOutOfRange)};
}

int32_t region_code() {
    constexpr int kUsa = 1, kLast = 5;   // Japan 0 ... China 5
    const int region = profile().region;
    return region >= 0 && region <= kLast ? region : kUsa;
}

// "major.minor.micro" into out[0..2]; missing trailing parts stay 0. False when even the major part is not a number.
bool parse_version(const std::string& s, uint8_t out[3]) {
    const char* p = s.data();
    const char* end = p + s.size();
    for (int k = 0; k < 3; ++k) {
        unsigned v = 0;
        const auto r = std::from_chars(p, end, v);
        if (r.ec != std::errc{}) return k > 0;
        out[k] = static_cast<uint8_t>(v);
        p = r.ptr;
        if (p == end || *p != '.') break;
        ++p;
    }
    return true;
}

// The 0x100-byte SystemVersion of the System Version Title (Switchbrew "System Version Title", Format table): major, minor, micro
// at 0..2; revision major and minor at 4 and 5; platform "NX" at 0x08; version hash at 0x28 (40 hex characters); display version at
// 0x68 (0x18 bytes); display title at 0x80 (0x80 bytes). The version is profile().firmware ("12.1.0" by default), the title is
// "NintendoSDK Firmware for NX <version>-1.0" and the revision is 1.0 to match it. The hash is Switchbrew's for 12.1.0-1.0; other
// versions get an empty hash because no source for it was checked.
std::array<uint8_t, kFirmwareSize> firmware_version() {
    constexpr char kHash121[] = "76b10c2dab7d3aa73fc162f8dff1655e6a21caf4";
    uint8_t ver[3] = {0, 0, 0};
    const bool parsed = parse_version(profile().firmware, ver);
    const std::string fw = parsed ? profile().firmware : std::string("12.1.0");
    if (!parsed) {
        ver[0] = 12;
        ver[1] = 1;
        ver[2] = 0;
    }
    std::array<uint8_t, kFirmwareSize> v{};
    v[0] = ver[0];
    v[1] = ver[1];
    v[2] = ver[2];
    v[4] = 1;   // revision major
    v[5] = 0;   // revision minor
    std::memcpy(&v[0x08], "NX", 2);
    if (fw == "12.1.0") std::memcpy(&v[0x28], kHash121, 40);
    std::memcpy(&v[0x68], fw.data(), std::min<size_t>(fw.size(), 0x17));
    const std::string title = "NintendoSDK Firmware for NX " + fw + "-1.0";
    std::memcpy(&v[0x80], title.data(), std::min<size_t>(title.size(), 0x7F));
    return v;
}

void whole_firmware(typed::OutBuf out) {
    const auto record = firmware_version();
    buf_write(out, record.data(), record.size());
}

void firmware_title(typed::OutBuf out) {
    constexpr size_t kTitleSize = 0x80;   // the end of the record
    const auto record = firmware_version();
    buf_write(out, record.data() + record.size() - kTitleSize, kTitleSize);
}

typed::Code device_nickname(typed::OutBuf out) {
    if (!out.addr) return {res(kSetModule, kNullDeviceNicknameBuffer)};
    std::array<char, kNickNameSize> name{};
    if (const size_t room = static_cast<size_t>(std::min<uint64_t>(out.size, name.size()))) {
        profile().device_nickname.copy(name.data(), room - 1);   // the last byte stays the closing zero
        buf_write(out, name.data(), room);
    }
    return {};
}

std::array<char, kSerialSize> serial_number() { return {"NXRT0000000000"}; }

// ---- settings items ---------------------------------------------------------------------------------------------------------------
// The system settings a game may read, as the bytes the console hands out: a bool is one byte, an int four, a text ends in a zero.
struct Item {
    std::string_view group, key, value;
};
using namespace std::string_view_literals;
constexpr Item kItems[] = {
    {"account", "na_required_for_network_service", "\x01"sv},
    {"audio", "uac_speaker_enabled", "\0"sv},
    {"idle", "dim_level_percent_lcd", "\x0A\0\0\0"sv},
    {"capsrv", "screenshot_layerstack", "screenshot\0"sv},
};

// A group or key name out of the game's buffer, cut to what the console allows.
struct ItemName {
    explicit ItemName(const ipc::GuestBuffer& b) { buf_read(b, text, sizeof text - 1); }
    char text[kSettingsNameSize] = {};
};

// The value of an item, empty when we have none (no known value is empty).
std::string_view find_item(const ItemName& group, const ItemName& key) {
    for (const Item& item : kItems)
        if (item.group == group.text && item.key == key.text) return item.value;
    return {};
}

uint64_t item_size(typed::InBuf<0> group, typed::InBuf<1> key) { return find_item(ItemName(group), ItemName(key)).size(); }

uint64_t item_value(typed::InBuf<0> group_buf, typed::InBuf<1> key_buf, typed::OutBuf out) {
    const ItemName group(group_buf), key(key_buf);
    const std::string_view value = find_item(group, key);
    if (!value.empty()) return buf_write(out, value.data(), value.size());
    NXLOG_W("set", "settings item %s!%s is not known: answering nothing", group.text, key.text);
    if (out.addr) std::memset(buf_mut(out), 0, static_cast<size_t>(out.size));
    return 0;
}

// ---- the two services -------------------------------------------------------------------------------------------------------------
using typed::call, typed::fixed, typed::kept;

constexpr typed::Row kSet[] = {
    call<current_language>(0, "GetLanguageCode"),
    call<list_languages<kLanguageCountV1>>(1, "GetAvailableLanguageCodes"),
    call<code_of_language>(2, "MakeLanguageCode"),
    fixed(3, "GetAvailableLanguageCodeCount", int32_t{kLanguageCountV1}),
    call<region_code>(4, "GetRegionCode"),
    call<list_languages<kLanguageCount>>(5, "GetAvailableLanguageCodes2"),
    fixed(6, "GetAvailableLanguageCodeCount2", int32_t{kLanguageCount}),
    fixed(8, "GetQuestFlag", false),   // not a shop's demo unit
    call<firmware_title>(10, "GetFirmwareVersionForDebug"),
    call<device_nickname>(11, "GetDeviceNickName"),
};

constexpr typed::Row kSetSys[] = {
    call<whole_firmware>(3, "GetFirmwareVersion"),
    call<whole_firmware>(4, "GetFirmwareVersion2"),
    kept<state, &State::lock_screen>(7, "GetLockScreenFlag", 8, "SetLockScreenFlag"),
    kept<state, &State::color_set>(23, "GetColorSetId", 24, "SetColorSetId"),
    call<item_size>(37, "GetSettingsItemValueSize"),
    call<item_value>(38, "GetSettingsItemValue"),
    call<serial_number>(68, "GetSerialNumber"),
    call<device_nickname>(77, "GetDeviceNickName"),
    fixed(79, "GetProductModel", kProductModelNx),
};

}  // namespace

void register_settings() {
    add("set", [] { return make_iface("set", typed::add_rows<kSet>); });
    add("set:sys", [] { return make_iface("set:sys", typed::add_rows<kSetSys>); });
}

void settings_reset() {
    state().color_set = 0;
    state().lock_screen = false;
}

}  // namespace nxrt::services
