// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: this process's own hello fields (pkp_world_proto.h local_hello): the game layer's source hash
// ("src-" PKP_WORLD_SOURCE_HASH, identical across Windows and Linux builds of the same commit), main's NSO build id
// and the hook sites' hash. Kept apart from the codec so a tool that is not the game (world/bot/) can link the codec alone.
#include "world/proto/pkp_world_proto.h"

#include "nxrt/module.h"

#ifndef PKP_SITES_HASH
#define PKP_SITES_HASH "unknown"
#endif
#ifndef PKP_WORLD_SOURCE_HASH
#define PKP_WORLD_SOURCE_HASH "unknown"
#endif

namespace nxrt::games::pkp::world::proto {

Hello local_hello(uint64_t main_base) {
    Hello h;
    h.runtime_build = "src-" PKP_WORLD_SOURCE_HASH;
    const nxrt::Module* m = nxrt::module_at(main_base);
    h.main_build = m ? m->build_id() : std::string();
    h.sites = PKP_SITES_HASH;
    return h;
}

}  // namespace nxrt::games::pkp::world::proto
