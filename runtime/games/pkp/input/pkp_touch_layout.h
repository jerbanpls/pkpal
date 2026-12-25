// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: where the port's own round controls sit (pkp_touch_layout.cpp). The automatic layout for a picture shape, and the
// player's own on top of it ([pkp] touch_layout, written by the editor, input/pkp_touch_edit.h). Everything that needs a control's place
// (the drawing, the hit test, the prompt scaling, Move's pills) asks place_all, so all of them see the same circles.
#pragma once
#include <cstddef>
#include <cstdint>

namespace nxrt::games::pkp::touch_layout {

// No camera distance (right stick click) button: its "expand" arrows read as full screen; camera distance is a
// two-finger pinch (input/pkp_touch_pinch.h), the habitat area a long press of Menu (touch_controls::press).
enum class Id : uint8_t { Action, Jump, PickUp, Bag, Menu, Emote, Photo, Sprint, Move, kCount };
constexpr size_t kIds = static_cast<size_t>(Id::kCount), kButtons = static_cast<size_t>(Id::Move);   // kButtons: the round buttons (Move is the game's widget)
struct Circle { float x = 0, y = 0, r = 0; };   // picture heights: x = u * aspect, y = v; r 0 = not placed

const char* name(Id id);   // "action", "jump", ...: the logs and the setting's text

// The layout for a picture of this aspect (width / height), mm_per_height = the picture's height in mm. move_hud: the move wheel's
// centre button in canvas pixels (x0, y0, x1, y1), null when not known. Any thread.
void automatic(float aspect, float mm_per_height, const float move_hud[4], Circle out[kIds]);
void place_all(float aspect, float mm_per_height, const float move_hud[4], Circle out[kIds]);   // automatic, then the player's changes

// The frame rate counter sits in the top right corner ([fps] show, corner = top_right), where Menu would be: Menu takes the top left slot.
void counter_top_right(bool on);

// Main thread: reads [pkp] touch_layout again when the settings changed.
void frame();
uint32_t generation();   // any thread: moves with every change of the player's layout or of Menu's corner

// The editor's writes (main thread). put: button id at x, y with size factor `scale` of its automatic size, as near as the picture and the
// least size allow. scale_of: the factor in force. clear: every button of this picture's shape back to its automatic place. save: to the ini.
void put(Id id, float aspect, float mm_per_height, const float move_hud[4], float x, float y, float scale);
float scale_of(Id id, float aspect);
void clear(float aspect);
void save();

}  // namespace nxrt::games::pkp::touch_layout
