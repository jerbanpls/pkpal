// SPDX-License-Identifier: GPL-3.0-or-later
// Phone CPU placement (src/os/os_android_perfhint.cpp). The guest's core pinning does nothing on Android (SetThreadAffinityMask is a
// no-op there), so the game's busy threads float over all cores and the scheduler, seeing each of them at 20-40 % load, keeps them on the
// little cores and the clocks low while the frame waits on them. [sched] phone_hint (default on) gives them an Android performance hint
// session (ADPF, API 33+), told the frame target and each frame's real interval, so the platform raises their clocks and core class only
// as far as the frame needs, and keeps the threads off the little cores where the phone has at least six faster ones. Off Android this does
// nothing.
#pragma once

#include <cstdint>

namespace nxrt::perfhint {

// What the frame's work was, measured by the runtime: the CPU time of its busiest thread (the game's or the render thread's, they run side by
// side; waits excluded), the GPU time (the back end's timestamps, 0 where none) and whether the GPU, not the CPU, held the frame up. On
// Android 15 (API 35) the session is told these separately (APerformanceHint_reportActualWorkDuration2), and a GPU-bound frame is reported
// by its CPU time, so the platform does not raise CPU clocks for a frame the GPU holds up; before that, or when [sched] phone_hint is off,
// the whole interval is reported as before. [sched] phone_power_hint (default on): the session is told to prefer power efficiency while the
// phone is warm (thermal status light or worse) or the frames are GPU-bound (APerformanceHint_setPreferPowerEfficiency, API 35).
struct FrameWork {
    uint64_t cpu_ns = 0, gpu_ns = 0;
    bool gpu_bound = false;
};

#if defined(__ANDROID__)
void frame(uint64_t interval_ns, const FrameWork& work);   // once per presented frame, from the presenting thread (starts the monitor on the first call)
void set_target_fps(double fps);    // the frame rate the session's target time follows (the frame cap; 0 = a display-paced 60); any thread
void note_gpu_frame_us(uint32_t us);   // the back end: the GPU time of the last frame whose submissions all finished (any thread)
uint64_t gpu_frame_ns();            // ... the latest one given, 0 when none
#else
inline void frame(uint64_t, const FrameWork&) {}
inline void set_target_fps(double) {}
inline void note_gpu_frame_us(uint32_t) {}
inline uint64_t gpu_frame_ns() { return 0; }
#endif

}  // namespace nxrt::perfhint
