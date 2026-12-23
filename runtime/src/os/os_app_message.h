// SPDX-License-Identifier: GPL-3.0-or-later
// os_app_message.h: a message from the runtime to the app that hosts it, and the app's messages back. On Android a message goes to the
// activity's UI thread with SDL_SendAndroidMessage (thread-safe, does not wait; GameActivity.onUnhandledMessage hands it on, e.g.
// TouchOverlay.onRuntimeMessage); the app's are taken from the activity over JNI (os_android_app_message.cpp). Desktop: nothing (no
// host app).
#pragma once

#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#endif

namespace nxrt::os::app {

inline void message(int command, int value) {
#if defined(__ANDROID__)
    SDL_SendAndroidMessage(static_cast<Uint32>(command), value);
#else
    (void)command;
    (void)value;
#endif
}

// The oldest message the app queued for the runtime (the activity's takeAppMessage), false with none or no host app. Any thread that
// may call into Java; one JNI round trip per call, so a caller polls it now and then, not every frame.
#if defined(__ANDROID__)
bool take(int* command, int* value);
#else
inline bool take(int*, int*) { return false; }
#endif

}  // namespace nxrt::os::app
