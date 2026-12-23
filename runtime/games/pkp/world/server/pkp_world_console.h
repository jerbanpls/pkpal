// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the terminal console (modding-docs world-server/PLAN.md section 9). A reader thread takes lines from stdin (a terminal,
// or a pipe when the server is started by a script); the main thread runs them once a frame against the server. Commands: list,
// status, kick, save, setblock <x> <y> <z> <block> (the operator's cell edit, pkp_world_actions.h), say <text> (logged; no chat message
// exists yet), stop (goodbye to every player, then the game ends), help. Each answer is
// written to stdout and to the log.
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace nxrt::games::pkp::world::server {

class Server;

class Console {
public:
    Console();    // starts the reader thread
    ~Console();   // the reader is left blocked in its read (it owns nothing of ours); its lines are dropped from then on
    Console(const Console&) = delete;
    Console& operator=(const Console&) = delete;
    // Runs the lines read since the last call. True when `stop` was given (the caller stops the server and ends the game).
    bool frame(Server& s);

    struct Queue;   // the lines between the reader thread and frame (shared: the reader may outlive the console)

private:
    std::shared_ptr<Queue> q_;
};

}  // namespace nxrt::games::pkp::world::server
