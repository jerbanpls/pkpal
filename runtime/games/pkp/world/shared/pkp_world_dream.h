// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode (H8): Dream Island state and guest calls (modding-docs world-server/re/DREAM-ISLAND-WS-RE.md).
// The game keeps Dream Island's seed/theme/themed only in memory (*(GM + kDreamGenObj) + kDreamGenSeed/Theme/Themed) and its
// manager parameters only in memory (islandState = *(main + kDreamStateRoot) + kDreamStateOffset), while the return stage lives
// in CMNDAT at R + kDreamReturnStage. The server (decision of 2026-12-08) persists the memory-only state alongside
// STGDAT11.BIN in its snapshot (/G00/DREAMSTATE.BIN) and on disk (world-server/dream-state.bin) so late joins and restarts load
// the exact island with every edit intact.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Ctx;

namespace nxrt::games::pkp::world::dream {

inline constexpr const char* kSidecarPath = "/G00/DREAMSTATE.BIN";
inline constexpr const char* kDiskRelPath = "world-server/dream-state.bin";

struct State {
    uint32_t seed = 0;
    uint16_t theme = 0;
    uint8_t themed = 0;
    uint16_t param = 0;       // islandState + kDreamStateParam (from 0x9a4b28)
    float scale = 1.0f;       // islandState + kDreamStateScale (from 0x9a4b28, default 1.0)
    uint8_t return_stage = 1; // R + kDreamReturnStage (the area we left)
};

std::string describe(const State& s);

// Guest memory reads / writes (game thread or plain reads while GM exists).
bool active(uint64_t base);                   // true when on Dream Island (stage 0xc with GM + 0x10 bit 0 set, or stage 0xb)
uint64_t island_state_ptr(uint64_t base);   // *(main + kDreamStateRoot) + kDreamStateOffset, or 0
uint8_t read_return_stage(uint64_t base);   // R + kDreamReturnStage (falls back to 1 if invalid or 0xb)
void write_return_stage(uint64_t base, uint8_t stage);
bool read_memory(uint64_t base, State* out);
bool apply_memory(uint64_t base, const State& s, const char* who);
void clear_phases(uint64_t base);           // resets islandState +4 / +8 to 0 on leave

// Sidecar binary codec (24 bytes: magic "PKPD", u16 version 1, State fields).
std::vector<uint8_t> encode_sidecar(const State& s);
bool decode_sidecar(const uint8_t* data, size_t n, State* out, std::string* why = nullptr);

// Disk persistence in the server's world folder (world-server/dream-state.bin).
bool save_disk(const std::string& world_dir, const State& s);
bool load_disk(const std::string& world_dir, State* out);
void remove_disk(const std::string& world_dir);

// Pending enter state applied inside the stage loader at step entry on state 11 (after teardown, right before state 11's 0xb2748
// reads it; pkp_world_trip.cpp on_loader_step).
void set_pending_enter(const State& s);
void clear_pending_enter();
bool apply_pending_enter(uint64_t base, const char* who);

// Calls kDreamIslandEnter (0x9a50ac) with the replay flag up so our hooks let it through.
bool enter(::Ctx* c, uint64_t base, uint8_t requester, const State& s, std::string* why);
bool replaying();

}  // namespace nxrt::games::pkp::world::dream
