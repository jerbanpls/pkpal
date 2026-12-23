// SPDX-License-Identifier: GPL-3.0-or-later
// World server: a talk's texts resolved for its causer (modding-docs world-server/P5-NOTES.md P5b). A message's text holds tags the
// game resolves when it draws the text (`<pname...>`, `<nnowpairpk;0>`, quantities, items, ...), from the state of the window slot that
// shows it. A client shows the server's message on its own screen with its own state, so those came out empty or wrong there (P5a: the
// pair partner in "Spending time with ... is always fun"). Here every text a talk's window shows is looked up (layout::kTextLookup) and
// expanded (layout::kTextExpand) by the game itself for the talk's lane, inside the causer's acting scope (its body in the lane's PM
// slot), with every player-name tag (`<pname;N>`) given the causer's join name first (the game's resolver reads the window slot's
// player, which on a server is nobody's for lane 1: the guest name). The pair goes to
// the client (proto::TextPair), whose own expansion of the same raw text is replaced by the server's (pkp_world_talk_text.h on the
// client). Game thread only (inside the window hooks).
#pragma once
#include <cstdint>
#include <string>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::talk_text {

// The text of the text ref at `ref` (u32 kind, u16 id, args pointer + 0x10, count + 0x18) for window slot `lane` (0 or 1) and the causer
// `causer_name` (empty: the name tags stay the game's). False with *why when the game has no text for it; when true, *why says how
// many name tags got the causer's name (empty: none).
bool resolve(::Ctx* c, uint64_t base, unsigned lane, uint64_t ref, const std::string& causer_name, proto::TextPair* out, std::string* why);

}  // namespace nxrt::games::pkp::world::server::talk_text
