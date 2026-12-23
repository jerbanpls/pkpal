// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the area move on the server's own game (modding-docs world-server/P7-NOTES.md, re/R11-AREAS.md 8.3). D2: the whole
// server is in one area, so the server's game moves only when the players agreed (the vote, pkp_world_server_travel.cpp):
//   funnel   entry hooks on both filers (kMoveByStage, kMoveByIndex) refuse every filing but our own replay (trip::file). A filing of
//            the server's own game (a story script, an event) becomes a travel request (reason Story) for the vote; Dream Island's
//            filers (by return address) and Cloud Island (stage 0x11) are refused for good (owner O2), logged.
//   move     begin() hands the agreed move to the game thread, which files it once the stage is up and the trip record idle (at most
//            kFileWaitSeconds), then waits for the stage to go down and come up again (at most kMoveSeconds) and kSettleSeconds more
//            (the bodies are made again in that time), and reports the arrival: the stage and where the server's own player (PM slot
//            0, the stage start's spawn) stands, around which the players are placed. Every wait's end is reported (ok or why not).
// install / game_frame and the hooks on the game thread; begin / take_* on the main thread.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_dream.h"
#include "world/shared/pkp_world_trip.h"

struct Ctx;

namespace nxrt::games::pkp {
class HookSet;
}

namespace nxrt::games::pkp::world::server::travel {

inline constexpr double kFileWaitSeconds = 30.0;   // begin -> filed: the stage up and the trip record idle
inline constexpr double kMoveSeconds = 300.0;      // filed -> the new stage up (a first visit builds the area: longer)
inline constexpr double kSettleSeconds = 3.0;      // the new stage up -> arrived (the bodies' settle is 2 s)
inline constexpr double kAskAgainSeconds = 10.0;   // the same story filing is not turned into a request again this soon

struct Request {
    trip::Move move;
    proto::TravelReason reason = proto::TravelReason::Story;
    dream::State dream;
    std::string why;
};
struct Result {
    uint32_t id = 0;
    bool ok = false;
    std::string why;     // !ok
    int stage = -1;      // the stage the server is in now
    float at[3] = {};    // the server's own player there (ok)
    float heading = 0;
    double move_s = 0;   // filed -> arrived
};

void install(HookSet& hooks, uint64_t base);
void stop();
// Main thread: filings of the server's own game turned into requests since the last call.
std::vector<Request> take_requests();
// Main thread: make the agreed move `id`. map: a map departure (by stage): w2 is the departure callback's (trip::map_flag), on the game thread.
// reason + requester + dream_state: H8 Dream Island enter/leave (DreamEnter replays 0x9a50ac; DreamLeave clears island phases and moves back).
void begin(uint32_t id, const trip::Move& m, bool map, proto::TravelReason reason = proto::TravelReason::Map,
           uint8_t requester = proto::kTravelByServer, const dream::State& dream_state = {});
bool busy();   // begun and not reported yet
// Main thread: the move's end since the last call.
bool take_result(Result* out);
void game_frame(::Ctx* c, bool stage_up);

}  // namespace nxrt::games::pkp::world::server::travel
