// SPDX-License-Identifier: GPL-3.0-or-later
// Item Finder (off by default): which boxes of this town hold an item, how many, and where they stand. It only reads.
// Its tab in the game's Settings: pkp_options_item_finder.cpp.
#pragma once
#include <cstddef>
#include <cstdint>

#include "core/pkp_feature.h"
#include "core/pkp_settings.h"

namespace nxrt::games::pkp {

extern const Feature kItemFinderFeature;

// All of it on the game thread.
namespace item_finder {

constexpr int kShown = 8;   // the boxes one search lists

inline bool on() { return settings::live_bool(settings::Key::ItemFinder); }

// Settings opened: the boxes are read again, a part each frame.
void start();
// Ends that reading now. False outside the player's own towns.
bool ready(::Ctx* c);

// What the boxes hold, in the order of the names' first letters.
int items();
uint32_t item(int i);

// An item's name for a row: no markup, words start with a capital letter. Empty when it has none.
void name(::Ctx* c, uint32_t id, char* out, size_t len);

enum class Where : uint8_t { Ahead, AheadRight, Right, BehindRight, Behind, BehindLeft, Left, AheadLeft, Indoors, Outdoors, EveryTown };
struct Box {
    char name[48];
    uint32_t count;
    uint32_t blocks;   // along the ground; for the eight directions only
    int up;            // blocks above the player's feet
    Where where;       // the directions are as the camera looks
};
struct Found {
    Box box[kShown];   // nearest first
    int shown, boxes;  // listed here, and in all
    uint32_t total;
};
void find(::Ctx* c, uint32_t id, Found* out);

}  // namespace item_finder

}  // namespace nxrt::games::pkp
