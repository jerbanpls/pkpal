// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the terminal console (pkp_world_console.h).
#include "world/server/pkp_world_console.h"
#include "world/server/pkp_world_actions.h"
#include "world/server/pkp_world_followers.h"
#include "world/server/pkp_world_import.h"
#include "world/server/pkp_world_requests.h"
#include "world/server/pkp_world_server.h"
#include "world/server/pkp_world_weather.h"

#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>

#include "nxrt/log.h"
#include "nxrt/text.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace nxrt::games::pkp::world::server {

struct Console::Queue {
    std::mutex mu;
    std::deque<std::string> lines;
    bool closed = false;   // stdin ended
};

namespace {

constexpr const char* kTag = "world";

void say(const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    NXLOG_I(kTag, "console: %s", line.c_str());
}

void read_lines(std::shared_ptr<Console::Queue> q) {
#if defined(_WIN32)
    // pkp.exe is a GUI-subsystem program: started from a terminal it attaches to that console for its output (pkp_main.cpp) but has no
    // stdin of its own; read the console then. A pipe or a file given as stdin is used as it is.
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if ((!in || in == INVALID_HANDLE_VALUE) && GetConsoleWindow()) std::freopen("CONIN$", "r", stdin);
#endif
    char buf[1024];
    while (std::fgets(buf, sizeof buf, stdin)) {
        std::lock_guard<std::mutex> lk(q->mu);
        q->lines.emplace_back(buf);
    }
    std::lock_guard<std::mutex> lk(q->mu);
    q->closed = true;
}

}  // namespace

Console::Console() : q_(std::make_shared<Queue>()) {
    std::thread(read_lines, q_).detach();   // blocked in fgets until a line comes; nothing joins it (see the header)
    NXLOG_I(kTag, "console: reading commands from stdin (list, status, kick <name>, save, backup, setblock <x> <y> <z> <block>, say <text>, stop, help)");
}

Console::~Console() = default;

bool Console::frame(Server& s) {
    std::deque<std::string> lines;
    bool closed = false;
    {
        std::lock_guard<std::mutex> lk(q_->mu);
        lines.swap(q_->lines);
        closed = q_->closed;
        q_->closed = false;   // reported once
    }
    if (closed) NXLOG_I(kTag, "console: stdin ended; no more commands (stop the server with Ctrl+C or by closing it)");
    for (const std::string& n : s.take_notes()) say(n);
    for (const std::string& n : world_import::take_notes()) say(n);
    for (const std::string& raw : lines) {
        const std::string line = text::trim(raw);
        if (line.empty()) continue;
        const size_t sp = line.find(' ');
        const std::string cmd = text::lower(line.substr(0, sp));
        const std::string arg = sp == std::string::npos ? std::string() : text::trim(line.substr(sp + 1));
        NXLOG_I(kTag, "console: > %s", line.c_str());
        if (cmd == "list") {
            for (const std::string& l : s.list_lines()) say(l);
        } else if (cmd == "status") {
            for (const std::string& l : s.status_lines()) say(l);
        } else if (cmd == "say") {
            if (arg.empty()) say("say: nothing to say");
            else say("[server] " + arg + " (logged only: chat reaches players in a later phase)");
        } else if (cmd == "kick") {
            say(s.kick(arg));
        } else if (cmd == "save") {
            say(s.save());
        } else if (cmd == "backup") {
            say(s.backup());
        } else if (cmd == "import") {
            say(world_import::request(arg));
        } else if (cmd == "setblock") {
            int x = 0, y = 0, z = 0;
            unsigned block = 0;
            if (std::sscanf(arg.c_str(), "%d %d %d %i", &x, &y, &z, &block) != 4 || block > 0x7ff) {
                say("setblock: give x y z block (block id up to 0x7ff)");
            } else {
                actions::edit_cell(x, y, z, static_cast<uint16_t>(block));
                say("setblock: cell (" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + ") gets block " +
                    std::to_string(block) + " on the next game frame (the game's cell writer; every client gets the change)");
            }
        } else if (cmd == "tpnpc") {
            unsigned chara = 0, slot = 0;
            if (std::sscanf(arg.c_str(), "%u %u", &chara, &slot) != 2 || slot > 3) {
                say("tpnpc: give the resident's chara and a player slot (0..3)");
            } else {
                say(s.place_resident(chara, slot));
            }
        } else if (cmd == "tp") {
            unsigned slot = 0;
            float pos[3] = {}, heading = 0;
            if (std::sscanf(arg.c_str(), "%u %f %f %f %f", &slot, &pos[0], &pos[1], &pos[2], &heading) != 5 || slot > 3) {
                say("tp: give a player slot (0..3), x y z and a heading (radians)");
            } else {
                say(s.place_player(slot, pos, heading));
            }
        } else if (cmd == "requests") {
            for (const std::string& l : requests::lines()) say(l);
        } else if (cmd == "give") {
            unsigned slot = 0, item = 0, count = 0;
            if (std::sscanf(arg.c_str(), "%u %i %u", &slot, &item, &count) != 3 || slot > 3 || !item || item > 0x1fff || !count || count > 255) {
                say("give: give a player slot (0..3), an item id (1..0x1fff) and a count (1..255)");
            } else {
                actions::give(slot, item, static_cast<uint8_t>(count));
                say("give: item " + std::to_string(item) + " x" + std::to_string(count) + " goes into slot " + std::to_string(slot) +
                    "'s bag on the next game frame (its record; the player gets it as a bag record)");
            }
        } else if (cmd == "travel") {   // P7/H11: by stage, area-entrance arrival (w2 0, w3 0)
            unsigned v = 0;
            if (std::sscanf(arg.c_str(), "%u", &v) != 1 || v < 1 || v > trip::kMaxStage) {
                say("travel: give a stage (1..31)");
            } else {
                trip::Move m;
                m.stage = static_cast<uint8_t>(v);
                m.w[1] = 0;
                say(s.travel(m));
            }
        } else if (cmd == "weather") {   // P7w
            unsigned id = 0, lock = 0;
            if (std::sscanf(arg.c_str(), "%u %u", &id, &lock) < 1) say("weather: give an id (1..4) and optionally 1 to lock it");
            else say(weather::set(id, lock != 0));
        } else if (cmd == "follow" || cmd == "unfollow" || cmd == "followers") {   // P7 people (rig aid)
            say(followers::command(cmd, arg));
        } else if (cmd == "dream") {   // H8: Dream Island enter/leave
            if (text::lower(arg) == "leave") {
                say(s.dream_leave());
            } else {
                unsigned seed = 0, theme = 0, themed = 0;
                const int n = std::sscanf(arg.c_str(), "%i %u %u", &seed, &theme, &themed);
                if (n < 1 || seed == 0) {
                    say("dream: give '<seed> [theme] [themed 0|1]' or 'leave'");
                } else {
                    // kDreamIslandEnter (0x9a50ac) takes theme 0 down 0x99d1a0, which does not enter (island phase stays 0; rig3 run 1):
                    // the generator's themes are 1..0x11f6 (DREAM-ISLAND-WS-RE.md), so no theme means theme 1.
                    if (theme == 0) {
                        theme = 1;
                        say("dream: no theme given: theme 1");
                    }
                    say(s.dream_enter(seed, static_cast<uint16_t>(theme), static_cast<uint8_t>(themed ? 1 : 0)));
                }
            }
        } else if (cmd == "stop") {
            say("stopping the server");
            return true;
        } else if (cmd == "help") {
            say("commands: list | status | kick <name or UUID start> | save | backup | import [uuid] | setblock <x> <y> <z> <block> | tpnpc <chara> <slot> | tp <slot> <x> <y> <z> <heading> | requests | "
                "give <slot> <item> <count> | travel <stage> | dream <seed> [theme] [themed] | dream leave | weather <id> [lock] | "
                "follow <chara> <slot> | unfollow <chara> | followers | say <text> | stop");
        } else {
            say("unknown command '" + cmd + "' (help lists them)");
        }
    }
    return false;
}

}  // namespace nxrt::games::pkp::world::server
