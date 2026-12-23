// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch input: which touch mode is in force (pkp_touch_mode.cpp), decided at run time from the [pkp] touch_mode setting and
// the input devices play mode sees (play_game.h GameHost::input_devices), so a mode change needs no restart.
//   Off       no touch screen known, or the setting off: fingers are dropped, nothing of touch runs
//   Surfaces  a controller or the on-screen pad plays the world; fingers work the game's buttons, menus and HUD entries
//   Full      fingers play everything (the world's stick, camera, tap and hold gestures too)
// Setting auto is Surfaces while a pad is connected (play mode's pad count: the app's on-screen pad or a physical one), else Full;
// hybrid is always Surfaces, full always Full. The pad count falling to 0 in auto waits kPadGoneNs before the mode follows (a
// Bluetooth hiccup, or the app's pad removed just before a physical pad is added) and is dropped when a pad is back by then; every
// other change is in force in the update that sees it. Mode 2 (visuals(), an experimental mode) runs only with the setting full,
// picked by the player, and no pad counted: the Android app keeps its on-screen pad hidden and out of SDL in full alone
// (overlay/TouchOverlay.kt); auto never resolves to mode 2. Each decision is sent to the app (GameHost::app_message, what 1 = 0x8101,
// value mode | setting << 4). The app's touch menu sends the setting it picked back (GameHost::app_inbox, what 1, the Setting's index):
// saved to [pkp] touch_mode like the game's Settings row, so the mode follows live and the app hears the new setting in 0x8101.
#pragma once
#include <cstdint>

#include "play_game.h"

namespace nxrt::games::pkp::touch_mode {

enum class Mode : uint8_t { Off, Surfaces, Full };
enum class Setting : uint8_t { Auto, Hybrid, Full, Off };   // the order of [pkp] touch_mode's choices

Mode now();                  // any thread: one relaxed atomic load (Off before the first update)
bool visuals();              // any thread: setting full, now() == Full and no pad (InputDevices::pads == 0) at the last update: mode 2 runs
Setting setting();           // main thread: the setting last read
bool touch_known();          // any thread: InputDevices::touch at the last update (the Settings row's when())
uint32_t swaps();            // any thread: how many times now() changed since start, the first decision not counted
const char* name(Mode m);    // "off" "surfaces" "full"
const char* name(Setting s); // "auto" "hybrid" "full" "off" (the setting's values)
// Main thread, once a frame, first thing in the touch feature's frame. Takes the app's picked setting (polled every 250 ms), then reads
// host->input_devices() and settings::generation();
// recomputes only when one moved or a debounce is due. On a change: logs, posts the notice, sends 0x8101. True when now() changed in
// this call (never for the first decision after start).
bool update(play::GameHost* host, uint64_t now_ns);

}  // namespace nxrt::games::pkp::touch_mode
