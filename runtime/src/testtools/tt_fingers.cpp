// SPDX-License-Identifier: GPL-3.0-or-later
// Test tooling: scripted fingers from a FIFO ([test] fingers, env NXRT_TEST_FINGERS), for a desktop run with no touch screen (nxrt/tt.h
// has the line commands). The FIFO is opened read-write and non-blocking, so a writer never waits for the game and the game never waits
// for a writer; a partial line stays pending until its newline arrives. POSIX only: on Windows fingers_on() is false.
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/qpc.h"
#include "nxrt/screenshot.h"
#include "nxrt/tt.h"

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace nxrt::tt {

namespace {

constexpr const char* kTag = "tt";

// A reader thread takes the lines as they arrive and stamps each with qpc::now_ns(), so a scripted finger carries the time its line
// was written rather than the time of the next frame (at 20 fps a frame is 50 ms: a 60 ms tap read as 50 or 100 ms).
struct Lines {
    LineHandlerFn handler = nullptr;
    void* user = nullptr;
    int fd = -2;               // -2 not opened yet, -1 none
    std::mutex m;
    std::deque<std::pair<std::string, uint64_t>> lines;   // read and stamped, not yet taken
};
Lines& L() {
    static Lines l;
    return l;
}

const std::string& fifo_path() {
    static const std::string p = config_get_str("test", "fingers", "");
    return p;
}

}  // namespace

bool fingers_on() {
#ifdef _WIN32
    return false;
#else
    return !fifo_path().empty();
#endif
}

void set_line_handler(LineHandlerFn fn, void* user) {
    L().handler = fn;
    L().user = user;
}

size_t poll_fingers(FingerCmd* out, size_t max) {
#ifdef _WIN32
    (void)out;
    (void)max;
    return 0;
#else
    Lines& l = L();
    if (l.fd == -2) {
        l.fd = fingers_on() ? ::open(fifo_path().c_str(), O_RDWR | O_NONBLOCK) : -1;
        if (fingers_on()) NXLOG_I(kTag, "scripted fingers: %s%s", fifo_path().c_str(), l.fd < 0 ? " (cannot open)" : "");
        if (l.fd >= 0) {
            std::thread([fd = l.fd, &l] {
                std::string pending;
                char buf[1024];
                for (;;) {
                    pollfd p{fd, POLLIN, 0};
                    if (::poll(&p, 1, -1) < 0) continue;
                    const ssize_t n = ::read(fd, buf, sizeof buf);
                    if (n <= 0) continue;
                    const uint64_t t = qpc::now_ns();
                    pending.append(buf, static_cast<size_t>(n));
                    std::lock_guard<std::mutex> lock(l.m);
                    for (size_t nl; (nl = pending.find('\n')) != std::string::npos; pending.erase(0, nl + 1)) l.lines.emplace_back(pending.substr(0, nl), t);
                }
            }).detach();
        }
    }
    if (l.fd < 0) return 0;
    size_t got = 0;
    for (;;) {
        std::pair<std::string, uint64_t> item;
        {
            std::lock_guard<std::mutex> lock(l.m);
            if (got >= max || l.lines.empty()) break;
            item = std::move(l.lines.front());
            l.lines.pop_front();
        }
        const std::string& line = item.first;
        if (line.rfind("shot ", 0) == 0) {
            if (!screenshot::request(line.c_str() + 5, false)) NXLOG_W(kTag, "scripted fingers: no screenshot provider for '%s'", line.c_str() + 5);
        } else if (line.rfind("x ", 0) == 0) {
            if (l.handler) l.handler(line.c_str() + 2, l.user);
            else NXLOG_W(kTag, "scripted fingers: no line handler for '%s'", line.c_str());
        } else if (line.rfind("mouse ", 0) == 0) {
            FingerCmd c;
            c.kind = 'M';
            c.t_ns = item.second;
            if (std::sscanf(line.c_str() + 6, "%f %f", &c.u, &c.v) == 2) out[got++] = c;
            else NXLOG_W(kTag, "scripted fingers: unknown line '%s'", line.c_str());
        } else {
            FingerCmd c;
            unsigned long long id = 0;
            const int n = std::sscanf(line.c_str(), "finger %c %llu %f %f", &c.kind, &id, &c.u, &c.v);
            if ((n == 4 && c.kind && std::strchr("dmuc", c.kind)) || (n >= 2 && c.kind == 'c')) {
                c.id = id;
                c.t_ns = item.second;
                out[got++] = c;
            } else if (!line.empty()) {
                NXLOG_W(kTag, "scripted fingers: unknown line '%s'", line.c_str());
            }
        }
    }
    return got;
#endif
}

}  // namespace nxrt::tt
