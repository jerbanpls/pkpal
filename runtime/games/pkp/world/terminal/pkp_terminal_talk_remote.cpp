// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client native remote-UI handler (pkp_terminal_talk_remote.h).
#include "world/terminal/pkp_terminal_talk_remote.h"

#include <cstring>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_bag.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::terminal::talk_remote {
namespace {

namespace L = layout;
using proto::kTag;

struct State {
    uint64_t base = 0;
    bool waiting = false;
    uint32_t talk = 0;
    uint32_t seq = 0;
    proto::RemoteUiKind kind = proto::RemoteUiKind::None;
    uint32_t p0 = 0;
    int wait_frames = 0;
    bool mask_active = false;
    std::vector<uint8_t> mask;
    bool status_open = false;
    bool materials_open = false;
};

State& st() {
    static State s;
    return s;
}

// Entry hook on kBagPickEligible (0x46eb30(lane, item_id)): during remote 0x42 BagPicker, answer
// from the server's 17-byte 130-slot eligibility bitmask instead of dead client ER[0]+0x1a86.
int on_bag_pick_eligible(::Ctx* c, uint64_t, void*) {
    const State& s = st();
    if (!s.base || !s.mask_active) return 0;
    const uint32_t want_id = static_cast<uint32_t>(c->x[1]) & items::kIdMask;
    uint64_t ok = 0;
    if (want_id) {
        bag::Contents cur_bag;
        if (bag::read(s.base, &cur_bag)) {
            for (size_t i = 0; i < cur_bag.slots.size() && i < proto::kBagSlots; ++i) {
                if ((i >> 3) >= s.mask.size() || !(s.mask[i >> 3] & (1u << (i & 7)))) continue;
                if (cur_bag.slots[i].count && (cur_bag.slots[i].item & items::kIdMask) == want_id) {
                    ok = 1;
                    break;
                }
            }
        }
    }
    c->x[0] = ok;
    return 1;
}

void close_active(::Ctx* c, uint64_t base, State& s) {
    switch (s.kind) {
        case proto::RemoteUiKind::BagPicker:
            guest::call(c, base + L::kBagUiClose, 0, 0, 0);
            break;
        case proto::RemoteUiKind::Tutorial:
            guest::call(c, base + L::kTipPopupClose, 0);
            break;
        case proto::RemoteUiKind::InfoCard:
            guest::call(c, base + L::kInfoCardClose, 0);
            if (s.p0 == 0 || s.p0 == 2) {
                if (const uint64_t mgr = guest::deref(base + L::kPreviewModelMgr))
                    guest::call(c, base + L::kPreviewModelUnload, mgr);
            }
            break;
        default:
            break;
    }
    s.waiting = false;
    s.mask_active = false;
    s.mask.clear();
    s.kind = proto::RemoteUiKind::None;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    st().base = base;
    hooks.add_entry(base + L::kBagPickEligible, &on_bag_pick_eligible);
}

void clear() {
    const uint64_t base = st().base;
    st() = State{};
    st().base = base;
}

bool active() { return st().waiting; }

void on_present(::Ctx* c, uint64_t base, const proto::Present& p) {
    State& s = st();
    s.base = base;
    const uint64_t sp = guest::scratch(c, 0x200);

    switch (p.ui_kind) {
        case proto::RemoteUiKind::BagPicker: {
            if (guest::call(c, base + L::kWinUp, 0) & 1u) guest::call(c, base + L::kWinClose, 0);
            if (const uint64_t own = players::in_slot(base, 0); own && guest::ok(own + L::kShowItemSlot, 2))
                guest::wr<uint16_t>(own + L::kShowItemSlot, 0xffffu);
            s.mask = p.ui_blob;
            s.mask_active = true;
            // Build exact 184-byte (0xb8) params struct matching native 0x489028 [2.0.1a 0x43ce14].
            const uint32_t mode = p.ui_p[0];
            const uint64_t params = sp + 0x40;
            std::memset(reinterpret_cast<void*>(params), 0, L::kBagPickParamsBytes);
            const uint64_t empty_base = base + L::kBagPickEmptyFnBase;
            constexpr uint64_t kEmptyTripleOff = 0xe58;
            const uint64_t q0 = guest::rd<uint64_t>(empty_base + kEmptyTripleOff + 0x00);
            const uint64_t q1 = guest::rd<uint64_t>(empty_base + kEmptyTripleOff + 0x08);
            const uint64_t q2 = guest::rd<uint64_t>(empty_base + kEmptyTripleOff + 0x10);
            const uint64_t p0 = guest::rd<uint64_t>(empty_base + 0x00);
            const uint64_t p1 = guest::rd<uint64_t>(empty_base + 0x08);
            auto write_triple = [](uint64_t dst, uint64_t a, uint64_t b, uint64_t d) {
                guest::wr<uint64_t>(dst + 0x00, a);
                guest::wr<uint64_t>(dst + 0x08, b);
                guest::wr<uint64_t>(dst + 0x10, d);
            };
            write_triple(params + 0x10, q0, q1, q2);
            write_triple(params + 0x40, q0, q1, q2);
            write_triple(params + 0x70, q0, q1, q2);
            constexpr uint32_t kModeCount = 9u;
            if (mode < kModeCount) {
                // Client is always lane 0 (slot 0).
                const uint64_t got = base + L::kBagPickCbGotBase;
                const uint64_t g0 = guest::rd<uint64_t>(got + 0x00);
                const uint64_t g1 = guest::rd<uint64_t>(got + 0x08);
                const uint64_t g2 = guest::rd<uint64_t>(got + 0x10);
                const uint64_t g3 = guest::rd<uint64_t>(got + 0x18);
                const uint64_t g5 = guest::rd<uint64_t>(got + 0x28);
                const uint64_t g7 = guest::rd<uint64_t>(got + 0x38);
                const uint64_t g8 = guest::rd<uint64_t>(got + 0x40);
                const uint64_t g9 = guest::rd<uint64_t>(got + 0x48);
                const uint64_t g10 = guest::rd<uint64_t>(got + 0x50);
                const uint64_t g12 = guest::rd<uint64_t>(got + 0x60);
                const uint64_t t1[9] = {g0, g1, g2, g8, g3, g5, 0ull, g9, g10};
                const uint64_t t2[9] = {g0, g7, g2, g8, g3, g5, g12, g9, g10};
                write_triple(params + 0x28, t1[mode], 0ull, 0ull);
                write_triple(params + 0x58, t2[mode], 0ull, 0ull);
            } else {
                write_triple(params + 0x28, q0, q1, q2);
                write_triple(params + 0x58, q0, q1, q2);
            }
            guest::wr<uint64_t>(params + 0x88, p0);
            guest::wr<uint64_t>(params + 0x90, p1);
            guest::wr<uint8_t>(params + 0x9e, 1u);
            uint32_t mode_val = 0xffffffffu;
            if (mode < kModeCount) {
                const uint64_t mode_fn = guest::rd<uint64_t>(base + L::kBagPickModeFnTable + uint64_t{mode} * 8);
                if (mode_fn) mode_val = static_cast<uint32_t>(guest::call(c, mode_fn, 0, 0, 0, 0, 0, sp));
            }
            guest::wr<uint32_t>(params + 0xa4, mode_val);
            guest::wr<uint32_t>(params + 0xb0, 0x0001ffffu);
            guest::call(c, base + L::kBagPickOpen, 0, params, 0, 0, 0, sp);
            NXLOG_I(kTag, "terminal talk: remote 0x42 BagPicker opened (talk=%u seq=%u mode=%u mode_val=0x%x)",
                    p.talk, p.seq, mode, mode_val);
            break;
        }
        case proto::RemoteUiKind::QuantityPicker: {
            if (p.ui_p[0] == 0) {
                guest::call(c, base + L::kQtyPickOpen, p.ui_p[1], 1, p.ui_p[2], 1, 0, sp);
            } else {
                const uint64_t item_buf = sp + 0x40;
                std::memset(reinterpret_cast<void*>(item_buf), 0, 0x40);
                guest::call(c, base + L::kQtyItemBuild, item_buf, p.ui_p[1], 0, 0, 0, sp);
                guest::call(c, base + L::kQtyPick2Open, item_buf, 1, p.ui_p[2], 1, p.ui_p[3], sp);
            }
            NXLOG_I(kTag, "terminal talk: remote QuantityPicker opened (talk=%u seq=%u variant=%u item=%u max=%u)",
                    p.talk, p.seq, p.ui_p[0], p.ui_p[1], p.ui_p[2]);
            break;
        }
        case proto::RemoteUiKind::ItemVariant: {
            if (const uint64_t own = players::in_slot(base, 0); own && guest::ok(own + L::kShowItemSlot, 2))
                guest::wr<uint16_t>(own + L::kShowItemSlot, static_cast<uint16_t>(p.ui_p[0]));
            const uint64_t it = guest::call(c, base + L::kBagPickItemPtr, 0);
            if (it) guest::call(c, base + L::kVariantItemOpen, it, 0, 0, 0, 0, sp);
            break;
        }
        case proto::RemoteUiKind::Tutorial: {
            if (p.ui_p[1] == 0) guest::call(c, base + L::kTipPopupOpenA, 0, p.ui_p[0], 1, 1, 0, sp);
            else guest::call(c, base + L::kTipPopupOpenB, 0, p.ui_p[0], 10, 1, 0, sp);
            break;
        }
        case proto::RemoteUiKind::InfoCard: {
            if (p.ui_p[0] == 0) guest::call(c, base + L::kInfoCardOpenA, p.ui_p[1], 0, 0, 0, 0, sp);
            else if (p.ui_p[0] == 1) guest::call(c, base + L::kInfoCardOpenB, p.ui_p[1], p.ui_p[2], 0, 0, 0, sp);
            else guest::call(c, base + L::kInfoCardOpenC, p.ui_p[1], 0, 0, 0, 0, sp);
            break;
        }
        case proto::RemoteUiKind::StatusOverlay: {
            if (p.ui_p[0] != 0) {
                if (const uint64_t a = residents::actor_of(base, p.ui_p[1]); a && guest::ok(a + L::kPlayerActorId, 2)) {
                    const uint64_t id_buf = sp + 0x40;
                    guest::wr<uint16_t>(id_buf, guest::rd<uint16_t>(a + L::kPlayerActorId));
                    guest::call(c, base + L::kStatusPanelOpen, id_buf, 0, 0, 0, 0, sp);
                    s.status_open = true;
                }
            } else {
                guest::call(c, base + L::kStatusPanelClose, 0);
                s.status_open = false;
            }
            return;
        }
        case proto::RemoteUiKind::MaterialsDrop: {
            if (p.ui_p[0] == 0) {
                guest::call(c, base + L::kMaterialsDropClose, 0);
                s.materials_open = false;
                return;
            }
            if (p.ui_p[0] == 1) return;   // 0x8a open: visual-only, handled on wait if active
            break;                        // p.ui_p[0] == 2: 0x8b wait
        }
        case proto::RemoteUiKind::Banner: {
            if (p.ui_p[0] == 0) {
                guest::call(c, base + L::kBannerOpenA, p.ui_p[1], 0, 0, 0, 0, sp);
                return;
            }
            if (p.ui_p[0] == 1) {
                guest::call(c, base + L::kBannerOpenB, p.ui_p[1], 0, 0, 0, 0, sp);
                return;
            }
            break;   // p.ui_p[0] == 2: 0x8e wait
        }
        default:
            return;
    }

    if (p.seq != 0) {
        s.waiting = true;
        s.talk = p.talk;
        s.seq = p.seq;
        s.kind = p.ui_kind;
        s.p0 = p.ui_p[0];
        s.wait_frames = 0;
    }
}

bool poll(::Ctx* c, uint64_t base, proto::Answer* out) {
    State& s = st();
    if (!s.waiting) return false;
    if (++s.wait_frames < 2) return false;

    bool is_open = false;
    switch (s.kind) {
        case proto::RemoteUiKind::BagPicker:
            is_open = (guest::call(c, base + L::kBagPickOpenCheck, 0, 8) & 1u) != 0;
            break;
        case proto::RemoteUiKind::QuantityPicker:
            is_open = (guest::call(c, base + (s.p0 == 0 ? L::kQtyPickCheck : L::kQtyPick2Check), 0) & 1u) != 0;
            break;
        case proto::RemoteUiKind::ItemVariant:
            is_open = (guest::call(c, base + L::kVariantCheck, 0) & 1u) != 0;
            break;
        case proto::RemoteUiKind::Tutorial:
            is_open = (guest::call(c, base + L::kTipPopupCheck, 0) & 1u) != 0;
            break;
        case proto::RemoteUiKind::InfoCard:
            is_open = (guest::call(c, base + L::kInfoCardCheck, 0) & 1u) != 0;
            break;
        case proto::RemoteUiKind::MaterialsDrop:
            is_open = (guest::call(c, base + L::kMaterialsDropCheck, 0, 0) & 1u) != 0;
            break;
        case proto::RemoteUiKind::Banner:
            is_open = (guest::call(c, base + L::kBannerCheck, 0) & 1u) != 0;
            break;
        default:
            break;
    }
    if (is_open) return false;

    proto::Answer a;
    a.talk = s.talk;
    a.seq = s.seq;
    a.type = proto::AnswerType::UiResult;
    a.ui_status = 0;
    a.ui_count = 0;

    switch (s.kind) {
        case proto::RemoteUiKind::BagPicker: {
            const uint16_t slot = static_cast<uint16_t>(guest::call(c, base + L::kBagPickResult, 0) & 0xffffu);
            a.ui_vals[0] = slot;
            a.ui_count = 1;
            a.ui_status = (slot < proto::kBagSlots) ? 0u : 1u;
            NXLOG_I(kTag, "terminal talk: remote 0x42 BagPicker closed -> slot=%u", static_cast<unsigned>(slot));
            break;
        }
        case proto::RemoteUiKind::QuantityPicker: {
            const uint32_t qty = static_cast<uint32_t>(guest::call(c, base + (s.p0 == 0 ? L::kQtyPickResult : L::kQtyPick2Result), 0));
            a.ui_vals[0] = qty;
            a.ui_count = 1;
            a.ui_status = qty > 0 ? 0u : 1u;
            break;
        }
        case proto::RemoteUiKind::ItemVariant: {
            const uint64_t r = guest::call(c, base + L::kVariantResult, 0);
            if (r && guest::ok(r, 24)) {
                for (unsigned i = 0; i < 6; ++i) a.ui_vals[i] = guest::rd<uint32_t>(r + uint64_t{i} * 4);
                a.ui_count = 6;
            } else {
                a.ui_status = 1;
            }
            break;
        }
        case proto::RemoteUiKind::InfoCard: {
            if (s.p0 == 0 || s.p0 == 2) {
                if (const uint64_t mgr = guest::deref(base + L::kPreviewModelMgr))
                    guest::call(c, base + L::kPreviewModelUnload, mgr);
            }
            break;
        }
        default:
            break;
    }

    s.waiting = false;
    s.mask_active = false;
    s.mask.clear();
    s.kind = proto::RemoteUiKind::None;
    *out = std::move(a);
    return true;
}

void on_talk_end(::Ctx* c, uint64_t base) {
    State& s = st();
    if (s.waiting) close_active(c, base, s);
    if (s.status_open) {
        guest::call(c, base + L::kStatusPanelClose, 0);
        s.status_open = false;
    }
    if (s.materials_open) {
        guest::call(c, base + L::kMaterialsDropClose, 0);
        s.materials_open = false;
    }
}

}  // namespace nxrt::games::pkp::world::terminal::talk_remote
