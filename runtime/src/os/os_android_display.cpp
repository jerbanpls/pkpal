// SPDX-License-Identifier: GPL-3.0-or-later
// os_android_display.cpp: the screen's current refresh rate through android.view.Display (os_android_display.h). The runtime's source
// glob also hands this file to desktop builds (Windows has no os_android_ filter): it compiles to nothing there.
#if defined(__ANDROID__)

#include "os_android_display.h"

#include <SDL3/SDL_system.h>   // SDL_GetAndroidJNIEnv, SDL_GetAndroidActivity: SDL owns the JVM attachment of each thread
#include <jni.h>

namespace nxrt::os::display {

// Every JNI call is checked for a pending exception before the next one (CheckJNI aborts otherwise). The caller's thread is a native
// one with no Java frame to free local references: the local frame does.
float refresh_hz() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env || env->PushLocalFrame(8) != 0) { if (env) env->ExceptionClear(); return 0.f; }
    float hz = 0.f;
    auto ok = [env] { if (!env->ExceptionCheck()) return true; env->ExceptionClear(); return false; };
    do {
        auto* act = static_cast<jobject>(SDL_GetAndroidActivity());
        if (!ok() || !act) break;
        jmethodID get = env->GetMethodID(env->GetObjectClass(act), "getDisplay", "()Landroid/view/Display;");
        if (!ok() || !get) break;
        jobject disp = env->CallObjectMethod(act, get);
        if (!ok() || !disp) break;
        jmethodID rate = env->GetMethodID(env->GetObjectClass(disp), "getRefreshRate", "()F");
        if (!ok() || !rate) break;
        const float r = env->CallFloatMethod(disp, rate);
        if (!ok()) break;
        hz = r > 0.f ? r : 0.f;
    } while (false);
    env->PopLocalFrame(nullptr);
    return hz;
}

}  // namespace nxrt::os::display

#endif  // __ANDROID__
