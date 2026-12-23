// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The program's own messages and its last words: lm puts what the SDK logs into our log (tag "guestlog"), fatal:u writes a report and ends
// the run when the program declares a fatal error, fatal:p hands out the event that goes with it.
// Layouts and numbers: Switchbrew "Log services" and "Fatal services".
#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/file_write.h"
#include "nxrt/log.h"
#include "nxrt/text.h"
#include "services_internal.h"

#include <windows.h>

namespace nxrt::services {

using ipc::Incoming;
using ipc::Outgoing;
using ipc::Service;

namespace {

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
void append(std::string& out, const char* fmt, ...) {
    char part[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(part, sizeof part, fmt, args);
    va_end(args);
    out += part;
}

// ---- log packets ------------------------------------------------------------------------------------------------------------------
constexpr uint64_t kMaxPacket = 1 << 20;
constexpr size_t kMaxText = 5000;

struct PacketHead {
    uint64_t process, thread;
    uint8_t flags, reserved, severity, verbosity;
    uint32_t body_size;
};
static_assert(sizeof(PacketHead) == 0x18 && offsetof(PacketHead, severity) == 0x12);
enum PacketFlag : uint8_t { kFirst = 1, kLast = 2 };

enum class Field : uint64_t { Text = 2, Line = 3, File = 4, Function = 5, Module = 6, Thread = 7, Dropped = 8 };

// Takes numbers and byte runs off the front of a packet's body. The body is the game's memory: every length is read once and checked here.
class BodyReader {
public:
    explicit BodyReader(std::string_view body) : rest_(body) {}
    bool done() const { return rest_.empty(); }
    // An unsigned LEB128 number; false when it does not end inside the body or does not fit 64 bits.
    bool number(uint64_t* out) {
        uint64_t value = 0;
        for (unsigned shift = 0; !rest_.empty() && shift < 64; shift += 7) {
            const uint8_t byte = static_cast<uint8_t>(rest_.front());
            rest_.remove_prefix(1);
            const uint64_t bits = byte & 0x7F;
            if (shift == 63 && bits > 1) return false;
            value |= bits << shift;
            if (!(byte & 0x80)) {
                *out = value;
                return true;
            }
        }
        return false;
    }
    bool bytes(uint64_t size, std::string_view* out) {
        if (size > rest_.size()) return false;
        *out = rest_.substr(0, static_cast<size_t>(size));
        rest_.remove_prefix(static_cast<size_t>(size));
        return true;
    }

private:
    std::string_view rest_;
};

uint64_t number_in(std::string_view data) {
    uint64_t v = 0;
    std::memcpy(&v, data.data(), data.size() < sizeof v ? data.size() : sizeof v);
    return v;
}

// One line of the log from a part of a message: no blanks or line breaks at its end, the control characters inside made visible.
std::string printable(std::string_view s) {
    while (!s.empty() && text::is_space(s.back())) s.remove_suffix(1);
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        const uint8_t u = static_cast<uint8_t>(c);
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += (u < 0x20 && c != '\t') || u == 0x7F ? '.' : c;
    }
    return out;
}

// A message as its packets have told it so far.
struct GuestMessage {
    uint8_t severity = 0;
    std::string text, file, function, module, thread;
    std::optional<uint64_t> line, dropped;

    bool full() const { return text.size() >= kMaxText; }

    // Adds the fields of one packet. False when the body breaks off; the fields before that are kept.
    bool add(BodyReader body) {
        while (!body.done()) {
            uint64_t id = 0, size = 0;
            std::string_view data;
            if (!body.number(&id) || !body.number(&size) || !body.bytes(size, &data)) return false;
            switch (static_cast<Field>(id)) {
            case Field::Text: text += data.substr(0, kMaxText - text.size()); break;
            case Field::Line: line = number_in(data); break;
            case Field::File: file = data; break;
            case Field::Function: function = data; break;
            case Field::Module: module = data; break;
            case Field::Thread: thread = data; break;
            case Field::Dropped: dropped = number_in(data); break;
            }   // the others (session marks, time, program name) have no place in the line
        }
        return true;
    }

    LogLevel level() const {
        constexpr LogLevel kLevels[] = {LogLevel::Trace, LogLevel::Info, LogLevel::Warn, LogLevel::Error};
        return kLevels[severity < std::size(kLevels) ? severity : std::size(kLevels) - 1];
    }

    // "[module] file:line function: text (thread T, N packets dropped)", each part only when it is there.
    std::string str() const {
        std::string out;
        const auto word = [&out](const std::string& s) {
            if (s.empty()) return;
            if (!out.empty()) out += ' ';
            out += s;
        };
        if (const std::string m = printable(module); !m.empty()) out = '[' + m + ']';
        std::string place = printable(file);
        if (line) place += (place.empty() ? "line " : ":") + std::to_string(*line);
        const std::string where = printable(function), what = printable(text);
        word(place);
        word(where);
        if (!what.empty() && !(place.empty() && where.empty())) out += ':';
        word(what);

        std::string notes = printable(thread);
        if (!notes.empty()) notes.insert(0, "thread ");
        if (dropped) notes += (notes.empty() ? "" : ", ") + std::to_string(*dropped) + " packets dropped";
        if (!notes.empty()) word('(' + notes + ')');
        return out;
    }
};

// ---- lm ---------------------------------------------------------------------------------------------------------------------------
std::atomic<uint32_t> g_destination{1};   // where the program wants its messages (a mask); they go to our log all the same

// Puts the packets of one logger object together. The lock keeps two threads' packets whole, one after the other.
class Logger {
public:
    void packet(const ipc::GuestBuffer& b) {
        PacketHead head;
        if (!b.addr || b.size > kMaxPacket || buf_read(b, &head, sizeof head) != sizeof head || b.size != sizeof head + uint64_t{head.body_size}) {
            NXLOG_W("lm", "log packet of %" PRIu64 " bytes dropped: %s", b.size, b.addr ? "its size is not right" : "no buffer");
            return;
        }
        const std::string_view body(reinterpret_cast<const char*>(buf_ptr(b)) + sizeof head, head.body_size);

        std::lock_guard lock(mu_);
        if (head.flags & kFirst) {
            if (message_) NXLOG_W("lm", "a new message starts before the last one ended: the unfinished one is dropped");
            message_.reset();
        } else if (!message_) {
            NXLOG_W("lm", "a log packet continues a message that never started: taken as its start");
        }
        if (!message_) message_.emplace().severity = head.severity;
        if (!message_->add(BodyReader(body))) NXLOG_W("lm", "a log packet breaks off inside a field: the rest of it is skipped");
        if (!(head.flags & kLast) && !message_->full()) return;
        if (log_enabled(message_->level()))
            if (const std::string line = message_->str(); !line.empty()) logf(message_->level(), "guestlog", "%s", line.c_str());
        message_.reset();
    }

private:
    std::mutex mu_;
    std::optional<GuestMessage> message_;   // the one under way
};

uint32_t open_logger(Incoming& req, Outgoing& rsp) {
    const uint64_t named = req.read<uint64_t>(0);
    NXLOG_I("lm", "logger opened for process %" PRIu64, named ? named : req.sender);
    rsp.put_service(make_iface("lm:ILogger", [logger = std::make_shared<Logger>()](Service& s) {
        s.on(0, "Log", [logger](Incoming& r, Outgoing&) -> uint32_t {
            logger->packet(r.input(0));
            return 0;
        });
        s.on(1, "SetDestination", [](Incoming& r, Outgoing&) -> uint32_t {
            const uint32_t to = r.read<uint32_t>(0), from = g_destination.exchange(to);
            NXLOG_D("lm", "SetDestination: 0x%x -> 0x%x, noted only", from, to);
            return 0;
        });
    }));
    return 0;
}

// ---- fatal ------------------------------------------------------------------------------------------------------------------------
constexpr UINT kFatalExitCode = 5;

ServiceEvent& fatal_event() {
    static ServiceEvent e;
    return e;
}

// The registers the SDK sends with a fatal error of a 64-bit program.
struct RegisterRecord {
    uint64_t x[29], fp, lr, sp, pc, pstate, afsr0, afsr1, esr, far_;
    uint64_t return_address[32];
    uint64_t start, set_flags;
    uint32_t return_addresses;
    uint8_t unused[12];
};
static_assert(sizeof(RegisterRecord) == 0x250 && offsetof(RegisterRecord, fp) == 0xE8 && offsetof(RegisterRecord, far_) == 0x128 &&
              offsetof(RegisterRecord, start) == 0x230 && offsetof(RegisterRecord, return_addresses) == 0x240);

void append_registers(std::string& out, const RegisterRecord& r) {
    append(out, "program start 0x%" PRIx64 ", registers set 0x%" PRIx64 "\n", r.start, r.set_flags);

    constexpr uint32_t kRoom = std::size(RegisterRecord{}.return_address);
    const uint32_t kept = r.return_addresses < kRoom ? r.return_addresses : kRoom;
    append(out, "return addresses: %u", kept);
    if (r.return_addresses > kept) append(out, " (the program claims %u)", r.return_addresses);
    out += '\n';
    for (uint32_t i = 0; i < kept; ++i) append(out, "  #%-2u 0x%016" PRIx64 "\n", i, r.return_address[i]);

    int column = 0;
    const auto reg = [&](const char* name, uint64_t value) {
        append(out, "  %-6s 0x%016" PRIx64, name, value);
        if (++column % 4 == 0) out += '\n';
    };
    out += "registers:\n";
    for (size_t i = 0; i < std::size(r.x); ++i) reg(("X" + std::to_string(i)).c_str(), r.x[i]);
    constexpr struct { const char* name; uint64_t RegisterRecord::*value; } kNamed[] = {
        {"FP", &RegisterRecord::fp},         {"LR", &RegisterRecord::lr},       {"SP", &RegisterRecord::sp},
        {"PC", &RegisterRecord::pc},         {"PState", &RegisterRecord::pstate}, {"Afsr0", &RegisterRecord::afsr0},
        {"Afsr1", &RegisterRecord::afsr1},   {"Esr", &RegisterRecord::esr},     {"Far", &RegisterRecord::far_},
    };
    for (const auto& n : kNamed) reg(n.name, r.*n.value);
    if (column % 4) out += '\n';
}

std::string fatal_report(uint32_t result, uint32_t policy, uint64_t process, const std::optional<RegisterRecord>& registers) {
    static constexpr const char* kPolicies[] = {"ErrorReportAndErrorScreen", "ErrorReport", "ErrorScreen"};
    std::string out = "THE PROGRAM DECLARED A FATAL ERROR\n";
    append(out, "result %04u-%04u (0x%08x)\n", 2000 + (result & 0x1FF), (result >> 9) & 0x3FFF, result);
    append(out, "policy %s (%u), process %" PRIu64 "\n", policy < std::size(kPolicies) ? kPolicies[policy] : "unknown", policy, process);
    if (registers) append_registers(out, *registers);
    out += "threads:\n" + diag_thread_dump() + "\nlast files opened (oldest first):\n";
    for (const std::string& file : diag_recent_files()) out += "  " + file + '\n';
    return out;
}

void log_lines(std::string_view report) {
    while (!report.empty()) {
        const std::string_view line = report.substr(0, report.find('\n'));
        logf(LogLevel::Error, "fatal", "%.*s", static_cast<int>(line.size()), line.data());
        report.remove_prefix(line.size() < report.size() ? line.size() + 1 : line.size());
    }
}

// [fatal] report_path when the key is there ("": no file), else "<program>_fatal.txt" next to the program.
std::string fatal_report_path() {
    if (config_has("fatal", "report_path")) return config_get_str("fatal", "report_path");
    char program[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, program, sizeof program);
    const std::filesystem::path path(program);
    return (path.parent_path() / path.stem()).string() + "_fatal.txt";
}

// No lock of ours is held here: another thread may have stopped with one in its hands.
uint32_t throw_fatal(const Incoming& req, uint32_t policy, const std::optional<RegisterRecord>& registers = std::nullopt) {
    const std::string report = fatal_report(static_cast<uint32_t>(req.read<uint64_t>(0)), policy, req.sender, registers);
    log_lines(report);
    std::string why;
    if (const std::string path = fatal_report_path(); !path.empty() && !write_file_atomic(path, report, &why))
        NXLOG_E("fatal", "the report could not be written to %s: %s", path.c_str(), why.c_str());
    fatal_event().signal();
    log_flush();
    if (config_get_bool("fatal", "terminate", true)) TerminateProcess(GetCurrentProcess(), kFatalExitCode);
    return 0;
}

uint32_t throw_with_registers(Incoming& req, Outgoing&) {
    std::optional<RegisterRecord> registers{std::in_place};
    const ipc::GuestBuffer b = req.input(0);
    if (buf_read(b, &*registers, sizeof *registers) != sizeof *registers) {
        NXLOG_W("fatal", "the register record has %" PRIu64 " bytes, not 0x%zx: reporting without it", b.size, sizeof *registers);
        registers.reset();
    }
    return throw_fatal(req, req.read<uint32_t>(8), registers);
}

void setup_fatal_user(Service& s) {
    s.on(0, "ThrowFatal", [](Incoming& req, Outgoing&) -> uint32_t { return throw_fatal(req, 0); });
    s.on(1, "ThrowFatalWithPolicy", [](Incoming& req, Outgoing&) -> uint32_t { return throw_fatal(req, req.read<uint32_t>(8)); });
    s.on(2, "ThrowFatalWithCpuContext", throw_with_registers);
}

void setup_fatal_private(Service& s) {
    s.on(0, "GetFatalEvent", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.copied.push_back(fatal_event().new_handle());
        return 0;
    });
}

}  // namespace

void register_logfault() {
    add("lm", [] { return make_iface("lm", [](Service& s) { s.on(0, "OpenLogger", open_logger); }); });
    add("fatal:u", [] { return make_iface("fatal:u", setup_fatal_user); });
    add("fatal:p", [] { return make_iface("fatal:p", setup_fatal_private); });
}

void logfault_reset() {
    g_destination = 1;
    fatal_event().clear();
}

}  // namespace nxrt::services
