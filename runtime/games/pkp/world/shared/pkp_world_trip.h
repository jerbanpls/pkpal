// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the game's area move (trip) as server and client both make it (modding-docs world-server/re/R11-AREAS.md,
// P7-NOTES.md). A move is filed with one of the two filers on the trip record (GM + layout::kTripRecord): by stage 0xbd5a0(rec, stage,
// w2, w3, w4, w5) or by destination index 0xbda20(rec, index, w2). They refuse silently unless the record is idle (phase >= 5, -1 idle)
// and the stage is 1..31. The filing then runs the game's own chain: act 0xbcde0 (decides GM + kStateLoadKind from the target's visited
// bit R + kVisitedBits), the leave sequence 0x240460 (event, fades, leave save, unload of PM slots 0..3), the stage loader 0x241f00 and
// the stage start 0xb2920, which makes PM slot 0 again.
// file() makes the call with the "our own replay" mark up, so the funnel hooks of each side (server / client travel modules) let it
// through and refuse every other filing. install() adds the progress log hooks (the leave sequence's and the loader's states, the
// visited-bit writer): one line per state change, the R11-A first-visit stall's evidence.
// Game thread only (guest calls), except the plain reads.
#pragma once
#include <cstdint>
#include <string>

struct Ctx;

namespace nxrt::games::pkp {
class HookSet;
}

namespace nxrt::games::pkp::world::trip {

inline constexpr uint8_t kMaxStage = 31;
enum class Filer : uint8_t { ByStage = 1, ByIndex = 2 };

// One move as a filer takes it. ByStage: stage, w[0..3] = w2..w5. ByIndex: index, w[0] = w2 (stage = the index's stage, for logs).
struct Move {
    Filer filer = Filer::ByStage;
    uint8_t stage = 0;
    uint32_t index = 0;
    uint32_t w[4] = {};
};
std::string describe(const Move& m);

void install(HookSet& hooks, uint64_t base, const char* who);   // the progress log hooks; who: "server" / "client"
void reset();

uint64_t game_state(uint64_t base);    // GM, or 0
int stage(uint64_t base);              // the stage the game is in (GM + kStateStage), -1 before GM exists
uint32_t phase(uint64_t base);         // the trip record's phase (0xffffffff idle), 0 before GM exists
// A move may be filed now: the record is idle (phase >= kTripRecordReady; the filers' own test) and the last stage loader seen has
// finished its entry (state >= layout::kLoaderSettled; filed earlier, the loader's exit deadlocks the game thread). *why when not.
bool idle(uint64_t base, std::string* why = nullptr);
uint32_t loader_state();               // the last stage loader state seen (0xffffffff before the first)
bool visited(uint64_t base, uint8_t stage);                       // R + kVisitedBits bit of the stage
void set_visited(uint64_t base, uint8_t stage, const char* why);  // logged
// Dream Island's filers (re/R11-AREAS.md: callers with the return address in this range), refused in world mode (owner O2).
bool dream_island_caller(uint64_t base, uint64_t lr);

// The stage of a destination index (0xa3ed34), 0 for none.
uint8_t index_stage(::Ctx* c, uint64_t base, uint32_t index);
// An area gate trigger's destination (the door 0x724680 finds, its gate id, 0x7cc01c, 0xa3ed34): the stage, 0 for none, *index set.
uint8_t gate_stage(::Ctx* c, uint64_t base, uint64_t trigger, uint32_t* index);
// The w2 the map departure's callback (0x4b1b34) passes for `stage`: 0, but for Palette Town (12) the save flag bit when 0xa40bc() says so.
uint32_t map_flag(::Ctx* c, uint64_t base, uint8_t stage);

// Files the move now (the record must be idle). True when the record left idle (the game took it); false with *why.
bool file(::Ctx* c, uint64_t base, const Move& m, std::string* why);
// True while file() is inside its filer call: the funnel hooks pass that one call.
bool replaying();

}  // namespace nxrt::games::pkp::world::trip
