// SPDX-License-Identifier: GPL-3.0-or-later
// os_android_vibrator.cpp: the device's vibration motor through android.os.Vibrator (os_android_vibrator.h). The runtime's source glob
// also hands this file to desktop builds (Windows has no os_android_ filter): it compiles to nothing there.
#if defined(__ANDROID__)

#include "os_android_vibrator.h"

#include <SDL3/SDL_system.h>   // SDL_GetAndroidJNIEnv, SDL_GetAndroidActivity: SDL owns the JVM attachment of each thread
#include <android/api-level.h>
#include <jni.h>

#include <algorithm>
#include <cmath>

#include "nxrt/log.h"

namespace nxrt::os::vibrator {
namespace {

constexpr const char* kTag = "vibrator";
constexpr jint kUsageGame = 14;            // AudioAttributes.USAGE_GAME: vibrates under the media vibration setting
constexpr jlong kRampMs = 20;              // envelope rise and fall from rest, so a start or a stop does not click
constexpr float kNoAmplitudeFloor = 0.5f;  // a motor without amplitude control plays every effect at full: weaker requests are skipped

// Everything looked up once; global refs, so they outlive the local frame of the call that made them.
struct Motor {
    bool ok = false, amplitude = false;
    jobject vib = nullptr, attrs = nullptr;
    jmethodID vibrate = nullptr, cancel = nullptr;
    jclass effect_cls = nullptr;
    jmethodID one_shot = nullptr;
    // envelope effects (API 36), present only when the motor supports them; cleared after a failed build
    jclass env_cls = nullptr;
    jmethodID env_new = nullptr, env_point = nullptr, env_freq = nullptr, env_build = nullptr;
    float min_hz = 0, max_hz = 0;
    jlong min_point_ms = 0, max_point_ms = 0;
};

// Every JNI call is checked before the next one (CheckJNI aborts on a call made with an exception pending).
bool ok(JNIEnv* env) {
    if (!env->ExceptionCheck()) return true;
    env->ExceptionClear();
    return false;
}

// The envelope part: the frequency range and the control point limits. False leaves the motor on strength-only one-shots.
bool init_envelope(JNIEnv* env, Motor& m, jclass vib_cls) {
    if (android_get_device_api_level() < 36) return false;
    jmethodID supported = env->GetMethodID(vib_cls, "areEnvelopeEffectsSupported", "()Z");
    if (!ok(env) || !supported) return false;
    const bool yes = env->CallBooleanMethod(m.vib, supported);
    if (!ok(env) || !yes) return false;
    jmethodID prof_get = env->GetMethodID(vib_cls, "getFrequencyProfile", "()Landroid/os/vibrator/VibratorFrequencyProfile;");
    if (!ok(env) || !prof_get) return false;
    jobject prof = env->CallObjectMethod(m.vib, prof_get);
    if (!ok(env) || !prof) return false;
    jclass prof_cls = env->GetObjectClass(prof);
    jmethodID fmin = env->GetMethodID(prof_cls, "getMinFrequencyHz", "()F");
    if (!ok(env) || !fmin) return false;
    jmethodID fmax = env->GetMethodID(prof_cls, "getMaxFrequencyHz", "()F");
    if (!ok(env) || !fmax) return false;
    m.min_hz = env->CallFloatMethod(prof, fmin);
    if (!ok(env)) return false;
    m.max_hz = env->CallFloatMethod(prof, fmax);
    if (!ok(env)) return false;
    jmethodID info_get = env->GetMethodID(vib_cls, "getEnvelopeEffectInfo", "()Landroid/os/vibrator/VibratorEnvelopeEffectInfo;");
    if (!ok(env) || !info_get) return false;
    jobject info = env->CallObjectMethod(m.vib, info_get);
    if (!ok(env) || !info) return false;
    jclass info_cls = env->GetObjectClass(info);
    jmethodID pmin = env->GetMethodID(info_cls, "getMinControlPointDurationMillis", "()J");
    if (!ok(env) || !pmin) return false;
    jmethodID pmax = env->GetMethodID(info_cls, "getMaxControlPointDurationMillis", "()J");
    if (!ok(env) || !pmax) return false;
    jmethodID size = env->GetMethodID(info_cls, "getMaxSize", "()I");
    if (!ok(env) || !size) return false;
    m.min_point_ms = env->CallLongMethod(info, pmin);
    if (!ok(env)) return false;
    m.max_point_ms = env->CallLongMethod(info, pmax);
    if (!ok(env)) return false;
    const jint max_size = env->CallIntMethod(info, size);
    if (!ok(env) || max_size < 3 || !(m.max_hz > m.min_hz) || m.max_point_ms < m.min_point_ms) return false;
    jclass b = env->FindClass("android/os/VibrationEffect$WaveformEnvelopeBuilder");
    if (!ok(env) || !b) return false;
    m.env_new = env->GetMethodID(b, "<init>", "()V");
    if (!ok(env) || !m.env_new) return false;
    m.env_point = env->GetMethodID(b, "addControlPoint", "(FFJ)Landroid/os/VibrationEffect$WaveformEnvelopeBuilder;");
    if (!ok(env) || !m.env_point) return false;
    m.env_freq = env->GetMethodID(b, "setInitialFrequencyHz", "(F)Landroid/os/VibrationEffect$WaveformEnvelopeBuilder;");
    if (!ok(env) || !m.env_freq) return false;
    m.env_build = env->GetMethodID(b, "build", "()Landroid/os/VibrationEffect;");
    if (!ok(env) || !m.env_build) return false;
    m.env_cls = static_cast<jclass>(env->NewGlobalRef(b));
    return m.env_cls != nullptr;
}

// AudioAttributes with USAGE_GAME for vibrate(VibrationEffect, AudioAttributes) (API 26), not VibrationAttributes (API 33): one path
// covers the minimum API 30.
jobject game_attributes(JNIEnv* env) {
    jclass bc = env->FindClass("android/media/AudioAttributes$Builder");
    if (!ok(env) || !bc) return nullptr;
    jmethodID ctor = env->GetMethodID(bc, "<init>", "()V");
    if (!ok(env) || !ctor) return nullptr;
    jmethodID usage = env->GetMethodID(bc, "setUsage", "(I)Landroid/media/AudioAttributes$Builder;");
    if (!ok(env) || !usage) return nullptr;
    jmethodID build = env->GetMethodID(bc, "build", "()Landroid/media/AudioAttributes;");
    if (!ok(env) || !build) return nullptr;
    jobject b = env->NewObject(bc, ctor);
    if (!ok(env) || !b) return nullptr;
    env->CallObjectMethod(b, usage, kUsageGame);
    if (!ok(env)) return nullptr;
    jobject attrs = env->CallObjectMethod(b, build);
    return ok(env) ? attrs : nullptr;
}

Motor init(JNIEnv* env) {
    Motor m;
    if (env->PushLocalFrame(32) != 0) { env->ExceptionClear(); return m; }
    do {
        auto* act = static_cast<jobject>(SDL_GetAndroidActivity());
        if (!ok(env) || !act) break;
        jmethodID get = env->GetMethodID(env->GetObjectClass(act), "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
        if (!ok(env) || !get) break;
        jstring name = env->NewStringUTF("vibrator");
        if (!ok(env) || !name) break;
        jobject vib = env->CallObjectMethod(act, get, name);
        if (!ok(env) || !vib) break;
        jclass vib_cls = env->GetObjectClass(vib);
        jmethodID has = env->GetMethodID(vib_cls, "hasVibrator", "()Z");
        if (!ok(env) || !has) break;
        const bool present = env->CallBooleanMethod(vib, has);
        if (!ok(env) || !present) break;
        jmethodID amp = env->GetMethodID(vib_cls, "hasAmplitudeControl", "()Z");
        if (!ok(env) || !amp) break;
        m.amplitude = env->CallBooleanMethod(vib, amp);
        if (!ok(env)) break;
        jobject attrs = game_attributes(env);
        if (!attrs) break;
        m.vibrate = env->GetMethodID(vib_cls, "vibrate", "(Landroid/os/VibrationEffect;Landroid/media/AudioAttributes;)V");
        if (!ok(env) || !m.vibrate) break;
        m.cancel = env->GetMethodID(vib_cls, "cancel", "()V");
        if (!ok(env) || !m.cancel) break;
        jclass effect = env->FindClass("android/os/VibrationEffect");
        if (!ok(env) || !effect) break;
        m.one_shot = env->GetStaticMethodID(effect, "createOneShot", "(JI)Landroid/os/VibrationEffect;");
        if (!ok(env) || !m.one_shot) break;
        m.vib = env->NewGlobalRef(vib);
        m.attrs = env->NewGlobalRef(attrs);
        m.effect_cls = static_cast<jclass>(env->NewGlobalRef(effect));
        if (!m.vib || !m.attrs || !m.effect_cls) break;
        if (!init_envelope(env, m, vib_cls)) {
            ok(env);
            m.env_cls = nullptr;
        }
        m.ok = true;
    } while (false);
    env->PopLocalFrame(nullptr);
    if (m.ok && m.env_cls)
        NXLOG_I(kTag, "device vibrator: strength and pitch, %.0f to %.0f Hz, control points %lld to %lld ms", m.min_hz, m.max_hz,
                static_cast<long long>(m.min_point_ms), static_cast<long long>(m.max_point_ms));
    else if (m.ok)
        NXLOG_I(kTag, "device vibrator: %s", m.amplitude ? "strength only" : "on/off only (strength ignored, weak rumble skipped)");
    else
        NXLOG_I(kTag, "device vibrator: none");
    return m;
}

jlong point_ms(const Motor& m, jlong want) { return std::clamp(want, m.min_point_ms, m.max_point_ms); }

// ponytail: called from the play thread only (poll_pads), so no lock; a second caller needs one around the JNI calls and motor().
Motor& motor(JNIEnv* env) {
    static Motor m = init(env);
    return m;
}

bool playing = false;   // the last call started a vibration that has not been stopped

}  // namespace

bool pitch() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return false;
    const Motor& m = motor(env);
    return m.ok && m.env_cls;
}

bool play(float strength, float freq_hz, uint32_t ms) {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return false;
    Motor& m = motor(env);
    if (!m.ok) return false;
    if (!m.amplitude && strength < kNoAmplitudeFloor) strength = 0.f;
    if (!(strength > 0.f)) {
        playing = false;
        env->CallVoidMethod(m.vib, m.cancel);
        return ok(env);
    }
    strength = std::min(strength, 1.f);
    if (env->PushLocalFrame(8) != 0) { env->ExceptionClear(); return false; }
    jobject effect = nullptr;
    if (m.env_cls && freq_hz > 0.f) {
        // rise, hold, fall. An envelope starts from rest, so a call that replaces a running one rises in the shortest step the motor
        // allows; the fall is reached only when no next call comes.
        const float f = std::clamp(freq_hz, m.min_hz, m.max_hz);
        const jlong rise = playing ? m.min_point_ms : point_ms(m, kRampMs);
        jobject b = env->NewObject(m.env_cls, m.env_new);
        bool good = ok(env) && b;
        if (good) { env->CallObjectMethod(b, m.env_freq, f); good = ok(env); }
        if (good) { env->CallObjectMethod(b, m.env_point, strength, f, rise); good = ok(env); }
        if (good) { env->CallObjectMethod(b, m.env_point, strength, f, point_ms(m, static_cast<jlong>(ms) - rise - kRampMs)); good = ok(env); }
        if (good) { env->CallObjectMethod(b, m.env_point, 0.f, f, point_ms(m, kRampMs)); good = ok(env); }
        if (good) { effect = env->CallObjectMethod(b, m.env_build); good = ok(env) && effect; }
        if (!good) {
            effect = nullptr;
            env->DeleteGlobalRef(m.env_cls);
            m.env_cls = nullptr;
            NXLOG_W(kTag, "device vibrator: envelope effect refused, strength only from now on");
        }
    }
    if (!effect) {
        const jint amp = std::clamp(static_cast<jint>(std::lround(strength * 255.f)), 1, 255);
        effect = env->CallStaticObjectMethod(m.effect_cls, m.one_shot, static_cast<jlong>(ms), amp);
        if (!ok(env)) effect = nullptr;
    }
    bool played = false;
    if (effect) {
        env->CallVoidMethod(m.vib, m.vibrate, effect, m.attrs);
        played = ok(env);
    }
    env->PopLocalFrame(nullptr);
    playing = played;
    return played;
}

}  // namespace nxrt::os::vibrator

#endif  // __ANDROID__
