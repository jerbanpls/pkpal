// SPDX-License-Identifier: GPL-3.0-or-later
// Test bridge probes & deterministic test-setup controls (pkp_test_bridge_probes.h).
#include "test/pkp_test_bridge_probes.h"
#include "test/pkp_test_bridge.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "ui/pkp_screens.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::test_bridge {
namespace {

namespace L = layout;
constexpr const char* kTag = "pkp";

struct ControlState {
    bool allow_mut = false;
    std::atomic<bool> time_frozen{false};
    std::atomic<bool> time_dirty{false};
    std::atomic<float> frozen_daytime{43200.0f};
    std::atomic<bool> weather_locked{false};
    std::atomic<bool> npc_hold{false};
};

ControlState& ctrl() {
    static ControlState s;
    return s;
}

int hook_npc_hold(::Ctx*, uint64_t, void*) { return ctrl().npc_hold.load(std::memory_order_relaxed) ? 1 : 0; }
int hook_weather_lock(::Ctx*, uint64_t, void*) { return ctrl().weather_locked.load(std::memory_order_relaxed) ? 1 : 0; }

bool live_actor(uint64_t a) { return a && guest::ok(a, L::kPlayerActorId + 2) && guest::ok(guest::rd<uint64_t>(a), 0x208); }

bool read_player_pos(uint64_t base, uint64_t player, bool prefer_actor_fields, float pos[3], float* yaw) {
    if (!live_actor(player)) return false;
    const uint64_t save = guest::deref(base + L::kSaveRoot);
    bool alt = false;
    if (!prefer_actor_fields && save && guest::ok(player, L::kPlayerModeByte + 1)) {
        alt = guest::rd<uint32_t>(player + L::kPlayerMode) == 0 && guest::rd<uint8_t>(player + L::kPlayerModeByte) == 0;
    }
    const uint64_t pos_at = alt ? save + L::kSavePosition : player + L::kPosition;
    const uint64_t yaw_at = alt ? save + L::kSaveHeading : player + L::kHeading;
    if (!guest::ok(pos_at, 12) || !guest::ok(yaw_at, 4)) return false;
    std::memcpy(pos, reinterpret_cast<const void*>(pos_at), 12);
    *yaw = guest::rd<float>(yaw_at);
    return true;
}

std::string hex64(uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

std::string hex16_fixed(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

std::string build_pos(uint64_t base, const Role& role, int req_slot) {
    const bool up = stage_is_up(base);
    const uint8_t area = current_area(base);
    const uint64_t pm = guest::deref(base + L::kPlayerManager);
    const uint64_t save = guest::deref(base + L::kSaveRoot);
    const bool prefer_actor = (std::strcmp(role.name, "world_client") == 0);

    float x = 0, y = 0, z = 0, yaw = 0;
    bool present = false;
    uint16_t action_id = 0, form = 0;
    if (pm && req_slot >= 0 && req_slot < static_cast<int>(L::kManagerPlayers) &&
        guest::ok(pm + L::kManagerPlayer + 8ull * static_cast<uint64_t>(req_slot), 8)) {
        const uint64_t p = guest::rd<uint64_t>(pm + L::kManagerPlayer + 8ull * static_cast<uint64_t>(req_slot));
        float pt[3] = {};
        if (read_player_pos(base, p, prefer_actor || req_slot > 0, pt, &yaw)) {
            x = pt[0];
            y = pt[1];
            z = pt[2];
            present = true;
            const uint64_t ac = guest::ok(p + L::kAction, 8) ? guest::rd<uint64_t>(p + L::kAction) : 0;
            if (ac && guest::ok(ac + L::kActionId, 2)) action_id = guest::rd<uint16_t>(ac + L::kActionId);
            if (guest::ok(p + L::kPlayerForm, 2)) form = guest::rd<uint16_t>(p + L::kPlayerForm);
        }
    }
    const float daytime = (save && guest::ok(save + L::kDaytime, 4)) ? guest::rd<float>(save + L::kDaytime) : 0.0f;
    const uint8_t weather = (save && guest::ok(save + L::kWeatherId, 1)) ? guest::rd<uint8_t>(save + L::kWeatherId) : 0;
    const uint8_t clock_state = (save && guest::ok(save + L::kClockState, 1)) ? guest::rd<uint8_t>(save + L::kClockState) : 0;

    std::string players_json = "[";
    bool first = true;
    if (pm && guest::ok(pm + L::kManagerPlayer, 8 * L::kManagerPlayers)) {
        for (unsigned i = 0; i < L::kManagerPlayers; ++i) {
            const uint64_t p = guest::rd<uint64_t>(pm + L::kManagerPlayer + 8ull * i);
            float pt[3] = {}, pyaw = 0;
            if (!read_player_pos(base, p, prefer_actor || i > 0, pt, &pyaw)) continue;
            const uint8_t member = guest::ok(p + L::kPlayerMemberIndex, 1) ? guest::rd<uint8_t>(p + L::kPlayerMemberIndex) : 0xff;
            const uint16_t aid = guest::rd<uint16_t>(p + L::kPlayerActorId);
            const uint16_t init = guest::ok(p + L::kPlayerInitMode, 2) ? guest::rd<uint16_t>(p + L::kPlayerInitMode) : 0;
            const uint16_t pform = guest::ok(p + L::kPlayerForm, 2) ? guest::rd<uint16_t>(p + L::kPlayerForm) : 0;
            if (!first) players_json += ",";
            first = false;
            players_json += "{\"slot\":" + std::to_string(i) + ",\"member\":" + std::to_string(member) +
                            ",\"actor_id\":" + std::to_string(aid) + ",\"init_mode\":" + std::to_string(init) +
                            ",\"form\":" + std::to_string(pform) + ",\"x\":" + jnum(pt[0]) + ",\"y\":" + jnum(pt[1]) +
                            ",\"z\":" + jnum(pt[2]) + ",\"yaw\":" + jnum(pyaw) + "}";
        }
    }
    players_json += "]";

    return "{\"stage_up\":" + std::string(b2s(up)) + ",\"area\":" + std::to_string(area) + ",\"slot\":" + std::to_string(req_slot) +
           ",\"present\":" + b2s(present) + ",\"x\":" + jnum(x) + ",\"y\":" + jnum(y) + ",\"z\":" + jnum(z) + ",\"yaw\":" + jnum(yaw) +
           ",\"action\":" + std::to_string(action_id) + ",\"form\":" + std::to_string(form) + ",\"daytime\":" + jnum(daytime) +
           ",\"clock_state\":" + std::to_string(clock_state) + ",\"weather\":" + std::to_string(weather) + ",\"players\":" + players_json + "}";
}

std::string build_bag(uint64_t base) {
    const uint64_t save = guest::deref(base + L::kSaveRoot);
    if (!save || !guest::ok(save + L::kSaveCommon + L::kBagOffline, L::kBagWholeSlots * items::kSlotSize)) {
        return "{\"readable\":false,\"money\":0,\"selected_slot\":0,\"used\":0,\"slots\":[]}";
    }
    const uint32_t money = guest::ok(save + L::kSaveMoney, 4) ? guest::rd<uint32_t>(save + L::kSaveMoney) : 0;
    const uint16_t sel = guest::ok(save + L::kSelectedSlot, 2) ? guest::rd<uint16_t>(save + L::kSelectedSlot) : 0;
    const uint64_t bag_base = save + L::kSaveCommon + L::kBagOffline;
    std::string slots = "[";
    uint32_t used = 0;
    for (uint32_t i = 0; i < L::kBagWholeSlots; ++i) {
        const uint64_t payload = guest::rd<uint64_t>(bag_base + i * items::kSlotSize + items::kSlotPayload);
        const uint32_t id = items::id_of(payload);
        const uint32_t count = items::count_of(payload);
        const uint32_t word = static_cast<uint32_t>(payload & 0x7fffffffu);
        if (id == 0 && count == 0) continue;
        if (used > 0) slots += ",";
        ++used;
        slots += "{\"slot\":" + std::to_string(i) + ",\"id\":" + std::to_string(id) + ",\"word\":" + std::to_string(word) +
                 ",\"count\":" + std::to_string(count) + "}";
    }
    slots += "]";
    return "{\"readable\":true,\"money\":" + std::to_string(money) + ",\"selected_slot\":" + std::to_string(sel) +
           ",\"used\":" + std::to_string(used) + ",\"slots\":" + slots + "}";
}

std::string build_ui_screen(::Ctx* c, uint64_t base, const Role& role) {
    const screens::Top top = screens::top(base, 0, 0);
    std::string stack = "[";
    for (int d = 0; d < 8; ++d) {
        const screens::Top t = screens::top(base, 0, d);
        if (t.kind == screens::Kind::None && t.screen == 0) break;
        if (d > 0) stack += ",";
        stack += "{\"depth\":" + std::to_string(d) + ",\"cls\":" + std::to_string(t.cls) + ",\"kind\":" + jstr(screens::kind_name(t.kind)) +
                 ",\"screen\":" + jstr(hex64(t.screen)) + "}";
    }
    stack += "]";
    const bool ui_ready = guest::deref(base + L::kUiOwner) != 0;
    const bool fade_out = ui_ready && ((guest::call(c, base + L::kFadeIsOut, 0) & 1) != 0);
    const bool fade_busy = ui_ready && ((guest::call(c, base + L::kFadeBusy, 0) & 1) != 0);
    const bool name_missing = ui_ready && title_name_missing(c, base);
    bool input_locked = false;
    if (const uint64_t pm = guest::deref(base + L::kPlayerManager); pm && guest::ok(pm + L::kManagerPlayer, 8)) {
        const uint64_t own = guest::rd<uint64_t>(pm + L::kManagerPlayer);
        if (own && guest::ok(own + L::kInputLock, 1))
            input_locked = (guest::rd<uint8_t>(own + L::kInputLock) & L::kInputLockBit) != 0;
    }
    const uint64_t gs = guest::deref(base + L::kGameState);
    const bool save_ready = gs && guest::ok(gs + L::kStateSaveReady, 1) && guest::rd<uint8_t>(gs + L::kStateSaveReady) != 0;
    const bool loading = gs && guest::ok(gs + L::kPadGateFlags, 1) && (guest::rd<uint8_t>(gs + L::kPadGateFlags) & L::kPadGateBit) != 0;
    std::string extra = "null";
    if (role.extra_ui_screen) role.extra_ui_screen(&extra);
    return "{\"kind\":" + jstr(screens::kind_name(top.kind)) + ",\"cls\":" + std::to_string(top.cls) +
           ",\"menu_up\":" + b2s(top.kind != screens::Kind::None) + ",\"fade_out\":" + b2s(fade_out) +
           ",\"fade_busy\":" + b2s(fade_busy) + ",\"save_ready\":" + b2s(save_ready) + ",\"loading\":" + b2s(loading) +
           ",\"title_name_missing\":" + b2s(name_missing) + ",\"input_locked\":" + b2s(input_locked) +
           ",\"stack\":" + stack + ",\"terminal_ui\":" + extra + "}";
}

std::string build_talk_text(::Ctx* c, uint64_t base, const Role& role) {
    const bool ui_ready = guest::deref(base + L::kUiOwner) != 0;
    const bool win_up = ui_ready && ((guest::call(c, base + L::kWinUp, 0) & 1) != 0);
    const bool win_showing = ui_ready && ((guest::call(c, base + L::kWinShowing, 0) & 1) != 0);
    uint32_t runner_now = 9, runner_next = 9;
    uint16_t runner_event = 0;
    if (const uint64_t er = guest::deref(base + L::kEventRunners); er && guest::ok(er, L::kRunnerEvent + 2)) {
        runner_now = guest::rd<uint32_t>(er + L::kRunnerNow);
        runner_next = guest::rd<uint32_t>(er + L::kRunnerNext);
        runner_event = guest::rd<uint16_t>(er + L::kRunnerEvent);
    }
    const bool native_talk_screen = (screens::top(base, 0, 0).kind == screens::Kind::Talk);
    std::string extra = "null";
    if (role.extra_talk) role.extra_talk(&extra);
    return "{\"native_win_up\":" + std::string(b2s(win_up)) + ",\"native_win_showing\":" + b2s(win_showing) +
           ",\"native_talk_screen\":" + b2s(native_talk_screen) + ",\"runner_now\":" + std::to_string(runner_now) +
           ",\"runner_next\":" + std::to_string(runner_next) + ",\"runner_event\":" + std::to_string(runner_event) +
           ",\"terminal_talk\":" + extra + "}";
}

std::string build_npcs(uint64_t base) {
    const uint64_t pm = guest::deref(base + L::kPlayerManager);
    if (!pm || !guest::ok(pm + L::kManagerKind2, 8 * L::kManagerKind2Count)) {
        return "{\"count\":0,\"drawn_count\":0,\"npcs\":[]}";
    }
    const uint64_t stage_ptr = guest::deref(base + L::kCharaStatusRoot);
    const uint64_t stage = stage_ptr ? guest::deref(stage_ptr) : 0;
    const bool have_stage = stage && guest::ok(stage + L::kCharaStatus, L::kCharaStatusStride * L::kCharaCount);

    std::string arr = "[";
    uint32_t count = 0, drawn_count = 0;
    for (uint32_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::rd<uint64_t>(pm + L::kManagerKind2 + 8ull * i);
        if (!a || !guest::ok(a, L::kResidentChara + 4)) continue;
        const uint32_t chara = guest::rd<uint32_t>(a + L::kResidentChara);
        const uint16_t aid = guest::rd<uint16_t>(a + L::kPlayerActorId);
        uint16_t species = 0;
        if (have_stage && chara < L::kCharaCount)
            species = guest::rd<uint16_t>(stage + L::kCharaStatus + uint64_t{chara} * L::kCharaStatusStride + 0x24);
        float p[3] = {};
        if (guest::ok(a + L::kPosition, 12)) std::memcpy(p, reinterpret_cast<const void*>(a + L::kPosition), 12);
        const float yaw = guest::ok(a + L::kHeading, 4) ? guest::rd<float>(a + L::kHeading) : 0.0f;
        const uint16_t init = guest::ok(a + L::kPlayerInitMode, 2) ? guest::rd<uint16_t>(a + L::kPlayerInitMode) : 0;
        const float alpha = guest::ok(a + L::kActorDrawAlpha, 4) ? guest::rd<float>(a + L::kActorDrawAlpha) : 0.0f;
        const uint32_t rhandle = guest::ok(a + L::kActorRenderHandle, 4) ? guest::rd<uint32_t>(a + L::kActorRenderHandle) : 0;
        const uint8_t mflag = guest::ok(a + L::kActorModelFlag, 1) ? guest::rd<uint8_t>(a + L::kActorModelFlag) : 0;
        const uint8_t dflag = guest::ok(a + L::kActorDrawFlag, 1) ? guest::rd<uint8_t>(a + L::kActorDrawFlag) : 0;
        const uint8_t xflag = guest::ok(a + L::kActorXformFlag, 1) ? guest::rd<uint8_t>(a + L::kActorXformFlag) : 0;
        const bool drawn = (init == 0) && (mflag != 0) && (dflag != 0);
        if (drawn) ++drawn_count;
        if (count > 0) arr += ",";
        ++count;
        arr += "{\"slot\":" + std::to_string(i) + ",\"chara\":" + std::to_string(chara) + ",\"actor_id\":" + std::to_string(aid) +
               ",\"species\":" + std::to_string(species) + ",\"x\":" + jnum(p[0]) + ",\"y\":" + jnum(p[1]) + ",\"z\":" + jnum(p[2]) +
               ",\"yaw\":" + jnum(yaw) + ",\"init_mode\":" + std::to_string(init) + ",\"alpha\":" + jnum(alpha) +
               ",\"render_handle\":" + std::to_string(rhandle) + ",\"model_flag\":" + std::to_string(mflag) +
               ",\"draw_flag\":" + std::to_string(dflag) + ",\"xform_flag\":" + std::to_string(xflag) +
               ",\"drawn\":" + b2s(drawn) + "}";
    }
    arr += "]";
    return "{\"count\":" + std::to_string(count) + ",\"drawn_count\":" + std::to_string(drawn_count) + ",\"npcs\":" + arr + "}";
}

std::string build_target(uint64_t base, const Role& role) {
    uint8_t talk_ready = 0, pickup = 0, carry = 0;
    uint16_t target_id = 0, pop_slot = 0;
    const uint64_t gm_slot = guest::deref(base + L::kGameManagerGot);
    const uint64_t gm = gm_slot ? guest::deref(gm_slot) : 0;
    if (gm && guest::ok(gm + L::kPadRouter, 8)) {
        const uint64_t router = guest::rd<uint64_t>(gm + L::kPadRouter);
        if (router && guest::ok(router + L::kRouterA, L::kPressPopSlot + 2)) {
            const uint64_t comp = router + L::kRouterA;
            talk_ready = guest::rd<uint8_t>(comp + L::kPressTalk);
            pickup = guest::rd<uint8_t>(comp + L::kPressPickup);
            carry = guest::rd<uint8_t>(comp + L::kPressCarry);
            target_id = guest::rd<uint16_t>(comp + L::kPressTarget);
            pop_slot = guest::rd<uint16_t>(comp + L::kPressPopSlot);
        }
    }
    bool swing_valid = false;
    float swing_pos[3] = {};
    if (const uint64_t pm = guest::deref(base + L::kPlayerManager); pm && guest::ok(pm + L::kManagerPlayer, 8)) {
        const uint64_t own = guest::rd<uint64_t>(pm + L::kManagerPlayer);
        if (own && guest::ok(own + L::kMouseSwingValid, 1)) {
            swing_valid = guest::rd<uint8_t>(own + L::kMouseSwingValid) != 0;
            if (swing_valid && guest::ok(own + L::kMouseSwingPos, 12))
                std::memcpy(swing_pos, reinterpret_cast<const void*>(own + L::kMouseSwingPos), 12);
        }
    }
    std::string extra = "null";
    if (role.extra_target) role.extra_target(&extra);
    return "{\"talk_ready\":" + std::to_string(talk_ready) + ",\"pickup\":" + std::to_string(pickup) +
           ",\"carry\":" + std::to_string(carry) + ",\"target_actor_id\":" + std::to_string(target_id) +
           ",\"pop_slot\":" + std::to_string(pop_slot) + ",\"swing_valid\":" + b2s(swing_valid) +
           ",\"swing_pos\":[" + jnum(swing_pos[0]) + "," + jnum(swing_pos[1]) + "," + jnum(swing_pos[2]) + "]" +
           ",\"terminal\":" + extra + "}";
}

std::string build_ability(uint64_t base) {
    uint8_t cur = 0;
    uint16_t act = 0;
    if (const uint64_t pm = guest::deref(base + L::kPlayerManager); pm && guest::ok(pm + L::kManagerPlayer, 8)) {
        const uint64_t own = guest::rd<uint64_t>(pm + L::kManagerPlayer);
        if (own && guest::ok(own + L::kPlayerAbility, 1)) cur = guest::rd<uint8_t>(own + L::kPlayerAbility);
        const uint64_t ac = (own && guest::ok(own + L::kAction, 8)) ? guest::rd<uint64_t>(own + L::kAction) : 0;
        if (ac && guest::ok(ac + L::kActionId, 2)) act = guest::rd<uint16_t>(ac + L::kActionId);
    }
    std::string bits_hex;
    const uint64_t save = guest::deref(base + L::kSaveRoot);
    if (save && guest::ok(save + L::kSaveAbilities, L::kAbilityBytes)) {
        char tmp[4];
        for (size_t i = 0; i < L::kAbilityBytes; ++i) {
            std::snprintf(tmp, sizeof tmp, "%02x", guest::rd<uint8_t>(save + L::kSaveAbilities + i));
            bits_hex += tmp;
        }
    }
    return "{\"current\":" + std::to_string(cur) + ",\"action_id\":" + std::to_string(act) + ",\"unlocked_hex\":" + jstr(bits_hex) + "}";
}

std::string build_r_digest(uint64_t base) {
    const uint64_t root = guest::deref(base + L::kSaveRoot);
    if (!root) return "{\"readable\":false,\"root\":\"0x0\",\"overall\":\"0000000000000000\",\"domains\":{}}";
    uint64_t overall = world::proto::kFnvOffset;
    std::string doms = "{";
    for (size_t i = 0; i < std::size(L::kWorldDomains); ++i) {
        const L::WorldDomain& d = L::kWorldDomains[i];
        uint64_t h = world::proto::kFnvOffset;
        if (guest::ok(root + d.from, d.to - d.from)) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(root + d.from);
            const size_t n = d.to - d.from;
            const uint64_t claim_from = L::kSaveChallenges + L::kChallengeSize;
            const uint64_t claim_to = L::kSaveChallenges + uint64_t{L::kChallengeMax + 1} * L::kChallengeSize;
            const bool has_own = (uint64_t{d.from} + n > L::kClientOwnFrom && d.from < L::kClientOwnTo);
            const bool has_claims = (uint64_t{d.from} + n > claim_from && d.from < claim_to);
            if (has_own || has_claims) {
                for (size_t k = 0; k < n; ++k) {
                    const uint64_t at = uint64_t{d.from} + k;
                    if (at >= L::kClientOwnFrom && at < L::kClientOwnTo) continue;
                    if (at >= claim_from && at < claim_to && (at - L::kSaveChallenges) % L::kChallengeSize == 0) continue;
                    h = world::proto::fnv1a_step(h, p + k, 1);
                }
            } else {
                h = world::proto::fnv1a_step(h, p, n);
            }
        } else {
            h = 0;
        }
        overall = world::proto::fnv1a_step(overall, &h, sizeof h);
        if (i > 0) doms += ",";
        doms += jstr(d.name) + ":" + jstr(hex16_fixed(h));
    }
    doms += "}";
    return "{\"readable\":true,\"root\":" + jstr(hex64(root)) + ",\"overall\":" + jstr(hex16_fixed(overall)) + ",\"domains\":" + doms + "}";
}

}  // namespace

std::string jstr(const std::string& s) {
    std::string out = "\"";
    for (const unsigned char ch : s) {
        if (ch == '"' || ch == '\\') {
            out += '\\';
            out += static_cast<char>(ch);
        } else if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else if (ch == '\t') out += "\\t";
        else if (ch < 0x20) out += ' ';
        else out += static_cast<char>(ch);
    }
    return out + "\"";
}

std::string jnum(double v) {
    if (!std::isfinite(v)) return "0";
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    return buf;
}

const char* b2s(bool v) { return v ? "true" : "false"; }

std::string field_raw(const std::string& s, const char* key) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos || (p = s.find(':', p + k.size())) == std::string::npos) return {};
    for (++p; p < s.size() && (s[p] == ' ' || s[p] == '\t'); ++p) {}
    std::string out;
    if (p < s.size() && s[p] == '"') {
        for (size_t e = p + 1; e < s.size() && s[e] != '"'; ++e) {
            if (s[e] == '\\' && e + 1 < s.size()) {
                ++e;
                if (s[e] == 'n') out += '\n';
                else if (s[e] == 'r') out += '\r';
                else if (s[e] == 't') out += '\t';
                else out += s[e];
                continue;
            }
            out += s[e];
        }
        return out;
    }
    for (; p < s.size() && s[p] != ',' && s[p] != '}' && s[p] != ' ' && s[p] != '\t'; ++p) out += s[p];
    return out;
}

bool field_double(const std::string& line, const char* key, double* out) {
    const std::string tok = field_raw(line, key);
    if (tok.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(tok.c_str(), &end);
    if (!end || end == tok.c_str() || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

bool field_int(const std::string& line, const char* key, int64_t* out) {
    const std::string tok = field_raw(line, key);
    if (tok.empty()) return false;
    char* end = nullptr;
    const long long v = std::strtoll(tok.c_str(), &end, 10);
    if (!end || end == tok.c_str()) return false;
    *out = static_cast<int64_t>(v);
    return true;
}

bool field_bool(const std::string& line, const char* key, bool* out) {
    const std::string tok = field_raw(line, key);
    if (tok == "true" || tok == "1") { *out = true; return true; }
    if (tok == "false" || tok == "0") { *out = false; return true; }
    return false;
}

bool stage_is_up(uint64_t base) {
    const uint64_t pm = guest::deref(base + L::kPlayerManager);
    if (!pm || !guest::ok(pm + L::kManagerKind2, 8 * L::kManagerKind2Count)) return false;
    const uint64_t own = guest::rd<uint64_t>(pm + L::kManagerPlayer);
    if (!live_actor(own)) return false;
    const uint64_t gs = guest::deref(base + L::kGameState);
    if (!gs || !guest::ok(gs, L::kStateSaveReady + 1)) return false;
    const bool save_ready = guest::rd<uint8_t>(gs + L::kStateSaveReady) != 0;
    const bool loading = (guest::rd<uint8_t>(gs + L::kPadGateFlags) & L::kPadGateBit) != 0;
    return save_ready && !loading;
}

uint8_t current_area(uint64_t base) {
    const uint64_t gs = guest::deref(base + L::kGameState);
    return (gs && guest::ok(gs + L::kStateStage, 1)) ? guest::rd<uint8_t>(gs + L::kStateStage) : 0;
}

bool title_name_missing(::Ctx* c, uint64_t base) {
    const uint64_t save = guest::deref(base + L::kSaveRoot);
    const uint64_t ui_owner = guest::deref(base + L::kUiOwner);
    if (!save || !ui_owner) return false;
    return (guest::call(c, base + L::kTitleNameMissing, 0) & 1) != 0;
}

void probes_install(HookSet& hooks, uint64_t base, bool allow_world_mut) {
    ControlState& cs = ctrl();
    cs.allow_mut = allow_world_mut;
    cs.time_frozen.store(false, std::memory_order_relaxed);
    cs.time_dirty.store(false, std::memory_order_relaxed);
    cs.weather_locked.store(false, std::memory_order_relaxed);
    cs.npc_hold.store(false, std::memory_order_relaxed);
    if (allow_world_mut) {
        hooks.add_entry(base + L::kResidentUpdate, &hook_npc_hold);
        hooks.add_entry(base + L::kCreatureAiTick, &hook_npc_hold);
        hooks.add_entry(base + L::kWeatherTick, &hook_weather_lock);
    }
}

void probes_remove() {
    ControlState& cs = ctrl();
    cs.time_frozen.store(false, std::memory_order_relaxed);
    cs.weather_locked.store(false, std::memory_order_relaxed);
    cs.npc_hold.store(false, std::memory_order_relaxed);
}

void probes_game_frame(::Ctx* c, uint64_t base) {
    ControlState& cs = ctrl();
    if (!cs.allow_mut || !cs.time_frozen.load(std::memory_order_relaxed) || !stage_is_up(base)) return;
    const uint64_t root = guest::deref(base + L::kSaveRoot);
    if (!root || !guest::ok(root + L::kDaytime, 4) || !guest::ok(root + L::kClockState, 1)) return;
    guest::wr<uint8_t>(root + L::kClockState, L::kClockFastForward);
    guest::wr<float>(root + L::kDaytime, cs.frozen_daytime.load(std::memory_order_relaxed));
    if (cs.time_dirty.exchange(false, std::memory_order_relaxed)) {
        const uint64_t env = guest::deref(base + L::kEnvironment);
        if (env && guest::ok(env + L::kEnvClock, 0x20))
            guest::call(c, base + L::kZoneUpdate, env + L::kEnvClock);
    }
}

bool dispatch_probe(::Ctx* c, uint64_t base, const Role& role, const std::string& method, const std::string& line, bool* ok_out,
                    std::string* reply_out) {
    if (method == "pos") {
        int64_t slot = 0;
        field_int(line, "slot", &slot);
        *reply_out = build_pos(base, role, static_cast<int>(slot));
        *ok_out = true;
        return true;
    }
    if (method == "bag") {
        *reply_out = build_bag(base);
        *ok_out = true;
        return true;
    }
    if (method == "ui.screen") {
        *reply_out = build_ui_screen(c, base, role);
        *ok_out = true;
        return true;
    }
    if (method == "talk.text") {
        *reply_out = build_talk_text(c, base, role);
        *ok_out = true;
        return true;
    }
    if (method == "npcs") {
        *reply_out = build_npcs(base);
        *ok_out = true;
        return true;
    }
    if (method == "target") {
        *reply_out = build_target(base, role);
        *ok_out = true;
        return true;
    }
    if (method == "ability") {
        *reply_out = build_ability(base);
        *ok_out = true;
        return true;
    }
    if (method == "r_digest") {
        *reply_out = build_r_digest(base);
        *ok_out = true;
        return true;
    }
    if (method == "wall.violations") {
        if (role.wall_violations) {
            *ok_out = role.wall_violations(reply_out);
        } else {
            *reply_out = "{\"armed\":false,\"logic_wall_instrumented\":false,\"write_violations\":0,\"logic_violations\":0,\"total\":0,\"entries\":[]}";
            *ok_out = true;
        }
        return true;
    }
    if (method == "tp") {
        if (!role.allow_world_mut) {
            if (role.on_logic_violation) role.on_logic_violation("bridge tp attempted on world_client", 0);
            *reply_out = "tp is server/solo only (forbidden on terminal client)";
            *ok_out = false;
            return true;
        }
        double x = 0, y = 0, z = 0, yaw = 0;
        if (!field_double(line, "x", &x) || !field_double(line, "y", &y) || !field_double(line, "z", &z)) {
            *reply_out = "tp requires numeric x, y, z";
            *ok_out = false;
            return true;
        }
        const bool have_yaw = field_double(line, "yaw", &yaw);
        int64_t slot = 0;
        field_int(line, "slot", &slot);
        const float pos[3] = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
        if (role.server_tp && slot > 0) {
            std::string msg;
            *ok_out = role.server_tp(static_cast<unsigned>(slot), pos, static_cast<float>(yaw), &msg);
            *reply_out = *ok_out ? ("{\"slot\":" + std::to_string(slot) + ",\"message\":" + jstr(msg) + "}") : msg;
            return true;
        }
        const uint64_t pm = guest::deref(base + L::kPlayerManager);
        if (!pm || slot < 0 || slot >= static_cast<int64_t>(L::kManagerPlayers)) {
            *reply_out = "player manager unavailable or invalid slot";
            *ok_out = false;
            return true;
        }
        const uint64_t p = guest::rd<uint64_t>(pm + L::kManagerPlayer + 8ull * static_cast<uint64_t>(slot));
        if (!live_actor(p)) {
            *reply_out = "no player actor in slot";
            *ok_out = false;
            return true;
        }
        const float p4[4] = {pos[0], pos[1], pos[2], 1.0f};
        const uint64_t sp = guest::scratch(c);
        guest::wr<uint64_t>(sp, 0);
        std::memcpy(reinterpret_cast<void*>(sp + 0x10), p4, 16);
        guest::call_n<8>(c, base + L::kWarpPlayer, {p, sp + 0x10, 0, 1, 1, 1, 0, 0}, sp);
        if (have_yaw) {
            const uint64_t set_hdg = guest::rd<uint64_t>(guest::rd<uint64_t>(p) + L::kActorSetHeading);
            guest::call_nf<1, 1>(c, set_hdg, {p}, {static_cast<float>(yaw)}, nullptr, sp);
        }
        NXLOG_I(kTag, "Test bridge tp: slot %lld -> (%.2f, %.2f, %.2f) yaw=%.2f", static_cast<long long>(slot), pos[0], pos[1], pos[2], yaw);
        *reply_out = "{\"slot\":" + std::to_string(slot) + ",\"x\":" + jnum(pos[0]) + ",\"y\":" + jnum(pos[1]) + ",\"z\":" + jnum(pos[2]) + "}";
        *ok_out = true;
        return true;
    }
    if (method == "time.freeze") {
        if (!role.allow_world_mut) {
            if (role.on_logic_violation) role.on_logic_violation("bridge time.freeze attempted on world_client", 0);
            *reply_out = "time.freeze is server/solo only (forbidden on terminal client)";
            *ok_out = false;
            return true;
        }
        bool frozen = true;
        field_bool(line, "frozen", &frozen);
        double dt = 43200.0;
        if (field_double(line, "daytime", &dt)) {
            ctrl().frozen_daytime.store(static_cast<float>(dt), std::memory_order_relaxed);
        } else if (field_double(line, "hour", &dt)) {
            ctrl().frozen_daytime.store(static_cast<float>(dt * 3600.0), std::memory_order_relaxed);
        } else if (const uint64_t root = guest::deref(base + L::kSaveRoot); root && guest::ok(root + L::kDaytime, 4)) {
            ctrl().frozen_daytime.store(guest::rd<float>(root + L::kDaytime), std::memory_order_relaxed);
        }
        ctrl().time_frozen.store(frozen, std::memory_order_relaxed);
        ctrl().time_dirty.store(true, std::memory_order_relaxed);
        if (!frozen) {
            if (const uint64_t root = guest::deref(base + L::kSaveRoot); root && guest::ok(root + L::kClockState, 1))
                guest::wr<uint8_t>(root + L::kClockState, 0);
        } else {
            probes_game_frame(c, base);
        }
        NXLOG_I(kTag, "Test bridge time.freeze: frozen=%d daytime=%.1f", frozen ? 1 : 0, ctrl().frozen_daytime.load());
        *reply_out = "{\"frozen\":" + std::string(b2s(frozen)) + ",\"daytime\":" + jnum(ctrl().frozen_daytime.load()) + "}";
        *ok_out = true;
        return true;
    }
    if (method == "weather") {
        if (!role.allow_world_mut) {
            if (role.on_logic_violation) role.on_logic_violation("bridge weather attempted on world_client", 0);
            *reply_out = "weather is server/solo only (forbidden on terminal client)";
            *ok_out = false;
            return true;
        }
        int64_t id = 1;
        field_int(line, "id", &id);
        bool lock = true;
        field_bool(line, "lock", &lock);
        if (id < 1 || id > 5) {
            *reply_out = "weather id must be 1..5";
            *ok_out = false;
            return true;
        }
        ctrl().weather_locked.store(lock, std::memory_order_relaxed);
        if (role.server_weather) {
            std::string msg;
            *ok_out = role.server_weather(static_cast<unsigned>(id), lock, &msg);
            *reply_out = *ok_out ? ("{\"id\":" + std::to_string(id) + ",\"lock\":" + b2s(lock) + ",\"message\":" + jstr(msg) + "}") : msg;
            return true;
        }
        const uint64_t env = guest::deref(base + L::kEnvironment);
        if (!env || !guest::ok(env + L::kEnvWeather, 0x50)) {
            *reply_out = "environment not ready";
            *ok_out = false;
            return true;
        }
        guest::call_nf<3, 2>(c, base + L::kSetWeather, {env + L::kEnvWeather, static_cast<uint64_t>(id), static_cast<uint64_t>(lock ? 1 : 0)},
                             {0.f, -1.f}, nullptr, guest::scratch(c));
        NXLOG_I(kTag, "Test bridge weather: id=%lld lock=%d", static_cast<long long>(id), lock ? 1 : 0);
        *reply_out = "{\"id\":" + std::to_string(id) + ",\"lock\":" + b2s(lock) + "}";
        *ok_out = true;
        return true;
    }
    if (method == "npc.hold") {
        if (!role.allow_world_mut) {
            if (role.on_logic_violation) role.on_logic_violation("bridge npc.hold attempted on world_client", 0);
            *reply_out = "npc.hold is server/solo only (forbidden on terminal client)";
            *ok_out = false;
            return true;
        }
        bool frozen = true;
        field_bool(line, "frozen", &frozen);
        ctrl().npc_hold.store(frozen, std::memory_order_relaxed);
        NXLOG_I(kTag, "Test bridge npc.hold: frozen=%d", frozen ? 1 : 0);
        *reply_out = "{\"frozen\":" + std::string(b2s(frozen)) + "}";
        *ok_out = true;
        return true;
    }
    if (method == "bag.give") {
        if (!role.allow_world_mut) {
            if (role.on_logic_violation) role.on_logic_violation("bridge bag.give attempted on world_client", 0);
            *reply_out = "bag.give is server/solo only (forbidden on terminal client)";
            *ok_out = false;
            return true;
        }
        int64_t slot = 0, item = 1, count = 1;
        field_int(line, "slot", &slot);
        field_int(line, "item", &item);
        field_int(line, "count", &count);
        if (item <= 0 || count <= 0 || count > 99) {
            *reply_out = "bag.give requires item>0 and count 1..99";
            *ok_out = false;
            return true;
        }
        if (role.server_give) {
            std::string msg;
            *ok_out = role.server_give(static_cast<unsigned>(slot), static_cast<uint32_t>(item), static_cast<uint8_t>(count), &msg);
            *reply_out = *ok_out ? ("{\"slot\":" + std::to_string(slot) + ",\"item\":" + std::to_string(item) + ",\"count\":" + std::to_string(count) +
                                    ",\"message\":" + jstr(msg) + "}")
                                 : msg;
            return true;
        }
        const uint64_t root = guest::deref(base + L::kSaveRoot);
        if (!root) {
            *reply_out = "save root not ready";
            *ok_out = false;
            return true;
        }
        const uint64_t bag_base = root + L::kSaveCommon + L::kBagOffline;
        int placed = -1;
        for (uint32_t i = 0; i < L::kBagSlots; ++i) {
            const uint64_t a = bag_base + static_cast<uint64_t>(i) * items::kSlotSize + items::kSlotPayload;
            const uint64_t payload = guest::rd<uint64_t>(a);
            const uint32_t cur_item = items::id_of(payload);
            const uint32_t cur_cnt = items::count_of(payload);
            if (cur_item == static_cast<uint32_t>(item) && cur_cnt > 0 && cur_cnt < 99) {
                const uint32_t next_cnt = std::min<uint32_t>(99, cur_cnt + static_cast<uint32_t>(count));
                guest::wr<uint64_t>(a, (payload & 0xffffffffULL) | (static_cast<uint64_t>(next_cnt) << 32));
                placed = static_cast<int>(i);
                break;
            }
        }
        if (placed < 0) {
            for (uint32_t i = 0; i < L::kBagSlots; ++i) {
                const uint64_t a = bag_base + static_cast<uint64_t>(i) * items::kSlotSize + items::kSlotPayload;
                const uint64_t payload = guest::rd<uint64_t>(a);
                if (items::id_of(payload) == 0 || items::count_of(payload) == 0) {
                    guest::wr<uint64_t>(a, static_cast<uint64_t>(static_cast<uint32_t>(item) & 0x1fffu) |
                                               (static_cast<uint64_t>(static_cast<uint32_t>(count)) << 32));
                    placed = static_cast<int>(i);
                    break;
                }
            }
        }
        if (placed < 0) {
            *reply_out = "bag full";
            *ok_out = false;
            return true;
        }
        guest::call(c, base + L::kItemBarRefresh, 0);
        NXLOG_I(kTag, "Test bridge bag.give: slot=%d item=%lld count=%lld", placed, static_cast<long long>(item), static_cast<long long>(count));
        *reply_out = "{\"slot\":" + std::to_string(placed) + ",\"item\":" + std::to_string(item) + ",\"count\":" + std::to_string(count) + "}";
        *ok_out = true;
        return true;
    }
    if (method == "camera.set") {
        if (!role.has_renderer) {
            *reply_out = "camera.set requires renderer";
            *ok_out = false;
            return true;
        }
        const uint64_t cm = guest::deref(guest::deref(base + L::kGotCameraMgr));
        const uint64_t cam = cm ? (cm + L::kCamMgrFollow0) : 0;
        if (!cam || !guest::ok(cam, L::kCamOffSnap + 1)) {
            *reply_out = "follow camera not ready";
            *ok_out = false;
            return true;
        }
        const float prev_dist = guest::rd<float>(cam + L::kCamOffDist);
        const uint32_t prev_preset = guest::rd<uint32_t>(cam + L::kCamOffPreset);
        double yaw = static_cast<double>(guest::rd<float>(cam + L::kCamOffYaw));
        double pitch = static_cast<double>(guest::rd<float>(cam + L::kCamOffPitch));
        field_double(line, "yaw", &yaw);
        field_double(line, "pitch", &pitch);
        const float fy = static_cast<float>(yaw);
        const float fp = static_cast<float>(pitch);
        guest::wr<float>(cam + L::kCamOffYaw, fy);
        guest::wr<float>(cam + L::kCamOffPitch, fp);
        guest::wr<float>(cam + L::kCamOffTwinYaw, fy);
        guest::wr<float>(cam + L::kCamOffTwinPitch, fp);
        guest::wr<uint8_t>(cam + L::kCamOffManual, 1);
        guest::wr<float>(cam + L::kCamOffIdle, 0.0f);
        double dist = 0.0;
        if (field_double(line, "dist", &dist) && dist > 50.0) {
            const float fd = static_cast<float>(dist);
            guest::wr<float>(cam + L::kCamOffDist, fd);
            guest::wr<float>(cam + L::kCamOffDistTgt, fd);
            guest::wr<float>(cam + L::kCamOffDistBase, fd);
        }
        int64_t preset = -1;
        if (field_int(line, "preset", &preset) && preset >= 0 && preset <= 4) {
            guest::wr<uint32_t>(cam + L::kCamOffPreset, static_cast<uint32_t>(preset));
        }
        guest::wr<uint8_t>(cam + L::kCamOffSnap, 1);
        char buf[192];
        std::snprintf(buf, sizeof buf, "{\"yaw\":%.4f,\"pitch\":%.4f,\"dist\":%.2f,\"preset\":%u,\"prev_dist\":%.2f,\"prev_preset\":%u}",
                      fy, fp, guest::rd<float>(cam + L::kCamOffDist), guest::rd<uint32_t>(cam + L::kCamOffPreset), prev_dist, prev_preset);
        *reply_out = buf;
        *ok_out = true;
        return true;
    }
    return false;
}

}  // namespace nxrt::games::pkp::test_bridge
