// SPDX-License-Identifier: GPL-3.0-or-later
// Daily Checklist (off by default): what is left to do today, on a page of the Achievements tab (pkp_options_checklist.cpp). Read only.
#pragma once
#include "core/pkp_feature.h"
#include "core/pkp_settings.h"

namespace nxrt::games::pkp {

extern const Feature kChecklistFeature;

namespace checklist {
inline bool on() { return settings::live_bool(settings::Key::DailyChecklist); }
}  // namespace checklist

}  // namespace nxrt::games::pkp
