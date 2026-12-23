// SPDX-License-Identifier: GPL-3.0-or-later
// World server bot client: the intents (pkp_world_bot_intents.h).
#include "world/bot/pkp_world_bot_intents.h"

#include <cstdio>
#include <cstring>

namespace nxrt::games::pkp::world::bot::intents {

Built break_cell(int member, int x, int y, int z, const std::map<std::string, uint64_t>& kv) {
    Built b;
    proto::Intent& in = b.in;
    in.type = proto::IntentType::Break;
    in.regs[0] = kv.count("w0") ? kv.at("w0") : static_cast<uint64_t>(member < 0 ? 0 : member);
    in.regs[1] = static_cast<uint32_t>(x);
    in.regs[2] = static_cast<uint32_t>(y);
    in.regs[3] = static_cast<uint32_t>(z);
    const char* rk[] = {"x4", "w5", "w6", "w7"};
    for (int k = 0; k < 4; ++k) in.regs[4 + k] = kv.count(rk[k]) ? kv.at(rk[k]) : 0;
    for (int k = 0; k < 7; ++k) {
        const std::string sk = "s" + std::to_string(k);
        in.stack[k] = kv.count(sk) ? kv.at(sk) : 0;
    }
    b.what = "break at (" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + ")";
    return b;
}

Built place(int member, int x, int y, int z, uint16_t block, uint32_t item) {
    Built b;
    proto::Intent& in = b.in;
    in.type = proto::IntentType::Place;
    in.cell[0] = static_cast<int16_t>(x);
    in.cell[1] = static_cast<int16_t>(y);
    in.cell[2] = static_cast<int16_t>(z);
    in.block = block;
    in.item = item;
    const uint32_t minus_one = 0xbf800000;
    std::memcpy(in.desc, &minus_one, 4);
    const uint16_t actor = static_cast<uint16_t>(0x1000 | (member + 1)), flags = 0x1029;
    std::memcpy(in.desc + 0xc, &actor, 2);
    std::memcpy(in.desc + 0xe, &flags, 2);
    const uint32_t tail = 0xff000000;
    std::memcpy(in.desc + 0x11, &tail, 4);
    char t[96];
    std::snprintf(t, sizeof t, "place block 0x%x at (%d,%d,%d) from item 0x%x", block, x, y, z, item);
    b.what = t;
    return b;
}

Built add_part(int x, int y, int z, uint16_t part, uint8_t dir, bool remove_first) {
    Built b;
    proto::Intent& in = b.in;
    in.type = proto::IntentType::AddPart;
    const uint16_t v[4] = {part, static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint16_t>(z)};
    std::memcpy(in.part_rec, v, sizeof v);
    in.part_rec[0xa] = dir;
    if (remove_first) {
        proto::PartRemove m;
        m.cell[0] = static_cast<int16_t>(x);
        m.cell[1] = static_cast<int16_t>(y);
        m.cell[2] = static_cast<int16_t>(z);
        m.regs[0] = 1;
        m.stack[0x70] = 0xff;
        in.removes.push_back(m);
    }
    char t[112];
    std::snprintf(t, sizeof t, "add part 0x%x at (%d,%d,%d) dir %u%s", part, x, y, z, dir, remove_first ? ", the part there removed first" : "");
    b.what = t;
    return b;
}

Built pick_up_part(int x, int y, int z, uint16_t part) {
    Built b;
    b.in.type = proto::IntentType::PickUpPart;
    b.in.cell[0] = static_cast<int16_t>(x);
    b.in.cell[1] = static_cast<int16_t>(y);
    b.in.cell[2] = static_cast<int16_t>(z);
    b.in.block = part;
    char t[96];
    std::snprintf(t, sizeof t, "pick up part 0x%x at (%d,%d,%d)", part, x, y, z);
    b.what = t;
    return b;
}

Built pickup(uint16_t net, uint32_t item) {
    Built b;
    b.in.type = proto::IntentType::Pickup;
    b.in.net = net;
    b.in.item = item;
    b.what = "pickup of ground item " + std::to_string(net);
    return b;
}

Built drop(uint8_t bar, uint8_t count) {
    Built b;
    b.in.type = proto::IntentType::Drop;
    b.in.bar = bar;
    b.in.count = count;
    b.what = "drop of bar slot " + std::to_string(bar);
    return b;
}

Built talk(uint16_t chara) {
    Built b;
    b.in.type = proto::IntentType::Talk;
    b.in.chara = chara;
    b.what = "talk with resident " + std::to_string(chara);
    return b;
}

Built menu(proto::IntentType t, std::array<uint32_t, 4> args) {
    Built b;
    b.in.type = t;
    for (int k = 0; k < 4; ++k) b.in.menu[k] = args[k];
    char s[96];
    std::snprintf(s, sizeof s, "%s %u %u %u %u", proto::intent_name(t), args[0], args[1], args[2], args[3]);
    b.what = s;
    return b;
}

bool container(const std::vector<proto::BagSlot>& bag, uint32_t kind, uint32_t type, uint32_t id, size_t bag_slot, uint8_t count, Built* out,
               std::string* why) {
    if (bag.size() != proto::kBagSlots || bag_slot >= bag.size() || !bag[bag_slot].count || count > bag[bag_slot].count) {
        *why = "bag slot " + std::to_string(bag_slot) + " does not hold " + std::to_string(count) + " (no bag record yet, or another stack)";
        return false;
    }
    proto::Intent& in = out->in;
    in.type = proto::IntentType::Container;
    in.menu[0] = kind;
    in.menu[1] = type;
    in.menu[2] = id;
    in.menu[3] = 0;
    in.bag = bag;
    proto::BagSlot moved = in.bag[bag_slot];
    moved.count = count;
    in.bag[bag_slot].count = static_cast<uint8_t>(in.bag[bag_slot].count - count);
    if (!in.bag[bag_slot].count) in.bag[bag_slot].item &= 0x80000000u;
    in.slots.push_back(moved);
    char t[128];
    std::snprintf(t, sizeof t, "container move of 0x%x x%u from bag slot %zu into container kind %u type %u id %u", moved.item, count, bag_slot, kind, type,
                  id);
    out->what = t;
    return true;
}

Built build_kit(int x, int y, int z, proto::BuildAction action) {
    Built b;
    b.in.type = proto::IntentType::BuildKit;
    b.in.cell[0] = static_cast<int16_t>(x);
    b.in.cell[1] = static_cast<int16_t>(y);
    b.in.cell[2] = static_cast<int16_t>(z);
    b.in.menu[0] = static_cast<uint32_t>(action);
    const char* name = action == proto::BuildAction::Start ? "start" : action == proto::BuildAction::Recall ? "recall" :
                       action == proto::BuildAction::Complete ? "complete" : "press";
    char s[96];
    std::snprintf(s, sizeof s, "build-kit %s at (%d,%d,%d)", name, x, y, z);
    b.what = s;
    return b;
}

}  // namespace nxrt::games::pkp::world::bot::intents
