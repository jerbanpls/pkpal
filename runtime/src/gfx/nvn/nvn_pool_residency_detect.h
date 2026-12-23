// SPDX-License-Identifier: GPL-3.0-or-later
// Pool residency detector (nvn_pool_residency_detect.cpp): decides, for [nvn] pool_residency = auto, whether this machine is better off
// with the residency (nvn_pool_residency.h), so players who never open the launcher's settings get it.
//   1. hardware gate, once at start: a discrete GPU without resizable BAR, at most 8 GiB of video memory, sparse buffers, the copies on, no
//      gpu_split, not a phone or a Mac. Anything else: "not eligible: <why>" and nothing more runs (the residency stays off).
//   2. evidence gate, during play (the residency off): over at least 3 minutes of in-world periods with free frames, added up across
//      sessions, GPU-bound at least half the time, a mean GPU busy time per frame that cannot hold 60 fps (kSlowGpuMs), and the draws
//      reading host memory a lot (pool reads over a tenth of the copies' eligible reads, hot pages left in host memory, or the cap used up).
//   3. the verdict goes to the state file and is applied at the NEXT start (never in the session that reached it). A verdict off is
//      judged again in the next session, from nothing.
//   4. self-check, in the sessions the verdict runs the residency: their mean in-world frame time against the verdict's baseline, added
//      up over 3 minutes of in-world play. Not at least 5% faster, a fallback (a bind failed, the device was lost) or a session that died
//      while the check ran: verdict off, remembered (a later detector revision, kRev, forgets it and judges again).
// An explicit on or off skips it all: the player's setting wins.
#pragma once

#include <cstdint>
#include <string>

namespace nxrt::nvn::be::gpu::pool_detail {

struct DetectHw {
    std::string gpu;
    bool discrete = false, rebar = false, sparse = false, copies_on = false, split = false;
    uint64_t vram = 0, bar = 0;
};

struct DetectPlan {
    bool apply = false;        // auto runs the residency this session (an earlier verdict on, the hardware gate passed)
    std::string why;           // for the residency's start line
};

// Once, when the residency is decided (setting: "auto", "on" or "off"). Logs the hardware gate, reads the state file, and registers the
// evidence gate or the self-check. Only auto can apply; the self-check then assumes the residency runs (a fallback says otherwise).
DetectPlan detect_start(const DetectHw& hw, const std::string& setting);
// The residency fell back for the session (why: a granule bind failed, the device was lost). The self-check turns the verdict off from it.
void detect_note_fallback(const char* why);

// The evidence gate or the self-check runs (the hardware gate passed under auto). The two notes below cost nothing else.
bool detect_active();
// Render thread, at each submission: whether the game is loading (replay_loading) rather than in the world.
void detect_note_submit(bool loading);
// Render thread, with the copies' summary line: binds served by the copies and read from the pools so far, hot bytes now, and granules
// or chunks released for new ones so far plus whether the last bind batch found no memory (the cap used up).
void detect_note_pool(int64_t copy_binds, int64_t pool_binds, uint64_t hot_bytes, uint64_t released, bool starved);

}  // namespace nxrt::nvn::be::gpu::pool_detail
