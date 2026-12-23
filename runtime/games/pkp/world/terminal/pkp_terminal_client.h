// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client session layer (recompia-world): connects to recompia-server, serves the join snapshot to the memory save
// overlay, feeds server state to kept display/apply modules (own_player, replica, apply, shared, moments), and sends 20 Hz
// own position. Never links or invokes legacy world/client/ cuts, drift, digest repair, outcomes, logic_off, or talk_ui.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "nxrt/world_link.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::terminal {

struct Config {
    std::string address;
    uint16_t default_port = 0;
    std::string password;
    std::string relay_address;
    std::string server_id;
};

class TerminalClient {
public:
    TerminalClient(const Config& cfg, uint64_t main_base) : cfg_(cfg), main_base_(main_base) {}
    void frame(double now_s);
    bool await_snapshot(double timeout_s, proto::Snapshot* out, std::string* why);
    int member() const { return member_.load(std::memory_order_acquire); }
    void stop();

private:
    enum class State : uint8_t { Idle, Connecting, Joined, Ended };
    void connect();
    void end(const std::string& why);
    void pump(double now_s);
    void on_message(const nxrt::world_link::Event& e);
    void send_position(double now_s);
    void send_replies();

    Config cfg_;
    uint64_t main_base_ = 0;
    mutable std::mutex mu_;
    State state_ = State::Idle;
    std::unique_ptr<nxrt::world_link::Endpoint> link_;
    nxrt::world_link::ConnId conn_ = 0;
    std::string uuid_;
    bool from_s00_ = false;
    proto::Welcome welcome_;
    std::atomic<int> member_{-1};
    bool have_snapshot_ = false;
    bool snapshot_served_ = false;
    proto::Snapshot snapshot_;
    proto::SnapshotSizes snapshot_sizes_;
    double now_s_ = 0;
    double connect_s_ = 0;
    double joined_s_ = 0;
    double rtt_log_s_ = 0;
    double pos_s_ = 0;
    uint32_t pos_seq_ = 0;
    bool placed_sent_ = false;
    uint64_t rx_states_ = 0, rx_rows_ = 0, rx_state_bytes_ = 0, rx_spawns_ = 0, rx_despawns_ = 0, rx_times_ = 0, rx_cells_ = 0;
    uint64_t rx_states_log_ = 0, rx_rows_log_ = 0, rx_state_bytes_log_ = 0, rx_spawns_log_ = 0, rx_despawns_log_ = 0, rx_times_log_ = 0;
    uint64_t pos_tx_ = 0, pos_tx_log_ = 0, pos_fail_ = 0;
    uint64_t unhandled_ = 0, unhandled_logged_ = 0, bad_ = 0;
    std::string unhandled_last_;
};

}  // namespace nxrt::games::pkp::world::terminal
