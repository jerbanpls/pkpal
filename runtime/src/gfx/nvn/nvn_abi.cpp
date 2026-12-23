// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_abi.h"

#include <atomic>
#include <cstring>

#include "nxrt/log.h"

namespace nxrt::nvn::abi {
namespace {
std::atomic<unsigned> g_mismatches{0};

// Command recording and the small state objects it reads: called thousands of times a frame. They wait for nothing but short locks and never
// ask for their name; the game's command-memory callback, which the thunk may run after one, runs without it.
bool records_commands(const char* name) {
    for (const char* prefix : {"nvnCommandBuffer", "nvnTexturePoolRegister", "nvnBufferGet", "nvnTextureView", "nvnSampler", "nvnVertex",
                               "nvnBlend", "nvnDepthStencil", "nvnPolygon", "nvnColor", "nvnChannelMask", "nvnMultisample"})
        if (!std::strncmp(name, prefix, std::strlen(prefix))) return true;
    return false;
}
}

bool register_checked(const char* name, HleFn fn, char ret, const char* args) {
    const int idx = entry_index(name);
    if (idx < 0) {
        NXLOG_E("nvn", "implementation of %s: not an NVN entry point of the table", name);
        g_mismatches.fetch_add(1);
        return false;
    }
    const Entry& e = entry_at(static_cast<size_t>(idx));
    // the generated table was read from a header whose typedefs are wrong for these two (they return a pointer)
    const bool wrong_void = e.ret == 'v' && ret == 'p' && (!std::strcmp(name, "nvnMemoryPoolBuilderGetMemory") || !std::strcmp(name, "nvnCommandBufferGetMemoryCallbackData"));
    if (e.args[0] != '?') {
        bool ok = classes_compatible(e.ret, ret) || wrong_void;
        const char* a = e.args;
        const char* b = args;
        while (ok && (*a || *b)) {
            // the table says 'S' for a struct by value and '?' is handled above; 'p' / 'l' compare equal
            if (!*a || !*b || !classes_compatible(*a, *b)) ok = false;
            else { ++a; ++b; }
        }
        if (!ok) {
            NXLOG_E("nvn", "implementation of %s has classes %c(%s) but the table says %c(%s)", name, ret, args, e.ret, e.args);
            g_mismatches.fetch_add(1);
            return false;
        }
    }
    if (!register_impl(name, fn)) return false;
    if (records_commands(name)) hle_mark_direct(name);
    return true;
}

unsigned mismatches() { return g_mismatches.load(); }
void reset_mismatches() { g_mismatches.store(0); }

}  // namespace nxrt::nvn::abi
