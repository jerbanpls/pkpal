// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
#include "ui/pkp_dex_resident.h"

#include <cmath>
#include <cstring>

#include "core/pkp_layout.h"

namespace nxrt::games::pkp::dex_resident {
using guest::rd;

uint16_t entry_creature(uint64_t page) {
    const uint32_t state = rd<uint32_t>(page + layout::kDexPageState), kind = rd<uint32_t>(page + layout::kDexPageKind);
    return state - 1 > 1 || kind > 1 ? 0 : rd<uint16_t>(page + layout::kDexPageCreature);
}

uint32_t entry_tab(uint64_t page) {
    const uint64_t tabs = rd<uint64_t>(page + layout::kDexPageTabs), lists = tabs ? rd<uint64_t>(tabs + 8) : 0;
    const uint64_t list = lists && rd<uint64_t>(tabs + 0x10) ? rd<uint64_t>(lists) : 0, data = list ? rd<uint64_t>(list + 8) : 0;
    const uint64_t items = data ? rd<uint64_t>(data) : 0;
    const uint32_t at = items ? rd<uint32_t>(list + layout::kTabIndex) : 0;
    if (!items || at >= rd<uint64_t>(data + 8)) return 0;
    const uint64_t item = items + at * layout::kTabItemSize;
    return rd<uint32_t>(item) == layout::kTabItemKind ? rd<uint16_t>(item + 4) : 0;
}

Town town(::Ctx* c, uint64_t base, uint8_t* stage) {
    const uint64_t state = guest::deref(base + layout::kGameState);
    if (!state || !guest::deref(base + layout::kPlayerManager) || !guest::deref(base + layout::kSaveRoot) || !guest::deref(base + layout::kWorld) ||
        rd<uint32_t>(state + layout::kTripRecord) < layout::kTripRecordReady)
        return Town::None;
    if (guest::call(c, base + layout::kIsOnline, 0) & 1) return Town::Online;
    *stage = rd<uint8_t>(state + layout::kStateStage);
    return *stage == 0 || *stage == layout::kStageCloudIsland || *stage == layout::kStageDreamIsland ? Town::None : Town::Ready;
}

bool next(::Ctx* c, uint64_t base, uint32_t creature, uint32_t* slot, Place* out) {
    const uint64_t pm = guest::deref(base + layout::kPlayerManager), save = guest::deref(base + layout::kSaveRoot);
    const uint64_t sp = guest::scratch(c);
    while (*slot < layout::kManagerKind2Count) {
        const uint32_t s = (*slot)++;
        const uint64_t actor = rd<uint64_t>(pm + layout::kManagerKind2 + s * 8);
        if (!actor || rd<uint8_t>(actor + layout::kActorRemovedStateOff) == 8) continue;   // 8: it is leaving
        const uint16_t id = static_cast<uint16_t>(layout::kResidentIdKind | s);
        if ((guest::call(c, base + layout::kActorCreature, reinterpret_cast<uint64_t>(&id), 0, 0, 0, 0, sp) & 0xffff) != creature) continue;
        const uint32_t chara = rd<uint32_t>(actor + layout::kResidentChara);
        if (chara >= layout::kCharaCount) continue;
        const uint64_t at = save + layout::kCharaStatus + chara * layout::kCharaStatusStride + 0x10;
        std::memcpy(out->pos, reinterpret_cast<const void*>(at), sizeof out->pos);
        out->indoors = (guest::call(c, base + layout::kRoomAt, at) & 0xffffffff) != 0 || (guest::call(c, base + layout::kParkedAt, at) & 1);
        const float* p = out->pos;
        if (out->indoors || (std::abs(p[0]) < 102400.0f && std::abs(p[2]) < 102400.0f && p[1] >= 0.0f && p[1] < 12800.0f)) return true;
    }
    return false;
}

}  // namespace nxrt::games::pkp::dex_resident
