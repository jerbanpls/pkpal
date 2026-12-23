// SPDX-License-Identifier: GPL-3.0-or-later
// World server: timed autosaves and folder backups (modding-docs world-server/PLAN.md section 9).
// Owned as a member of Server (no static singletons, no static std::thread). Copies the world folder (<save dir>) into
// <save dir>/world-server/backups/<yyyymmdd-hhmmss>/, skipping the backups folder and log/temp files, and prunes older backups past
// backups_kept. A backup runs only right after a world save finishes (on_save_finished), on a detached worker thread tracked by a
// shared atomic flag so abnormal process exit never calls std::terminate. While a copy is running, copying() is true so
// snapshot::game_frame and record flushes hold off writing the world folder (preventing torn backups).
#pragma once
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace nxrt::games::pkp::world::server {

class Backups {
public:
    struct Config {
        int autosave_minutes = 10;   // [pkp] world_autosave_minutes (0 = off)
        int backup_every = 6;        // [pkp] world_backup_every (0 = manual backup only)
        int backups_kept = 10;       // [pkp] world_backups_kept (>= 1)
    };

    Backups();
    ~Backups();
    Backups(const Backups&) = delete;
    Backups& operator=(const Backups&) = delete;

    void start(const Config& cfg, double now_s);
    // Waits briefly for any in-flight backup to finish on normal shutdown; never terminates on abnormal exit.
    void stop();

    // True while a backup copy is actively reading the world folder.
    bool busy() const;
    // Process-wide check for snapshot::game_frame (game thread) to hold off starting a new save during a backup copy.
    static bool any_copying();

    // True when the autosave interval has passed with the world up and no save or backup in flight.
    bool autosave_due(double now_s, bool world_up, bool save_busy);

    // Console `backup`: marks that the next finished world save should write a backup.
    void request_manual_backup();

    // Called when a world save finishes (Server::on_snapshot). Logs the save summary and starts a backup worker when owed.
    void on_save_finished(bool ok, const std::string& why, size_t raw_bytes, double save_s);

    // Console notes produced by completed backups; emptied.
    std::vector<std::string> take_notes();

private:
    struct Shared {
        std::atomic<bool> running{false};
        std::mutex notes_mu;
        std::vector<std::string> notes;
    };

    void start_worker(const std::string& reason);

    Config cfg_{};
    double last_autosave_s_ = 0;
    int autosave_count_ = 0;
    bool autosave_pending_ = false;
    bool manual_pending_ = false;
    bool started_ = false;
    std::shared_ptr<Shared> shared_;
};

}  // namespace nxrt::games::pkp::world::server
