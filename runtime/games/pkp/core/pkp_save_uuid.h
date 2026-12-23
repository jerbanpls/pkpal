// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: repair of the shared player UUID (pkp_save_uuid.cpp, [pkp] uuid_repair).
// Every save is given a player UUID at new game (main 0x5aef60, nn::util::GenerateUuid at 0x5af08c), and Link Play's host refuses a
// visitor with its own UUID (0x5463c0, error 9005). Until GetInfo RandomEntropy came from the OS (src/kernel/svc_info.cpp) it was one
// fixed value, so every save made with this runtime got the same UUID, b9ae85ed-20e7-4f6b-89a1-9f30fcf9f0f9, and no two players could
// visit each other. At start, before the game reads its save, a save with that UUID gets a fresh random one in every place it is stored:
// the owner stamps in CMNDAT (G00 and its backup B00; zlib from 0x130, end offset at +0x10) and the plain copy in S00/SYDAT. STGDAT has
// none. A copy of the account folder is kept first, in <save dir>/uuid-backup/<time>/.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

// Runs once per process; does nothing when [pkp] uuid_repair = false, without a save, or when the save has another UUID. Logged.
void save_uuid_repair();
// The save's player identity from S00/SYDAT.BIN on disk: m_UserID (16 bytes at file 0x61, the same in SYDAT versions 9, 0x70 and
// 0x13b: modding-docs coop-save/IDENTITY-RE.md) as 32 lowercase hex digits, and m_UserName (0x21 bytes at file 0x40, NUL-ended).
// False with *why when there is no SYDAT, it is too short, or the UUID is all zero.
bool save_identity(std::string* uuid_hex, std::string* name, std::string* why);
// The player's look from G00/CMNDAT.BIN (or look-source/CMNDAT.BIN) on disk: m_CharacterCreate[0], as this game
// version's look record (layout::kLookBytes). Reads saves of 2.0.1a and 3.0.0. False with *why when there is no CMNDAT or no look.
bool save_look(std::vector<uint8_t>* look, std::string* why);
// The player's in-game character name from G00/CMNDAT.BIN (or look-source/CMNDAT.BIN): m_PlayerName (0x19 B UTF-8 per language).
// False with *why when there is no CMNDAT or every language slot is empty.
bool save_character_name(std::string* name, std::string* why);
// The registry's first feature: its install runs the repair, before the game is loaded (so before it reads its save).
extern const Feature kSaveUuidFeature;

}  // namespace nxrt::games::pkp
