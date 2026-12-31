// SPDX-License-Identifier: GPL-3.0-or-later
// Internal to the time services: the clock model (time.cpp) as the service objects (time_service.cpp) use it. One process-wide state,
// guarded by one mutex: take mu(), then state_locked().
#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "nxrt/ipc.h"
#include "nxrt/services.h"

namespace nxrt::services::timemodel {

// clock_source_id. "clk1" was a steady clock that restarted at 3600 s every run (and the game read the raw host counter instead):
// time points saved under it measure nothing. The RTC-based clock gets a new id, so the game sees those as another clock's (as after
// an RTC reset on the console) instead of computing spans against them.
inline constexpr uint8_t kSourceId[16] = {'n', 'x', 'r', 't', '-', 's', 't', 'e', 'a', 'd', 'y', '-', 'c', 'l', 'k', '2'};
constexpr uint32_t kShmSize = 0x1000;
constexpr int64_t kRtcEpochUnix = 946684800;                            // 2000-01-01T00:00:00Z in posix seconds (RTC counts from here)

enum class Clock { User, Local, Network, Ephemeral };

// nn::time ContinuousAdjustmentTimePoint as the game's SDK reads it (see the top of time.cpp).
struct Adjust {
    uint64_t clock_offset;     // raw tick time (ns) where the slew starts
    int64_t multiplier;        // slew rate numerator (0: a fixed offset)
    int64_t divisor_log2;      // slew rate denominator, as a shift
    int64_t base_offset;       // steady - raw (ns) at clock_offset
    int64_t limit_offset;      // steady - raw (ns) the slew stops at
    uint8_t source[16];
};
static_assert(sizeof(Adjust) == 0x38);

struct State {
    bool created = false;
    uint64_t tick0_ns = 0;                                // raw tick at start-up, in ns (the ContinuousAdjustment clock_offset)
    int64_t base_ns = 0;                                  // steady time at start-up: the host RTC value then, in ns
    int64_t internal_ns = 0, test_ns = 0;                 // steady clock offsets (TimeSpanType, ns)
    int64_t sleep_ns = 0;                                 // host sleep the counter missed, added to the steady clock ([time] resync)
    uint32_t rate = 100;                                  // timetravel::rate()
    int64_t slew_mult = 0;                                // the clocks run slower (timetravel::set_rate): Adjust's multiplier, 0 or below
    uint64_t slew_from_ns = 0;                            // raw tick time (ns) since when
    int64_t slew_ns = 0;                                  // and what the clocks had lost by then, 0 or below
    int64_t gap_ns = 0;                                   // host UTC - steady time (ns) when the clocks were last in step
    int64_t local_delta = 0, network_delta = 0, ephemeral_delta = 0;   // seconds added to host UTC per clock
    bool auto_correction = false;
    bool scope_all = false;                               // [time] clock_scope = all: the network clocks follow the game clock's offset
    bool device_utc = false;                              // [time] zone = UTC
    bool hosts_ready = false;
    std::string host_name;
    std::vector<uint8_t> host_rule, utc_rule;
    int64_t location_updated = 0;                         // steady seconds when the device location was last set
    std::unique_ptr<ServiceSharedMemory> shm;
    ServiceEvent clock_event, tz_event;                   // clock_event: signalled when the game clock is moved from our menu; tz_event: never
};

// ---- the model (time.cpp). Every function that takes a State is called with mu() held.
std::mutex& mu();
State& state_locked();                                  // brings the state up on first use
int64_t host_unix_now();                                // host UTC, posix seconds
constexpr int64_t kSlewLog2 = 10;                       // slew_mult is in 1/1024: weeks of ns times it stay inside 64 bits
int64_t slew_now_ns(const State& s);                    // what slower clocks have lost against the host so far, 0 or below
void write_rate(State& s);                              // the adjustment block alone: a new rate moves no clock
int64_t steady_minus_raw_ns(const State& s);            // what the game adds to its raw tick time to read the steady clock
int64_t steady_secs(const State& s);

struct Now {
    int64_t host, steady;                               // host UTC and the steady clock, seconds
};
Now now_of(const State& s);
int64_t& delta_of(State& s, Clock c);                   // seconds a clock is ahead of host UTC; user and local share one

const uint8_t* device_rule(State& s);                   // tz::kRuleSize bytes
std::string device_name(State& s);
void ensure_hosts(State& s);                            // fills host_name, host_rule, utc_rule; the other zone calls do it themselves
std::vector<std::string> location_names(State& s);      // "UTC" and the host zone
const std::vector<uint8_t>* rule_for_name(State& s, const std::string& name);   // null when unknown
uint8_t* shm_base(State& s);                            // the time shared memory (kShmSize bytes); null when there is none
std::string str_of(const char* p, size_t n);            // text up to its zero byte, at most n

// Service::on that also logs the first calls.
void tcmd(ipc::Service& s, uint32_t id, const char* name, ipc::CommandFn h);

// ---- provided by time_service.cpp
void write_page(State& s);                              // all blocks of the time shared memory, from the state as it is now

}  // namespace nxrt::services::timemodel
