// SPDX-License-Identifier: GPL-3.0-or-later
// World server: per-world server.toml configuration (modding-docs world-server/PLAN.md section 9).
// Lives at <world>/server.toml. Precedence: env (NXRT_*) > command line (--port, --password, --max-players) > server.toml > pkp.ini
// > defaults. When missing, a default server.toml is written so an operator has a ready file to edit.
#pragma once
#include <string>

namespace nxrt::games::pkp::world::server::server_config {

struct Values {
    std::string world_name = "My World";
    int port = 47620;
    int max_players = 4;
    std::string password;
    int autosave_minutes = 10;
    int backup_every = 6;
    int backups_kept = 10;
    bool pause_when_empty = false;
    std::string log_level = "info";
    std::string relay;
    std::string server_id;
    std::string import_uuid;
};

// Reads <world>/server.toml (writing a default file when missing) and applies its values to nxrt::config for any key not already set
// by env or command line. Returns the parsed (or default) values.
Values load();

}  // namespace nxrt::games::pkp::world::server::server_config
