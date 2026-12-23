// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the world's cells as server and client use them (modding-docs world-server/gate0 G0.4, P4-NOTES.md P4b). A cell is
// 3 bytes: u16 (low 11 bits the block id, the bits above the "upper" bits such as water) and byte 2 (the part layer). Reads need no
// call. The server writes a cell out with the game's own cell serializer (layout::kCellSerialize: block, upper bits and the placed part
// anchored at the cell) and a client applies those bytes with the game's own cell apply (layout::kCellApply), which compares with the
// live cell and changes only a difference (block set, part added, removed or turned), as a Link Play member applies its host's cells.
// Game thread only (both call the guest).
#pragma once
#include <cstdint>
#include <vector>

struct Ctx;

namespace nxrt::games::pkp::world::cells {

inline constexpr int kMaxXZ = 2047, kMaxY = 127;
inline constexpr uint8_t kFlagRecord = 1;        // the serializer's record of the cell (block + anchored part)
inline constexpr size_t kMaxBytes = 0x40;        // what one cell's serialized flags 0..2 can take (0x1c + 3 + 4)

uint64_t world(uint64_t base);                              // the world, 0 before the game made it
uint64_t addr(uint64_t w, int x, int y, int z);             // the cell's 3 bytes, 0 outside the map or in an unloaded chunk
bool read(uint64_t w, int x, int y, int z, uint16_t* cell, uint8_t* b2);
// The cell's bytes for `flags` as the game's serializer writes them. False outside the map or in an unloaded chunk.
bool serialize(::Ctx* c, uint64_t base, uint32_t word, uint8_t flags, std::vector<uint8_t>* out);
// Those bytes applied through the game's cell apply. False when the cell is not loaded; *after the cell's u16 afterwards.
bool apply(::Ctx* c, uint64_t base, uint32_t word, uint8_t flags, const std::vector<uint8_t>& bytes, uint16_t* after);

// H13: shared loaded-chunk discovery and 64-bit word FNV-1a chunk hashing (used by server and client digest passes).
void loaded_chunks(uint64_t w, std::vector<uint16_t>* out);
bool hash_chunk(uint64_t w, uint16_t chunk, uint64_t* out_hash);

}  // namespace nxrt::games::pkp::world::cells
