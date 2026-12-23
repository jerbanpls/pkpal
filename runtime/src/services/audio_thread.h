// SPDX-License-Identifier: GPL-3.0-or-later
// Scheduling for the thread that plays the game's sound. It has to deliver on time while the game's render and loading threads keep every
// core busy; a late block is a click on the sound card. On Windows it joins the Multimedia Class Scheduler Service task "Pro Audio" and
// the system timer runs at 1 ms, so its sleeps are not rounded up to 15 ms; elsewhere src/os/compat answers for both.
#pragma once
#include <windows.h>
#include <avrt.h>
#include <mmsystem.h>

#include <atomic>

#pragma comment(lib, "avrt.lib")
#pragma comment(lib, "winmm.lib")

namespace nxrt::audio {

// Call at the top of an audio thread. The handle is released when the thread ends (the OS drops the registration then).
inline void BoostAudioThread() {
    DWORD task = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    if (mm != nullptr) {
        AvSetMmThreadPriority(mm, AVRT_PRIORITY_HIGH);
    } else {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    }
}

// Holds the 1 ms timer resolution for as long as any user is there (reference counted).
class TimerResolutionScope {
  public:
    static void Acquire() {
        if (_count.fetch_add(1) == 0) {
            timeBeginPeriod(1);
        }
    }
    static void Release() {
        if (_count.fetch_sub(1) == 1) {
            timeEndPeriod(1);
        }
    }

  private:
    static inline std::atomic<int> _count{0};
};

}  // namespace nxrt::audio
