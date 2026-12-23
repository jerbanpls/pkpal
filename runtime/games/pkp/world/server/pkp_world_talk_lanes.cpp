// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the lane-image swap (pkp_world_talk_lanes.h).
#include "world/server/pkp_world_talk_lanes.h"

#include <array>
#include <cstring>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::talk_lanes {
namespace {

namespace L = layout;
static_assert(proto::kRunnerImage == L::kRunnerSize, "the image is one runner");

struct Image {
    bool valid = false;
    std::vector<uint8_t> runner, queue;
    uint8_t byte = 0;
    uint32_t mode = 0;
};

uint64_t g_base = 0;
Image g_idle;
std::array<Image, kImages> g_images;
int g_loaded = kLoadedNone;   // what lane 1 holds (loaded())

struct Where {
    uint64_t runner = 0, queue = 0, byte = 0, mode = 0;
    bool ok() const { return runner && queue && byte; }
};
Where where() {
    Where w;
    const uint64_t er = guest::deref(g_base + L::kEventRunners), q = guest::deref(g_base + L::kEventQueue);
    if (!guest::ok(er, 2 * L::kRunnerSize + 0x30) || !guest::ok(q, 2 * L::kQueueSlot)) return w;
    w.runner = er + L::kRunnerSize;
    w.queue = q + L::kQueueSlot;
    w.byte = er + L::kLaneImageByte;
    const uint64_t m = guest::deref(g_base + L::kEventModeWord);
    w.mode = guest::ok(m + L::kEventModeLane1, 4) ? m + L::kEventModeLane1 : 0;
    return w;
}

bool put(const Image& im) {
    const Where w = where();
    if (!w.ok() || !im.valid) return false;
    std::memcpy(reinterpret_cast<void*>(w.runner), im.runner.data(), L::kRunnerSize);
    std::memcpy(reinterpret_cast<void*>(w.queue), im.queue.data(), L::kQueueSlot);
    guest::wr<uint8_t>(w.byte, im.byte);
    if (w.mode) guest::wr<uint32_t>(w.mode, im.mode);
    return true;
}

bool get(Image& im) {
    const Where w = where();
    if (!w.ok()) return false;
    im.runner.resize(L::kRunnerSize);
    im.queue.resize(L::kQueueSlot);
    std::memcpy(im.runner.data(), reinterpret_cast<const void*>(w.runner), L::kRunnerSize);
    std::memcpy(im.queue.data(), reinterpret_cast<const void*>(w.queue), L::kQueueSlot);
    im.byte = guest::rd<uint8_t>(w.byte);
    im.mode = w.mode ? guest::rd<uint32_t>(w.mode) : 0;
    im.valid = true;
    return true;
}

}  // namespace

void start(uint64_t base) { g_base = base; }

void stop() {
    g_base = 0;
    g_idle = Image{};
    for (Image& im : g_images) im = Image{};
    g_loaded = kLoadedNone;
}

bool take_idle(std::string* why) {
    if (g_idle.valid) return true;
    const Where w = where();
    if (!w.ok()) {
        *why = "the event lanes are not up";
        return false;
    }
    const uint32_t now = guest::rd<uint32_t>(w.runner + L::kRunnerNow), next = guest::rd<uint32_t>(w.runner + L::kRunnerNext);
    const uint32_t pending = guest::rd<uint32_t>(w.queue + L::kQueuePending);
    if (now < 9 || next < 9 || pending) {
        *why = "lane 1 is busy (state " + std::to_string(now) + ", asked " + std::to_string(next) + ", " + std::to_string(pending) + " pending)";
        return false;
    }
    return get(g_idle);
}

bool have_idle() { return g_idle.valid; }
bool load_idle() {
    if (!put(g_idle)) return false;
    g_loaded = kLoadedIdle;
    return true;
}
bool load(unsigned i) {
    if (i >= kImages || !put(g_images[i])) return false;
    g_loaded = static_cast<int>(i);
    return true;
}
bool save(unsigned i) { return i < kImages && get(g_images[i]); }

void forget(unsigned i) {
    if (i >= kImages) return;
    g_images[i] = Image{};
    if (g_loaded == static_cast<int>(i)) g_loaded = kLoadedStale;
}

int loaded() { return g_loaded; }

const char* loaded_name() {
    static const char* const kNames[] = {"talk image 0", "talk image 1", "talk image 2"};
    static_assert(sizeof kNames / sizeof kNames[0] == kImages, "one name per image");
    if (g_loaded >= 0 && g_loaded < static_cast<int>(kImages)) return kNames[g_loaded];
    return g_loaded == kLoadedIdle ? "the idle image" : g_loaded == kLoadedStale ? "a STALE image (its talk ended; nothing ticks it)" : "no image of ours yet";
}

}  // namespace nxrt::games::pkp::world::server::talk_lanes
