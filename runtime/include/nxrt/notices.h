// SPDX-License-Identifier: GPL-3.0-or-later
// Short messages over the game's picture: the overlay draws the ones that are up (overlay_hud.cpp). Each comes from a source (a game
// feature, a part of the runtime) and a newer one from the same source replaces its earlier one. Its time runs from
// the first frame that shows it, so a message posted while the game starts up is still seen. A message may carry a small picture, drawn
// left of its text. Any thread.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nxrt::notices {

// A message's picture: straight (not premultiplied) RGBA8, rows top down, at most kMaxImageSide a side (post scales a larger one down).
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
inline constexpr int kMaxImageSide = 256;   // what one message's picture may cost in video memory: 256 KiB

// rgba: w x h pixels as Image has them, copied; null for text alone. Empty text and no picture, or seconds <= 0: takes the source's message away.
void post(const std::string& source, const std::string& text, double seconds, const uint8_t* rgba = nullptr, int w = 0, int h = 0);

// Text the runtime did not write (the game's, in any language): `plain` is drawn instead when the overlay's font lacks a character of it.
void post_foreign(const std::string& source, const std::string& text, const std::string& plain, double seconds);

struct Notice {
    std::string source, text;
    std::string plain;                    // post_foreign: in place of a text the font cannot draw; empty: none
    std::shared_ptr<const Image> image;   // null: text alone. One object per post: the overlay keys its texture on it
};
// The messages to draw now, oldest first, at steady-clock time now_s (seconds); expired ones are dropped. The overlay's draw calls it.
std::vector<Notice> shown(double now_s);
bool any();   // a message is up or waiting to be shown (cheap: the overlay asks every frame)

// Android: the app's loading screen covers the first frames (os_app_phase.h), so until it goes any() says no and no message's time runs.
// Called with the game's first picture; without one the messages go on after the loading screen's own limit. Elsewhere nothing waits.
void picture_shown();

}  // namespace nxrt::notices
