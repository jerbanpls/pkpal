// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: a loopback JSON-RPC server (127.0.0.1, [test] bridge_port / NXRT_TEST_BRIDGE_PORT; 0 = off) shared across solo pkp.exe,
// recompia-world, and recompia-server. Only built with NXRT_TESTTOOLS (never shipped to players).
#pragma once
#include <cstdint>
#include <string>

#include "core/pkp_feature.h"

struct Ctx;

namespace nxrt::games::pkp {

namespace test_bridge {

struct Role {
    const char* name = "solo";
    bool has_renderer = true;
    bool allow_world_mut = true;   // true on solo & world_server; false on world_client (write-wall/logic-wall)
    bool (*status)(::Ctx* c, uint64_t base, uint64_t frame, std::string* out_json) = nullptr;
    bool (*stores)(::Ctx* c, uint64_t base, std::string* out_json) = nullptr;
    bool (*wall_violations)(std::string* out_json) = nullptr;
    bool (*extra_ui_screen)(std::string* out_json) = nullptr;
    bool (*extra_talk)(std::string* out_json) = nullptr;
    bool (*extra_target)(std::string* out_json) = nullptr;
    bool (*server_tp)(unsigned slot, const float pos[3], float yaw, std::string* out_msg) = nullptr;
    bool (*server_weather)(unsigned id, bool lock, std::string* out_msg) = nullptr;
    bool (*server_give)(unsigned slot, uint32_t item, uint8_t count, std::string* out_msg) = nullptr;
    void (*on_logic_violation)(const char* detail, uint64_t fn_rel) = nullptr;
};

void set_role(const Role& role);

}  // namespace test_bridge

extern const Feature kTestBridgeFeature;

}  // namespace nxrt::games::pkp
