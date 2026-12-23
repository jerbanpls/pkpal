// SPDX-License-Identifier: GPL-3.0-or-later
// The Cheats tab's weather (pkp_weather.h). No hooks: it does what the game's own weather commands do (main 3.0.0, static reading).
//
//  * W = *(main + kEnvironment) + kEnvWeather. kSetWeather(W, id, lock, s0 0, s1 -1) writes save root + kWeatherId and draws it at once.
//    Lock bit 0 set also sets kWeatherLocked in the u32 at save root + kStageFlags (m_flags). Lock 0 only leaves that bit as it is, so it
//    does not give a locked weather back.
//  * While the bit is set the game's weather tick 0x2127e4 and its event roll 0x20f560 leave the weather alone.
//  * The game's own scripts (0x132fac, 0x13de64) hold weather `id` with kSetWeather(W, id, 1, 0, s1), and for id 0 give it back: they clear
//    the bit, then roll a new weather for the place the player is in: kRollWeather(W, kWeatherPlace(), s0 0). The release here is that one.
//  * Ids: 3 is rain; 1, 2 and 4 are clear.
//
// m_flags is saved with m_weatherEffect (0x6436f8, 0x643bd8), so a held weather outlives this session. held() therefore reads the game
// instead of remembering: it is Game at the title and in any save (or area) whose weather is not locked, and a save written while a
// weather was held shows it again, so that the player can still give it back. The game's own scripts use the same lock, and nothing tells
// whose it is, so the Cheats tab asks before it touches one that is not ours().
#include "world/pkp_weather.h"

#include "core/pkp_game_version.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "input/pkp_aim.h"
#include "nxrt/game.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::weather {

namespace {

constexpr const char* kTag = "pkp";
constexpr uint64_t kStageFlags = 0x1400af8;            // save root + : u32 m_flags, saved beside m_weatherEffect (kWeatherId)
constexpr uint32_t kWeatherLocked = 2;                 // m_flags: the game does not change the weather
constexpr uint64_t kRollWeather = M(0x20f180);         // (W, u8 place, s0 delay): picks a weather from the place's odds and sets it; ignores the lock
constexpr uint64_t kWeatherPlace = M(0x212e88);        // () -> u8 the weather place the player is in; 0: none (the roll then changes nothing)
constexpr uint8_t kClearId = 1, kRainId = 3;

bool g_ours = false;   // the lock is set()'s (the game thread)

const char* name(Kind k) { return k == Kind::Clear ? "clear" : k == Kind::Rain ? "rain" : "the game's own"; }

uint64_t save_root() { return guest::deref(game::info().main_base + layout::kSaveRoot); }
bool locked(uint64_t save) {
    uint32_t flags = 0;
    return guest::read(save + kStageFlags, flags) && (flags & kWeatherLocked);
}

}  // namespace

cheats::Result set(::Ctx* c, Kind k) {
    const uint64_t save = cheats::save(c, "weather");
    if (!save) return cheats::Result::Refused;
    const uint64_t base = game::info().main_base;
    const uint64_t env = guest::deref(base + layout::kEnvironment);
    if (!env || !guest::ok(env + layout::kEnvWeather, 0x50) || !guest::ok(save + layout::kWeatherId, 1) || !guest::ok(save + kStageFlags, 4)) {
        NXLOG_W(kTag, "weather: %s asked, but the game's weather was not found", name(k));
        return cheats::Result::Refused;
    }
    const uint64_t w = env + layout::kEnvWeather, sp = guest::scratch(c);
    const uint8_t before = guest::rd<uint8_t>(save + layout::kWeatherId);
    const uint32_t flags = guest::rd<uint32_t>(save + kStageFlags);
    if (k == Kind::Game ? !(flags & kWeatherLocked) : held() == k) return cheats::Result::Nothing;
    unsigned place = 0;
    if (k == Kind::Game) {
        guest::wr<uint32_t>(save + kStageFlags, flags & ~kWeatherLocked);
        place = guest::call_n<1>(c, base + kWeatherPlace, {0}, sp) & 0xff;
        guest::call_nf<2, 1>(c, base + kRollWeather, {w, place}, {0.f}, nullptr, sp);
    } else {
        guest::call_nf<3, 2>(c, base + layout::kSetWeather, {w, k == Kind::Rain ? kRainId : kClearId, 1}, {0.f, -1.f}, nullptr, sp);
    }
    g_ours = k != Kind::Game;
    NXLOG_I(kTag, "weather: %s asked: id %u -> %u, locked %d -> %d (place %u)", name(k), before, guest::rd<uint8_t>(save + layout::kWeatherId),
            (flags & kWeatherLocked) != 0, locked(save), place);
    return cheats::Result::Done;
}

Kind held() {
    if (!aim::player_live()) return Kind::Game;   // the title: the save root is there too
    const uint64_t save = save_root();
    uint8_t id = 0;
    if (!save || !locked(save) || !guest::read(save + layout::kWeatherId, id)) return Kind::Game;
    return id == kRainId ? Kind::Rain : id >= 1 && id <= 4 ? Kind::Clear : Kind::Game;
}

bool ours() { return g_ours && held() != Kind::Game; }

}  // namespace nxrt::games::pkp::weather
