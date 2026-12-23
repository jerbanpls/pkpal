// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the world-state domains (layout::kWorldDomains; modding-docs world-server/P7W-NOTES.md). One world: dex, recipes,
// habitats and homes, abilities, trainer level, the histories (S35) are one copy, the server's, streamed to every client as field
// deltas (layout::kSharedRegions). This names them for the logs and hashes each, so a server log and a client log show which domain
// changed and whether a client holds the server's copy (the same digest after the deltas are in), and a restart that its world kept it.
//   Ticker   one digest line per side: at the first call with a save root, then at most every kTickSeconds when any domain changed
//            (only the changed ones), and on demand (`why`).
// Game thread only (reads the save root).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nxrt::games::pkp::world::domains {

inline constexpr double kTickSeconds = 30.0;

// The domain holding save root + `at`, or null.
const char* name_at(uint32_t at);
// Save root + `at` is a player's own byte (the camera), never the world's.
bool client_own(uint32_t at);
// FNV-1a step over the world bytes at save root + [at, at + n) (`p` points at them), the client_own() bytes left out. The shared-regions
// digest of the server's shadow and of a client's live regions both use it, so neither hashes a player's own camera (#1275 resync loop).
uint64_t hash_world(uint64_t h, uint32_t at, const uint8_t* p, size_t n);
// dst <- src for the world bytes at save root + [at, at + n): the client_own() bytes stay as they are. Returns the bytes that changed.
size_t copy_world(uint8_t* dst, const uint8_t* src, uint32_t at, size_t n);
// Hash of each domain (layout::kWorldDomains order) in the save tree at `root`.
std::vector<uint64_t> digests(uint64_t root);

class Ticker {
public:
    explicit Ticker(const char* side) : side_(side) {}
    // Logs when due (or `why` is set: always, every domain); `root` 0 does nothing.
    void tick(uint64_t root, double now_s, const char* why = nullptr);
    void reset() { last_.clear(); }

private:
    const char* side_;
    std::vector<uint64_t> last_;
    double last_s_ = 0;
};

}  // namespace nxrt::games::pkp::world::domains
