// SPDX-License-Identifier: GPL-3.0-or-later
// Test bridge probes & deterministic test-setup controls shared across solo pkp.exe, recompia-world, and recompia-server.
// Built only with NXRT_TESTTOOLS (never shipped to players).
#pragma once
#include <cstdint>
#include <string>

#include "core/pkp_hook_set.h"

struct Ctx;

namespace nxrt::games::pkp::test_bridge {

struct Role;

// JSON formatting & one-line JSON field parsing helpers shared with pkp_test_bridge.cpp.
std::string jstr(const std::string& s);
std::string jnum(double v);
const char* b2s(bool v);
std::string field_raw(const std::string& line, const char* key);
bool field_double(const std::string& line, const char* key, double* out);
bool field_int(const std::string& line, const char* key, int64_t* out);
bool field_bool(const std::string& line, const char* key, bool* out);

void probes_install(HookSet& hooks, uint64_t base, bool allow_world_mut);
void probes_remove();
void probes_game_frame(::Ctx* c, uint64_t base);

bool stage_is_up(uint64_t base);
uint8_t current_area(uint64_t base);
bool title_name_missing(::Ctx* c, uint64_t base);

// Handles pos, bag, ui.screen, talk.text, npcs, target, ability, r_digest, wall.violations, tp, time.freeze, weather, npc.hold.
// Returns true if the method was recognized (*ok_out says whether it succeeded, *reply_out holds result JSON or error string).
bool dispatch_probe(::Ctx* c, uint64_t base, const Role& role, const std::string& method, const std::string& line, bool* ok_out,
                    std::string* reply_out);

}  // namespace nxrt::games::pkp::test_bridge
