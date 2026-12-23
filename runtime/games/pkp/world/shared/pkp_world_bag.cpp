// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the one bag and the money (pkp_world_bag.h).
#include "world/shared/pkp_world_bag.h"

#include <algorithm>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::world::bag {
namespace {

constexpr uint32_t kWordKept = 0x7fffffff;   // the bits a bag copy moves (pkp_items.h kMoved)

uint64_t slots_at(uint64_t base) {
    const uint64_t r = base ? guest::deref(base + layout::kSaveRoot) : 0;
    const uint64_t a = r ? r + layout::kSaveCommon + layout::kBagOffline : 0;
    return a && guest::ok(a, layout::kBagWholeSlots * items::kSlotSize) && guest::ok(r + layout::kSaveMoney, 4) ? a : 0;
}

uint64_t key(const proto::BagSlot& s) { return (uint64_t{s.item & kWordKept} << 8) | s.count; }

}  // namespace

bool read(uint64_t base, Contents* out) {
    const uint64_t a = slots_at(base);
    if (!a) return false;
    out->money = guest::rd<uint32_t>(guest::deref(base + layout::kSaveRoot) + layout::kSaveMoney);
    out->slots.assign(proto::kBagSlots, proto::BagSlot{});
    for (size_t i = 0; i < proto::kBagSlots; ++i) {
        const uint64_t s = a + i * items::kSlotSize + items::kSlotPayload;
        out->slots[i].item = guest::rd<uint32_t>(s) & kWordKept;
        out->slots[i].count = guest::rd<uint8_t>(s + 4);
    }
    return true;
}

bool write(uint64_t base, const Contents& in) {
    const uint64_t a = slots_at(base);
    if (!a || in.slots.size() != proto::kBagSlots) return false;
    guest::wr<uint32_t>(guest::deref(base + layout::kSaveRoot) + layout::kSaveMoney, in.money);
    for (size_t i = 0; i < proto::kBagSlots; ++i) {
        const uint64_t s = a + i * items::kSlotSize + items::kSlotPayload;
        const uint32_t w = guest::rd<uint32_t>(s);
        guest::wr<uint32_t>(s, (w & ~kWordKept) | (in.slots[i].item & kWordKept));
        guest::wr<uint8_t>(s + 4, in.slots[i].count);
    }
    return true;
}

bool same_items(const std::vector<proto::BagSlot>& a, const std::vector<proto::BagSlot>& b) {
    std::vector<uint64_t> ka, kb;
    for (const proto::BagSlot& s : a)
        if ((s.item & items::kIdMask) && s.count) ka.push_back(key(s));
    for (const proto::BagSlot& s : b)
        if ((s.item & items::kIdMask) && s.count) kb.push_back(key(s));
    std::sort(ka.begin(), ka.end());
    std::sort(kb.begin(), kb.end());
    return ka == kb;
}

int used(const std::vector<proto::BagSlot>& s) {
    int n = 0;
    for (const proto::BagSlot& x : s) n += (x.item & items::kIdMask) && x.count;
    return n;
}

int find(const std::vector<proto::BagSlot>& s, uint32_t item) {
    for (size_t i = 0; i < s.size(); ++i)
        if ((s[i].item & kWordKept) == (item & kWordKept) && (s[i].item & items::kIdMask) && s[i].count) return static_cast<int>(i);
    return -1;
}

}  // namespace nxrt::games::pkp::world::bag
