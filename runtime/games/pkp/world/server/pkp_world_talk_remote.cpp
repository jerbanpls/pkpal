// SPDX-License-Identifier: GPL-3.0-or-later
// World server: unified remote-UI talk command dispatcher (pkp_world_talk_remote.h).
#include "world/server/pkp_world_talk_remote.h"

#include <algorithm>
#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_talk_window.h"
#include "world/shared/pkp_world_bag.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::talk_remote {
namespace {

namespace L = layout;
using proto::kTag;

constexpr uint64_t kCmdArgsOff = 8;
constexpr uint64_t kCmdCountOff = 0x10;
constexpr size_t kMaskBytes = (proto::kBagSlots + 7) / 8;   // 17 bytes for 130 bag slots

uint32_t cmd_arg(uint64_t cmd, uint32_t idx, uint32_t def = 0) {
    if (!cmd || !guest::ok(cmd + kCmdCountOff + 4, 4)) return def;
    const uint32_t argc = guest::rd<uint32_t>(cmd + kCmdCountOff);
    if (idx >= argc) return def;
    const uint64_t args = guest::rd<uint64_t>(cmd + kCmdArgsOff);
    if (!args || !guest::ok(args + uint64_t{idx} * 8 + 4, 4)) return def;
    return guest::rd<uint32_t>(args + uint64_t{idx} * 8 + 4);
}

uint32_t item_stock(::Ctx* c, uint64_t base, unsigned lane, uint32_t item_id) {
    const uint32_t a = static_cast<uint32_t>(guest::call(c, base + L::kQtyStockBag, lane, item_id));
    const uint32_t b = static_cast<uint32_t>(guest::call(c, base + L::kQtyStockStorage, lane, item_id));
    return a + b;
}

uint64_t lane_body(uint64_t base, unsigned lane) {
    return players::in_slot(base, lane ? 1u : 0u);
}

void apply_result(::Ctx* c, uint64_t base, uint32_t talk_id, unsigned lane, uint64_t runner, const WaitState& ws) {
    switch (ws.kind) {
        case proto::RemoteUiKind::BagPicker: {
            uint16_t picked = 0xffffu;
            if (ws.res_status == 0 && ws.res_count >= 1 && ws.res_vals[0] < proto::kBagSlots) {
                const uint32_t slot = ws.res_vals[0];
                const bool eligible = (slot >> 3) < ws.mask.size() && ((ws.mask[slot >> 3] & (1u << (slot & 7))) != 0);
                if (eligible) picked = static_cast<uint16_t>(slot);
            }
            if (const uint64_t body = lane_body(base, lane); body && guest::ok(body + L::kShowItemSlot, 2))
                guest::wr<uint16_t>(body + L::kShowItemSlot, picked);
            talk_window::closed_by_causer(talk_id);
            NXLOG_I(kTag, "talks: talk %u remote 0x42 BagPicker applied -> slot=%u (status=%u)",
                    talk_id, static_cast<unsigned>(picked), static_cast<unsigned>(ws.res_status));
            break;
        }
        case proto::RemoteUiKind::QuantityPicker: {
            const uint32_t qty = (ws.res_status == 0 && ws.res_count >= 1) ? std::min(ws.res_vals[0], ws.max_val) : 0u;
            uint64_t out_off = L::kRunnerQty43;
            if (ws.cmd_id == 0x71) out_off = L::kRunnerQty71;
            else if (ws.cmd_id == 0xcf) out_off = L::kRunnerQtyCfItem + 8;
            if (runner && guest::ok(runner + out_off, 4)) guest::wr<uint32_t>(runner + out_off, qty);
            NXLOG_I(kTag, "talks: talk %u remote 0x%x QuantityPicker applied -> qty=%u (max=%u)",
                    talk_id, ws.cmd_id, qty, ws.max_val);
            break;
        }
        case proto::RemoteUiKind::ItemVariant: {
            if (runner && guest::ok(runner + L::kRunnerVariantOut + 0x1c, 4)) {
                const bool ok = ws.res_status == 0 && ws.res_count >= 6;
                guest::wr<uint32_t>(runner + L::kRunnerVariantOut + 0x00, ok ? ws.res_vals[0] : 0u);
                guest::wr<uint32_t>(runner + L::kRunnerVariantOut + 0x04, ok ? ws.res_vals[1] : 0u);
                guest::wr<uint32_t>(runner + L::kRunnerVariantOut + 0x08, ok ? ws.res_vals[2] : 0u);
                guest::wr<uint32_t>(runner + L::kRunnerVariantOut + 0x0c, ok ? ws.res_vals[3] : 0u);
                guest::wr<uint32_t>(runner + L::kRunnerVariantOut + 0x10, ok ? ws.res_vals[4] : 0u);
                guest::wr<uint32_t>(runner + L::kRunnerVariantOut + 0x18, ok ? ws.res_vals[5] : 0u);
            }
            NXLOG_I(kTag, "talks: talk %u remote 0x4a ItemVariant applied (status=%u)", talk_id, static_cast<unsigned>(ws.res_status));
            break;
        }
        case proto::RemoteUiKind::Tutorial: {
            if (const uint64_t root = guest::deref(base + L::kSaveRoot)) {
                guest::call(c, base + L::kTipUnlockCall, root + 0x108, ws.tip_id, 1);
                const uint64_t fl = root + L::kTipSeenBase + uint64_t{ws.tip_id} * 2;
                if (guest::ok(fl, 1)) guest::wr<uint8_t>(fl, static_cast<uint8_t>(guest::rd<uint8_t>(fl) | 4u));
            }
            NXLOG_I(kTag, "talks: talk %u remote 0x05 Tutorial %u completed", talk_id, ws.tip_id);
            break;
        }
        default:
            NXLOG_I(kTag, "talks: talk %u remote 0x%x (kind %u) completed (status=%u)",
                    talk_id, ws.cmd_id, static_cast<unsigned>(ws.kind), static_cast<unsigned>(ws.res_status));
            break;
    }
}

}  // namespace

bool handles(uint32_t id) {
    switch (id) {
        case 0x05:
        case 0x25:
        case 0x39:
        case 0x3a:
        case 0x42:
        case 0x43:
        case 0x4a:
        case 0x71:
        case 0x8a:
        case 0x8b:
        case 0x8c:
        case 0x8d:
        case 0x8e:
        case 0xca:
        case 0xcf:
            return true;
        default:
            return false;
    }
}

uint64_t dispatch(::Ctx* c, uint64_t base, uint32_t talk_id, uint16_t chara, unsigned lane, uint64_t runner, uint64_t cmd,
                  uint32_t id, uint32_t* next_seq, WaitState* ws, double now_s, proto::Present* out, bool* emit_out) {
    *emit_out = false;
    if (ws->seq != 0) {
        if (!ws->done) return 1;
        apply_result(c, base, talk_id, lane, runner, *ws);
        *ws = WaitState{};
        return 0;
    }

    proto::Present p;
    p.type = proto::PresentType::RemoteUi;
    bool blocking = true;

    switch (id) {
        case 0x42: {
            uint32_t raw_mode = 0xffffffffu;
            if (cmd && guest::ok(cmd + kCmdCountOff + 4, 4) && guest::rd<uint32_t>(cmd + kCmdCountOff) >= 1u) {
                const uint64_t args = guest::rd<uint64_t>(cmd + kCmdArgsOff);
                if (args && guest::ok(args, 8) && (guest::rd<uint32_t>(args) & 5u) == 1u)
                    raw_mode = guest::rd<uint32_t>(args + 4);
            }
            const uint32_t mode = raw_mode <= 6 ? raw_mode : 0xffffffffu;
            std::vector<uint8_t> mask(kMaskBytes, 0);
            unsigned eligible_n = 0;
            bag::Contents cur_bag;
            if (bag::read(base, &cur_bag)) {
                for (size_t i = 0; i < cur_bag.slots.size() && i < proto::kBagSlots; ++i) {
                    const uint32_t item_id = cur_bag.slots[i].item & items::kIdMask;
                    if (!cur_bag.slots[i].count || !item_id) continue;
                    if ((guest::call(c, base + L::kBagPickEligible, lane, item_id) & 1u) != 0) {
                        mask[i >> 3] |= static_cast<uint8_t>(1u << (i & 7));
                        ++eligible_n;
                    }
                }
            }
            if (talk_window::up(talk_id)) talk_window::closed_by_causer(talk_id);
            p.ui_kind = proto::RemoteUiKind::BagPicker;
            p.ui_p[0] = mode;
            p.ui_blob = mask;
            ws->mask = std::move(mask);
            NXLOG_I(kTag, "talks: talk %u remote 0x42 BagPicker opened (mode=%u, eligible=%u slots)",
                    talk_id, mode, eligible_n);
            break;
        }
        case 0x43:
        case 0x71:
        case 0xcf: {
            uint32_t item_id = 0, cap = 0;
            if (id == 0x43) {
                item_id = static_cast<uint32_t>(guest::call(c, base + L::kQtyReqItemId, lane) & 0xffffu);
                cap = cmd_arg(cmd, 0, 999);
            } else if (id == 0x71) {
                item_id = 0x5c;
                cap = cmd_arg(cmd, 0, 999);
            } else {
                if (runner && guest::ok(runner + L::kRunnerQtyCfItem + 8, 4)) {
                    item_id = guest::rd<uint32_t>(runner + L::kRunnerQtyCfItem) & 0x1fffu;
                    cap = guest::rd<uint32_t>(runner + L::kRunnerQtyCfItem + 4);
                }
            }
            const uint32_t stock = item_id ? item_stock(c, base, lane, item_id) : 0u;
            if (!item_id || !stock) {
                NXLOG_I(kTag, "talks: talk %u remote 0x%x QuantityPicker skipped (item=%u stock=%u)", talk_id, id, item_id, stock);
                return 0;
            }
            const uint32_t max_qty = (cap > 0 && cap < stock) ? cap : stock;
            p.ui_kind = proto::RemoteUiKind::QuantityPicker;
            p.ui_p[0] = (id == 0x43) ? 0u : 1u;
            p.ui_p[1] = item_id;
            p.ui_p[2] = max_qty;
            p.ui_p[3] = stock;
            ws->max_val = max_qty;
            break;
        }
        case 0x4a: {
            const uint64_t it_ptr = guest::call(c, base + L::kBagPickItemPtr, lane);
            if (!it_ptr) return 0;
            const uint64_t body = lane_body(base, lane);
            const uint16_t slot = (body && guest::ok(body + L::kShowItemSlot, 2)) ? guest::rd<uint16_t>(body + L::kShowItemSlot) : 0xffffu;
            if (slot >= proto::kBagSlots) return 0;
            p.ui_kind = proto::RemoteUiKind::ItemVariant;
            p.ui_p[0] = slot;
            break;
        }
        case 0x05: {
            const uint32_t tip_id = cmd_arg(cmd, 0, 0);
            const bool force = cmd_arg(cmd, 1, 0) != 0;
            const uint32_t style = cmd_arg(cmd, 2, 0);
            if (!force) {
                const uint64_t root = guest::deref(base + L::kSaveRoot);
                const uint64_t fl = root ? (root + L::kTipSeenBase + uint64_t{tip_id} * 2) : 0;
                if (fl && guest::ok(fl, 1) && (guest::rd<uint8_t>(fl) & 4u) != 0) return 0;
            }
            p.ui_kind = proto::RemoteUiKind::Tutorial;
            p.ui_p[0] = tip_id;
            p.ui_p[1] = style;
            ws->tip_id = tip_id;
            break;
        }
        case 0x25:
        case 0x39:
        case 0xca: {
            p.ui_kind = proto::RemoteUiKind::InfoCard;
            p.ui_p[0] = (id == 0x25) ? 0u : (id == 0x39 ? 1u : 2u);
            p.ui_p[1] = cmd_arg(cmd, 0, 0);
            p.ui_p[2] = cmd_arg(cmd, 1, 0);
            break;
        }
        case 0x3a: {
            blocking = false;
            p.ui_kind = proto::RemoteUiKind::StatusOverlay;
            p.ui_p[0] = cmd_arg(cmd, 1, 0) != 0 ? 1u : 0u;
            p.ui_p[1] = chara;
            break;
        }
        case 0x8a:
        case 0x8b: {
            p.ui_kind = proto::RemoteUiKind::MaterialsDrop;
            if (id == 0x8a) {
                blocking = false;
                p.ui_p[0] = cmd_arg(cmd, 0, 0) != 0 ? 1u : 0u;
            } else {
                blocking = true;
                p.ui_p[0] = 2u;   // wait for close
            }
            break;
        }
        case 0x8c:
        case 0x8d:
        case 0x8e: {
            p.ui_kind = proto::RemoteUiKind::Banner;
            if (id == 0x8c || id == 0x8d) {
                blocking = false;
                p.ui_p[0] = (id == 0x8c) ? 0u : 1u;
                p.ui_p[1] = cmd_arg(cmd, 0, 0);
            } else {
                blocking = true;
                p.ui_p[0] = 2u;   // wait for close
            }
            break;
        }
        default:
            return 0;
    }

    if (blocking) {
        const uint32_t seq = ++(*next_seq);
        p.seq = seq;
        ws->seq = seq;
        ws->cmd_id = id;
        ws->kind = p.ui_kind;
        ws->started_s = now_s;
        ws->done = false;
    } else {
        p.seq = 0;
    }
    *out = std::move(p);
    *emit_out = true;
    return blocking ? 1u : 0u;
}

bool on_answer(WaitState* ws, const proto::Answer& a) {
    if (!ws || ws->seq == 0 || a.type != proto::AnswerType::UiResult || a.seq != ws->seq) return false;
    ws->done = true;
    ws->res_status = a.ui_status;
    ws->res_count = a.ui_count <= 6 ? a.ui_count : 6;
    for (uint8_t i = 0; i < ws->res_count; ++i) ws->res_vals[i] = a.ui_vals[i];
    return true;
}

void cancel(WaitState* ws, const char* why, uint32_t talk_id) {
    if (!ws || ws->seq == 0 || ws->done) return;
    ws->done = true;
    ws->res_status = 1;
    ws->res_count = 0;
    NXLOG_I(kTag, "talks: talk %u remote 0x%x (seq %u) cancelled: %s", talk_id, ws->cmd_id, ws->seq, why);
}

}  // namespace nxrt::games::pkp::world::server::talk_remote
