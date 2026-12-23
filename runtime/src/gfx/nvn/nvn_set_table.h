// SPDX-License-Identifier: GPL-3.0-or-later
// The descriptor sets of one submission, by the hash of their content (SetState::cache in nvn_replay_internal.h).
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <volk.h>

namespace nxrt::nvn::be {

// Open addressing in one array: draws look sets up thousands of times a frame, and a std::unordered_map follows a pointer to a node of its own
// each time and frees every node when the submission ends. Here clear() only starts a new generation; a slot of an older one is empty. The
// array keeps its size and doubles at three quarters full. The slot comes from the key with its high
// half folded in: the low bits of these hashes (nvn_fnv.h) only depend on the low bits of what was hashed, often aligned pointers.
class SetTable {
public:
    VkDescriptorSet find(uint64_t key) const {
        if (slots_.empty()) return VK_NULL_HANDLE;
        const Slot& s = slots_[slot_of(key)];
        return s.gen == gen_ ? s.set : VK_NULL_HANDLE;
    }
    void insert(uint64_t key, VkDescriptorSet set) {
        if ((used_ + 1) * 4 > slots_.size() * 3) grow();
        Slot& s = slots_[slot_of(key)];
        if (s.gen != gen_) ++used_;
        s = {key, set, gen_};
    }
    void clear() { ++gen_; used_ = 0; }

private:
    struct Slot { uint64_t key = 0; VkDescriptorSet set = VK_NULL_HANDLE; uint64_t gen = 0; };
    // The slot that holds key, or the empty one where it belongs (there is always one: at most three quarters are used).
    size_t slot_of(uint64_t key) const {
        const size_t mask = slots_.size() - 1;
        size_t i = static_cast<size_t>(key ^ (key >> 33)) & mask;
        while (slots_[i].gen == gen_ && slots_[i].key != key) i = (i + 1) & mask;
        return i;
    }
    void grow() {
        std::vector<Slot> old = std::exchange(slots_, std::vector<Slot>(slots_.empty() ? 4096 : slots_.size() * 2));
        for (const Slot& s : old)
            if (s.gen == gen_) slots_[slot_of(s.key)] = s;
    }
    std::vector<Slot> slots_;   // a power of two
    size_t used_ = 0;
    uint64_t gen_ = 1;
};

}  // namespace nxrt::nvn::be
