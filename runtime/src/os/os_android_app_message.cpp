// SPDX-License-Identifier: GPL-3.0-or-later
// os_android_app_message.cpp: the app's messages to the runtime (os_app_message.h take). The runtime's source glob also hands this
// file to desktop builds (Windows has no os_android_ filter): it compiles to nothing there.
#if defined(__ANDROID__)

#include "os_app_message.h"

#include <SDL3/SDL_system.h>   // SDL_GetAndroidJNIEnv, SDL_GetAndroidActivity: SDL owns the JVM attachment of each thread
#include <jni.h>

#include <cstdint>

namespace nxrt::os::app {

// The activity's takeAppMessage()J: the oldest message queued by the app, command << 32 | value (value as an unsigned 32 bits), or
// -1 with none. An activity without the method (another host app) is asked once; the method id is looked up once (stable for the
// activity's class). Every JNI call is checked for a pending exception
// before the next one (CheckJNI aborts otherwise); the local frame frees the references on this native thread.
bool take(int* command, int* value) {
    static bool absent = false;
    static jmethodID get = nullptr;
    if (absent) return false;
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env || env->PushLocalFrame(4) != 0) { if (env) env->ExceptionClear(); return false; }
    jlong m = -1;
    auto ok = [env] { if (!env->ExceptionCheck()) return true; env->ExceptionClear(); return false; };
    do {
        auto* act = static_cast<jobject>(SDL_GetAndroidActivity());
        if (!ok() || !act) break;
        if (!get) {
            get = env->GetMethodID(env->GetObjectClass(act), "takeAppMessage", "()J");
            if (!ok() || !get) { get = nullptr; absent = true; break; }
        }
        const jlong r = env->CallLongMethod(act, get);
        if (ok()) m = r;
    } while (false);
    env->PopLocalFrame(nullptr);
    if (m < 0) return false;
    *command = static_cast<int>(m >> 32);
    *value = static_cast<int>(static_cast<uint32_t>(m & 0xffffffff));
    return true;
}

}  // namespace nxrt::os::app

#endif  // __ANDROID__
