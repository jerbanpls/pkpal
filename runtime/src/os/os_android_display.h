// SPDX-License-Identifier: GPL-3.0-or-later
// os_android_display.h: the refresh rate the phone's screen runs at now, for the frame rate counter ([fps] detail 2, Full).
//
// refresh_hz(): Display.getRefreshRate() of the activity's display (Context.getDisplay, API 30) through JNI: the mode the system picked
// after the game's frame rate vote (platform::set_frame_rate), battery saver and the player's peak rate. On an adaptive refresh display
// (platform::display_adaptive_refresh) the panel may run below it frame by frame; Android does not report that. A few JNI calls: call
// it about once a second. 0 when unknown. Off Android it is 0 (desktops read SDL's desktop mode, platform::display_current_hz).
#pragma once

namespace nxrt::os::display {

#if defined(__ANDROID__)
float refresh_hz();
#else
inline float refresh_hz() { return 0.f; }
#endif

}  // namespace nxrt::os::display
