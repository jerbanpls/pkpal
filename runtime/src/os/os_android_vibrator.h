// SPDX-License-Identifier: GPL-3.0-or-later
// os_android_vibrator.h: the device's own vibration motor (a phone's body), for the game's rumble when no pad with motors takes it
// (play_events.cpp poll_pads).
//
// play(strength, freq_hz, ms): strength 0..1 for ms milliseconds, 0 stops. freq_hz is the pitch asked for (0: none); it is played only
// where the motor can set its frequency (Android 16 envelope effects, Vibrator.areEnvelopeEffectsSupported), clamped to the motor's
// range, else the motor plays the strength alone. A motor without amplitude control skips strengths below one half. Audio usage GAME,
// so Android's media vibration setting governs it, not touch feedback. pitch(): the motor can play freq_hz.
// Off Android both are false (desktops have no motor of their own: pads get the rumble through SDL).
#pragma once

#include <cstdint>

namespace nxrt::os::vibrator {

#if defined(__ANDROID__)
bool play(float strength, float freq_hz, uint32_t ms);
bool pitch();
#else
inline bool play(float, float, uint32_t) { return false; }
inline bool pitch() { return false; }
#endif

}  // namespace nxrt::os::vibrator
