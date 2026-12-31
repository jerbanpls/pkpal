// SPDX-License-Identifier: GPL-3.0-or-later
// Camera Distance and Building Camera (pkp_camera.cpp): the outdoor camera farther away, always or while building.
// Settings: Key::CameraDistance ([pkp] "camera_distance", percent, 100 = the game's own) and Key::BuildingCamera, read live; both
// single player only.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kCameraFeature;

}  // namespace nxrt::games::pkp
