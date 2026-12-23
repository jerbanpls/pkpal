// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, sessions in the story areas (seamless co-op, [pkp] coop, and Link Play with [pkp] link_interact_everywhere,
// pkp_linkplay.h): no Dream Island trip from a story area's session.
//
// The trip is the game's own group feature in Palette Town and on a Cloud Island: a poll ("<player> is going to a Dream Island"), then
// everyone who said yes moves to the island. The game never starts it from a story area online (those sessions are Spectator Mode, and
// the island code knows only the two towns as the place to come back to). With the story areas opened to a session, Drifloon's talk
// starts it there: the session is renamed to the Dream Island and gets its arrival point, but the area's terrain stays loaded. In
// seamless co-op the trip never files the move at all: the player is sent into the fog twice and back to the area (issue 1002).
//
// So while the player is online in a story area, the poll's result reads "this player stays" (the game's own path of a player who
// voted no), and a request for the island that still arrives (a visitor's build without this rule) is dropped. Palette Town and the
// Cloud Islands keep the trip.
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

// Pure: the stage is a story area (stage table type 1: stages 1-10), where a session has no Dream Island trip.
bool link_trip_blocked(uint8_t stage);
// The rule is in force here now (armed, online, a story area): the player is told (the notice) and true is returned, so a caller can
// stop the trip before its poll (pkp_coop_polls.cpp: a poll every player would vote on for a trip that cannot happen).
bool link_trip_refused_here();

extern const Feature kLinkTripsFeature;

}  // namespace nxrt::games::pkp
