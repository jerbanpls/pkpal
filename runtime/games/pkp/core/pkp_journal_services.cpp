// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the journal's services watcher (pkp_journal_watch.h): creature work and NPC services, Link Play's request queue,
// requests, the shop's stock and the discovery setters. The hooks and polls live in pkp_journal_services_{queue,work,requests,shop,
// discovery}.cpp (one job each, sharing pkp_journal_services_internal.h); this file is the table that registers them. Every site's
// word is the first instruction of its function (a midhook's: the instruction it runs before), checked on its own at start.
#include "core/pkp_journal_services_internal.h"

namespace nxrt::games::pkp::journal {

namespace {

using namespace services;

constexpr WatchSite kSites[] = {
    // Link Play's request queue
    {{M(0x22c5e4), 0xf001a5a8u, true}, &on_queue_receive, "queue-receive 0x22c5e4"},   // adrp x8, 0x3561000
    {{M(0x22c6b8), kPacibsp, true}, &on_queue_send, "queue-send 0x22c6b8"},
    {{M(0x22d700), 0xd001a5a8u, true}, &on_record_send, "talk-end-send 0x22d700"},      // adrp x8, 0x3561000 (co-op's site too)
    {{M(0x2315e0), kPacibsp, true}, &on_host_apply, "talk-end-apply 0x2315e0"},
    // creature work
    {{M(0x4d3280), 0xf0018928u, true}, &on_talk_end, "talk-end 0x4d3280"},   // adrp x8, 0x35fa000 (3.0.0 tests its global before the prologue)
    {{M(0x4e52ac), 0x79400008u, true}, &on_service_offer, "service-offer 0x4e52ac"},    // ldrh w8, [x0]
    {{M(0x4edc40), 0x79400008u, true}, &on_service_start, "service-start 0x4edc40"},    // ldrh w8, [x0]
    {{M(0x381b24), kPacibsp, true}, &on_job_start, "job-start 0x381b24"},
    {{M(0x348880), kPacibsp, true}, &on_work_press, "work-talk 0x348880"},              // the talk watcher's site too
    // requests
    {{M(0x6a25c4), 0x39002115u, false}, &on_general_state, "general-state 0x6a25c4"},   // strb w21, [x8, #8]
    {{M(0x6a266c), 0x39002115u, false}, &on_general_state, "general-state 0x6a266c"},   // strb w21, [x8, #8] (stage 0x11 copy)
    {{M(0x6906ec), 0xb4000040u, false}, &on_goal_unique, "goal-count 0x6906ec"},        // cbz x0, 0x618594
    {{M(0x69ae68), 0xb4000040u, false}, &on_goal_general, "goal-count 0x69ae68"},       // cbz x0, 0x621bf0
    {{M(0x691f54), kPacibsp, true}, &on_friendship, "friendship 0x691f54"},
    // the shop
    {{M(0x6c0a84), kPacibsp, true}, &on_stock_get, "stock-get 0x6c0a84"},
    {{M(0x6c0d08), kPacibsp, true}, &on_stock_set, "stock-set 0x6c0d08"},
    {{M(0xf7e278), kPacibsp, true}, &on_shop_grant, "shop-grant 0xf7e278"},
    {{M(0xf7cae0), kPacibsp, true}, &on_offline_row, "shop-row 0xf7cae0"},
    // discovery setters
    {{M(0xb7c084), 0x51000408u, true}, &on_dex_bit0, "dex-bit0 0xb7c084"},              // sub w8, w0, #1
    {{M(0xb7c1a8), kPacibsp, true}, &on_dex_bit1, "dex-bit1 0xb7c1a8"},
    {{M(0xb7c2b8), kPacibsp, true}, &on_dex_bit2, "dex-bit2 0xb7c2b8"},
    {{M(0xb7c39c), kPacibsp, true}, &on_dex_bit3, "dex-bit3 0xb7c39c"},
    {{M(0xb7acbc), kPacibsp, true}, &on_habitat_found, "habitat-found 0xb7acbc"},
    {{M(0xb7be00), kPacibsp, true}, &on_habitat_scene, "habitat-scene 0xb7be00"},
    {{M(0x315e20), kPacibsp, true}, &on_recipe_learn, "recipe-learn 0x315e20"},
    {{M(0x3f9cb0), kPacibsp, true}, &on_move_learn, "move-learn 0x3f9cb0"},
    {{M(0x3248e0), kPacibsp, true}, &on_emote_learn, "emote-learn 0x3248e0"},
    {{M(0x629dc8), 0x37380160u, true}, &on_building_set, "building-set 0x629dc8"},      // tbnz w0, #7, 0x5c0500
    // wild creature appearance, placement notice
    {{M(0x134f28), kPacibsp, true}, &on_wild_pop, "wild-pop 0x134f28"},
    {{M(0x147fec), 0x12003c29u, true}, &on_placed_notice, "placement-notice 0x147fec"},   // and w9, w1, #0xffff
};

void game_frame(::Ctx* c, bool in_game) {
    queue_frame(c, in_game);
    work_frame(c, in_game);
    requests_frame(c, in_game);
    shop_frame(c, in_game);
    discovery_frame(c, in_game);
}

void reset() {
    queue_reset();
    work_reset();
    requests_reset();
    shop_reset();
    discovery_reset();
}

}  // namespace

const Watcher kServicesWatcher = {"services", kSites, sizeof kSites / sizeof kSites[0], &game_frame, &reset};

}  // namespace nxrt::games::pkp::journal
