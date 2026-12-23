// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// ldn:u types shared by the ldn backends. Results, enumerations and structures are the console's (switchbrew "LDN services"): the game and the
// consoles on the home network read these bytes as they are.
#pragma once
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "nxrt/ipc.h"
#include "nxrt/services.h"

namespace nxrt::services::ldn_impl {

// ---- results ------------------------------------------------------------------------------------------------------------
constexpr uint32_t kDeviceNotAvailable = res(203, 16);
constexpr uint32_t kInvalidState = res(203, 32);
constexpr uint32_t kNodeNotFound = res(203, 48);
constexpr uint32_t kConnectFailure = res(203, 64);
constexpr uint32_t kConnectNotFound = res(203, 65);
constexpr uint32_t kConnectTimeout = res(203, 66);
constexpr uint32_t kConnectRejected = res(203, 67);
constexpr uint32_t kInvalidArgument = res(203, 96);
constexpr uint32_t kVersionTooLow = res(203, 113);
constexpr uint32_t kVersionTooHigh = res(203, 114);
constexpr uint32_t kTooManyPlayers = res(203, 144);

// ---- enumerations -------------------------------------------------------------------------------------------------------
enum State : uint32_t {
    kNone = 0,
    kInitialized = 1,
    kAccessPoint = 2,
    kAccessPointCreated = 3,
    kStation = 4,
    kStationConnected = 5,
};
enum Reason : int16_t {   // of a disconnect; 2 is a disconnect by the system, which no backend reports
    kReasonNone = 0,
    kDisconnectedByUser = 1,
    kDestroyedByUser = 3,
    kDestroyedBySystem = 4,
    kRejected = 5,
    kSignalLost = 6,
};
enum NodeChange : uint8_t {   // bits
    kNodeConnect = 1,
    kNodeDisconnect = 2,
};
enum FilterFlag : uint32_t {   // bits: which members of a ScanFilter count
    kFilterLocalCommunicationId = 0x01,
    kFilterSessionId = 0x02,
    kFilterNetworkType = 0x04,
    kFilterBssid = 0x08,
    kFilterSsid = 0x10,
    kFilterSceneId = 0x20,
};

// ---- structures ---------------------------------------------------------------------------------------------------------
struct IntentId {
    uint64_t local_comm_id;
    uint8_t reserved_8[2];
    uint16_t scene_id;
    uint8_t reserved_c[4];
};
struct NetworkId {
    IntentId intent;
    uint8_t session_id[16];
};
struct Ssid {
    uint8_t length;
    char raw[33];   // with the final zero
};
struct CommonNetworkInfo {
    uint8_t bssid[6];
    Ssid ssid;
    int16_t channel;
    int8_t link_level;
    uint8_t network_type;
    uint32_t reserved_2c;
};
struct NodeInfo {
    uint32_t ipv4;
    uint8_t mac[6];
    int8_t node_id;
    uint8_t is_connected;
    char user_name[33];   // with the final zero
    uint8_t platform;     // 0: Switch, 1: Switch 2
    int16_t local_comm_version;
    uint8_t reserved_30[16];
};
struct LdnNetworkInfo {
    uint8_t security_parameter[16];
    uint16_t security_mode;
    uint8_t station_accept_policy;
    uint8_t version;
    uint8_t reserved_14[2];
    uint8_t node_count_max;
    uint8_t node_count;
    NodeInfo nodes[8];
    uint8_t reserved_218[2];
    uint16_t advertise_data_size;
    uint8_t advertise_data[384];
    uint8_t reserved_39c[0x8C];
    uint64_t authentication_id;
};
struct NetworkInfo {
    NetworkId id;
    CommonNetworkInfo common;
    LdnNetworkInfo ldn;
};
struct NodeLatestUpdate {
    uint8_t state_change;   // NodeChange bits
    uint8_t reserved_1[7];
};
struct ScanFilter {
    NetworkId id;
    uint32_t network_type;
    uint8_t bssid[6];
    Ssid ssid;
    uint8_t reserved_4c[16];
    uint32_t flag;   // FilterFlag bits
};
struct NetworkConfig {
    IntentId intent;
    uint16_t channel;
    uint8_t node_count_max;
    uint8_t reserved_13;
    uint16_t local_comm_version;
    uint8_t reserved_16[10];
};
struct SecurityConfig {
    uint16_t mode;
    uint16_t passphrase_size;
    uint8_t passphrase[64];
};
struct SecurityParameter {
    uint8_t data[16];
    uint8_t session_id[16];
};
struct UserConfig {
    char user_name[33];   // with the final zero
    uint8_t reserved_21[15];
};

// Copied byte for byte: the size and the alignment, and no hidden padding (the reserved members above are all there is).
template <typename T, size_t kSize, size_t kAlign>
constexpr bool kLayout = sizeof(T) == kSize && alignof(T) == kAlign && std::is_trivially_copyable_v<T> && std::has_unique_object_representations_v<T>;
static_assert(kLayout<IntentId, 0x10, 8> && offsetof(IntentId, scene_id) == 0xA);
static_assert(kLayout<NetworkId, 0x20, 8> && offsetof(NetworkId, session_id) == 0x10);
static_assert(kLayout<Ssid, 0x22, 1> && offsetof(Ssid, raw) == 1);
static_assert(kLayout<CommonNetworkInfo, 0x30, 4> && offsetof(CommonNetworkInfo, ssid) == 6 && offsetof(CommonNetworkInfo, channel) == 0x28 &&
              offsetof(CommonNetworkInfo, link_level) == 0x2A && offsetof(CommonNetworkInfo, network_type) == 0x2B);
static_assert(kLayout<NodeInfo, 0x40, 4> && offsetof(NodeInfo, mac) == 4 && offsetof(NodeInfo, node_id) == 0xA &&
              offsetof(NodeInfo, is_connected) == 0xB && offsetof(NodeInfo, user_name) == 0xC && offsetof(NodeInfo, platform) == 0x2D &&
              offsetof(NodeInfo, local_comm_version) == 0x2E);
static_assert(kLayout<LdnNetworkInfo, 0x430, 8> && offsetof(LdnNetworkInfo, security_mode) == 0x10 &&
              offsetof(LdnNetworkInfo, station_accept_policy) == 0x12 && offsetof(LdnNetworkInfo, version) == 0x13 &&
              offsetof(LdnNetworkInfo, node_count_max) == 0x16 && offsetof(LdnNetworkInfo, node_count) == 0x17 &&
              offsetof(LdnNetworkInfo, nodes) == 0x18 && offsetof(LdnNetworkInfo, advertise_data_size) == 0x21A &&
              offsetof(LdnNetworkInfo, advertise_data) == 0x21C && offsetof(LdnNetworkInfo, authentication_id) == 0x428);
static_assert(kLayout<NetworkInfo, 0x480, 8> && offsetof(NetworkInfo, common) == 0x20 && offsetof(NetworkInfo, ldn) == 0x50);
static_assert(kLayout<NodeLatestUpdate, 8, 1>);
static_assert(kLayout<ScanFilter, 0x60, 8> && offsetof(ScanFilter, network_type) == 0x20 && offsetof(ScanFilter, bssid) == 0x24 &&
              offsetof(ScanFilter, ssid) == 0x2A && offsetof(ScanFilter, flag) == 0x5C);
static_assert(kLayout<NetworkConfig, 0x20, 8> && offsetof(NetworkConfig, channel) == 0x10 && offsetof(NetworkConfig, node_count_max) == 0x12 &&
              offsetof(NetworkConfig, local_comm_version) == 0x14);
static_assert(kLayout<SecurityConfig, 0x44, 2> && offsetof(SecurityConfig, passphrase_size) == 2 && offsetof(SecurityConfig, passphrase) == 4);
static_assert(kLayout<SecurityParameter, 0x20, 1> && offsetof(SecurityParameter, session_id) == 0x10);
static_assert(kLayout<UserConfig, 0x30, 1>);

// ---- raw arguments ------------------------------------------------------------------------------------------------------
// Where the values of a command lie: one after the other, each on its own alignment. SecurityConfig is always the first, at 0.
template <typename Before, typename T>
constexpr size_t arg_after(size_t before) {
    return (before + sizeof(Before) + alignof(T) - 1) / alignof(T) * alignof(T);
}
// CreateNetwork: SecurityConfig, UserConfig, NetworkConfig
constexpr size_t kCreateUser = arg_after<SecurityConfig, UserConfig>(0);
constexpr size_t kCreateNetCfg = arg_after<UserConfig, NetworkConfig>(kCreateUser);
// CreateNetworkPrivate: SecurityConfig, SecurityParameter, UserConfig, NetworkConfig
constexpr size_t kCreatePrivUser = arg_after<SecurityParameter, UserConfig>(arg_after<SecurityConfig, SecurityParameter>(0));
constexpr size_t kCreatePrivNetCfg = arg_after<UserConfig, NetworkConfig>(kCreatePrivUser);
// Connect: SecurityConfig, UserConfig, version (s32), connect option (u32)
constexpr size_t kConnectUser = arg_after<SecurityConfig, UserConfig>(0);
constexpr size_t kConnectVersion = arg_after<UserConfig, int32_t>(kConnectUser);
// ConnectPrivate: SecurityConfig, SecurityParameter, UserConfig, version, connect option, NetworkConfig
constexpr size_t kConnPrivSecParam = arg_after<SecurityConfig, SecurityParameter>(0);
constexpr size_t kConnPrivUser = arg_after<SecurityParameter, UserConfig>(kConnPrivSecParam);
constexpr size_t kConnPrivVersion = arg_after<UserConfig, int32_t>(kConnPrivUser);
constexpr size_t kConnPrivNetCfg = arg_after<uint32_t, NetworkConfig>(arg_after<int32_t, uint32_t>(kConnPrivVersion));

constexpr uint32_t kSubnetMask = 0xFFFFFF00;   // 255.255.255.0

// ---- ours ---------------------------------------------------------------------------------------------------------------
// The first 4 bytes of a Link Play SessionId (ldn_linkplay.h SessionRef): a protocol tag from the relay's first version, the same for every
// game and fixed (older builds read it to map a scanned network back to its room).
constexpr uint8_t kSessionTag[4] = {'p', 'k', 'p', 'R'};
// Connect waits this long for the room state that lists the new node (the relay sends ROOM_STATE right behind JOINED); the lobby's own
// request timeout is 5 s too (vnet::RelayOptions::timeout_ms).
constexpr int kRoomStateWaitMs = 5000;
// Host: how long a new player's first datagrams wait for the game to read a NetworkInfo that lists it (vnet::HoldLink). The game's session
// layer drops a sender it has not read about, and the first datagram is the request to join, so letting it go too early costs the join; the
// game reads the table about once a frame, and a frame while loading can take hundreds of milliseconds. It must stay well under the lobby's
// 5 s request limit. The number is an estimate: measure the time from the join to the read on the slowest phone and take twice the longest.
constexpr int kHoldMs = 500;
// At most this many datagrams wait, of all new players together.
constexpr size_t kHoldCap = 32;

// The value at byte `offset` of the request's raw arguments (Request::arg: zeros when it does not fit).
template <typename T>
T arg_at(const ipc::Incoming& req, size_t offset) {
    return req.read<T>(offset);
}

}  // namespace nxrt::services::ldn_impl
