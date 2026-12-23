// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the session layer (modding-docs world-server/PLAN.md sections 3.5, 8). Listens on the world link, checks each hello
// (exact build, password, UUID), binds the player's UUID to a player slot and tracks joins, leaves and drops, each logged with its
// reason. Player slots are the PM slots, taken in the order 1, 2, 3, 0 (D3: up to 4): slots 1..3 get a body made for the player
// (pkp_world_bodies.h); slot 0 is the server's own body (G0.1-RUNTIME.md), which a 4th player takes as it is and leaves as an idle body.
// The PM slot is also the player's member index, so a client knows which of the server's players it is. A player whose connection drops
// (timeout, stall) keeps the slot for kHoldSeconds, so a rejoin with the same UUID gets it back; a clean quit frees it at once.
// Every join (and rejoin) is answered, after the welcome, with the join snapshot (pkp_world_snapshot.h) on the reliable channel; a server
// that cannot make one closes the connection (kByeNoSnapshot).
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "nxrt/world_link.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_backups.h"
#include "world/server/pkp_world_snapshot.h"
#include "world/server/pkp_world_travel_vote.h"
#include "world/shared/pkp_world_bag.h"
#include "world/shared/pkp_world_dream.h"
#include "world/shared/pkp_world_trip.h"

namespace nxrt::games::pkp::world::server {

inline constexpr int kPlayerSlots = 4;                                 // PM slots 0..3
inline constexpr std::array<int, kPlayerSlots> kSeatOrder = {1, 2, 3, 0};   // slot 0 (the server's body) last
inline constexpr size_t kCellRowsPerMessage = 1024;                   // a CellDelta's u16 row count, and a reliable message's size
inline constexpr double kHoldSeconds = 30.0;                          // PLAN 8: a dropped player's slot waits this long for a rejoin
inline constexpr double kAbsentSeconds = 3.0;                         // a placed player with no position this long is hidden (Slot::absent)

struct Config {
    uint16_t port = 0;
    int max_players = 4;        // [pkp] world_max_players
    std::string password;       // empty: none
    int autosave_minutes = 10;  // [pkp] world_autosave_minutes (0: off)
    int backup_every = 6;       // [pkp] world_backup_every (0: manual only)
    int backups_kept = 10;      // [pkp] world_backups_kept (>= 1)
    std::string relay_address;  // [pkp] world_relay (empty: direct UDP)
    std::string server_id;      // [pkp] world_server_id
};

class Server {
public:
    // Binds the port. False with *err (logged by the caller).
    bool start(const Config& cfg, uint64_t main_base, std::string* err);
    // Main thread, once a frame: handshakes, leaves, messages, held slots running out, the periodic status line. ticks: the game
    // frames counted so far (the sim tick).
    void frame(double now_s, uint64_t ticks);
    // Goodbye to every player (code, text) and the port closes.
    void stop(uint16_t code, const std::string& text);
    // P4: a console stop saves the world first (the changed cells live in the game's save): begin_stop asks the save, stop_ready is
    // true once it is written or failed, or kStopSaveSeconds passed (logged). The launcher's STOP_TIMEOUT (world_server.rs) depends on
    // this value and must stay slightly above it so a stop never kills the server mid-save.
    static constexpr double kStopSaveSeconds = 60.0;
    void begin_stop();
    bool stop_ready() const;

    // The console's answers (one line per player / one block).
    std::vector<std::string> list_lines() const;
    std::vector<std::string> status_lines() const;
    int players() const;
    // Console: removes the connected player whose name (case-insensitive) or UUID start is `who`; the answer line.
    std::string kick(const std::string& who);
    // Console `tpnpc` (rig aid): the resident goes in front of the player in `slot`, by the heading its positions carry; the answer line.
    std::string place_resident(unsigned chara, unsigned slot);
    // Console `tp` (rig aid, P6d): the player in `slot` gets a Place to that spot (its client warps its own avatar there, as at a
    // join); the answer line.
    std::string place_player(unsigned slot, const float pos[3], float heading);
    // Console: the world is saved now (the game's autosave into the world folder); the answer line. The result comes later as a note.
    std::string save();
    // Console: saves the world and then copies the world folder into world-server/backups/<timestamp>/ (pkp_world_backups.h).
    std::string backup();
    // Lines for the console that came later (a save's result); emptied.
    std::vector<std::string> take_notes();
    // P7 console `travel` / `travelgate`: the move goes to the players' vote like a player's request; the answer line.
    std::string travel(const trip::Move& m);
    // H8 console `dream <seed> [theme] [themed]` / `dream leave`: Dream Island trips through the same O1 travel vote.
    std::string dream_enter(uint32_t seed, uint16_t theme, uint8_t themed);
    std::string dream_leave();

    // P7 area travel (pkp_world_server_travel.cpp): D2, the whole server moves; the vote (O1), the server's move, the clients' follow.
    static constexpr double kTravelSnapshotSeconds = 90.0;   // arrived -> the new area's save files packed
    static constexpr double kTravelReadySeconds = 240.0;     // Go -> the client's Ready (its own area load); else it is dropped (held)
    static constexpr float kTravelSpacing = 70.0f;           // players stand this far apart beside the arrival (as the bodies)

private:
    struct Slot {
        enum State : uint8_t { Free, Connected, Held } state = Free;
        std::string uuid, name, peer;
        nxrt::world_link::ConnId conn = 0;
        double since_s = 0;      // joined (Connected) or dropped (Held)
        uint32_t joins = 0;      // this UUID's joins into this slot since the server started
        bool awaiting = false;   // connected, the join snapshot not sent yet
        double asked_s = 0;      // when the snapshot was asked for this slot
        bool streaming = false;  // the snapshot is sent: entities, players and time go to this player
        // the player's own position (D1): received, applied, the newest sequence, first / last arrival
        uint64_t pos_rx = 0, pos_rx_logged = 0, pos_stale = 0;
        uint32_t pos_seq = 0;
        double pos_first_s = 0, pos_last_s = 0;
        float pos[3] = {};
        float heading = 0;       // the heading its positions carry (a remote body's own heading field is not kept up)
        uint8_t pos_flags = 0;
        // P3: the client says it is placed (the Place applied, or nothing to restore); before that its positions are the boot's spawn
        // point and neither drive its body nor change its record
        bool placed = false;
        uint64_t unplaced_rx = 0, jumps = 0;
        bool have_last = false;
        float last[3] = {};
        uint64_t state_tx = 0, reliable_tx = 0;   // entity datagrams and reliable entity / time messages sent
        uint64_t state_bytes = 0, rows_tx = 0;    // entity state bytes and rows sent (per second in the stream line)
        std::map<uint32_t, proto::EntityRow> sent;   // per (kind << 16 | key): the row this player last got (deltas)
        double full_s = 0;                           // the last full refresh (every row, for loss recovery)
        // P7: in an area move (Begin .. its Done): no stream, its positions are dropped; go_s when its Go was sent (0: not yet)
        bool travelling = false;
        double go_s = 0;
        // no position for kAbsentSeconds: its body is hidden and its followers released until its next position
        bool absent = false;
        double absent_s = 0;
        uint64_t travel_pos_dropped = 0;
    };
    // P7 (pkp_world_server_travel.cpp)
    enum class TravelState : uint8_t { None, Voting, Moving, Packing, Following };
    void on_travel(Slot& s, const uint8_t* body, size_t n);
    void travel_frame();
    // A move asked (requester: the PM slot, or proto::kTravelByServer); refused with a line (and a Cancel to a player who asked) or voted on.
    std::string travel_request(const trip::Move& m, proto::TravelReason reason, uint8_t requester, const std::string& who,
                               const dream::State& dream_state = {});
    void travel_begin();
    void travel_send(Slot& s, proto::Travel t);
    void travel_end_all(const std::string& why);   // a move that cannot finish: every travelling player is dropped (held) with why
    bool travel_snapshot(const snapshot::Result& r);   // the arrival's save: Go to every travelling player; true when it was that save
    bool travel_holds_joins() const { return tstate_ == TravelState::Moving || tstate_ == TravelState::Packing; }
    void travel_ready(Slot& s);
    TravelState tstate_ = TravelState::None;
    travel_vote::Vote vote_;
    uint32_t travel_id_ = 0;
    proto::Travel tmove_;      // the move being voted on / made (its id, filer, stage, index, w, reason, requester)
    std::string tasker_;
    double tstate_s_ = 0, tlog_s_ = 0;
    float tat_[3] = {};
    float theading_ = 0;
    uint32_t tgen_ = 0;
    std::shared_ptr<const std::vector<uint8_t>> tbody_;   // the new area's Snapshot body (Go)
    void on_snapshot();          // a finished world save: sent to every player awaiting one
    void stream();               // entities, players and time to every streaming player (entities::take)
    void start_stream(Slot& s, uint32_t gen);  // the full picture to a player whose snapshot (of save ask `gen`) just went
    void on_position(Slot& s, const uint8_t* body, size_t n);
    void on_intent(Slot& s, const uint8_t* body, size_t n);           // P4: to the actions (pkp_world_actions.h); P5a talks to talks
    void on_answer(Slot& s, const uint8_t* body, size_t n);           // P5a: to the talks (pkp_world_talks.h)
    void world_deltas();   // P4: cells, ground items and bags the actions changed; P6a: field deltas, player data (server_deltas.cpp)
    void game_deltas();    // P6a: the shared regions' field deltas and the players' own data (pkp_world_server_deltas.cpp)
    void send_record(Slot& s, const bag::Contents& b, uint32_t version, const char* why);
    void send_cells(Slot& s, const proto::CellDelta& d);   // cut into messages of kCellRowsPerMessage rows
    bool send_reliable(Slot& s, proto::Kind k, const std::vector<uint8_t>& body);
    void free_slot(Slot& s, const char* why);
    void on_request(const nxrt::world_link::Event& e);
    void on_disconnected(const nxrt::world_link::Event& e);
    void on_message(const nxrt::world_link::Event& e);
    void refuse(nxrt::world_link::ConnId conn, const std::string& peer, const std::string& who, uint16_t code, const std::string& text);
    Slot* slot_of(nxrt::world_link::ConnId conn);
    int pick_slot(const std::string& uuid) const;   // index into slots_, or -1
    void ensure_local_hello();

    Config cfg_;
    int cap_ = 0;                   // players seated at most: min(max_players, kPlayerSlots)
    bool console_save_ = false;     // a console save is pending (its result becomes a note)
    bool stop_saving_ = false, stop_saved_ = false;   // begin_stop's save asked / done
    double stop_asked_s_ = 0;
    Backups backups_;
    std::vector<std::string> notes_;
    uint64_t main_base_ = 0;
    bool have_local_ = false;
    proto::Hello local_;
    uint32_t session_ = 0;
    std::unique_ptr<nxrt::world_link::Endpoint> link_;
    std::array<Slot, kPlayerSlots> slots_{};
    double now_s_ = 0, started_s_ = 0;
    // the sim tick rate, measured once a second
    uint64_t rate_ticks_ = 0;
    double rate_s_ = 0, tick_hz_ = 0;
    uint64_t ticks_ = 0;
    double status_log_s_ = 0, stream_log_s_ = 0;
    uint64_t states_out_ = 0;   // entity states taken from the game thread
    // messages of kinds this build does not handle yet: one line a second with the count
    uint64_t unhandled_ = 0, unhandled_logged_ = 0;
    double unhandled_log_s_ = 0;
    std::string unhandled_last_;
};

}  // namespace nxrt::games::pkp::world::server
