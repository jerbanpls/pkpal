// SPDX-License-Identifier: GPL-3.0-or-later
// One-call bring-up of the runtime skeleton: config, log, symbols, crash handler, memory map, SVC table, watchdog, memory guard.
// Environment switches (all optional; each also exists as an ini key, env wins): see README.md "Configuration".
#pragma once
#include <string>

namespace nxrt {

struct InitOptions {
    const char* ini_path = nullptr;     // nullptr: NXRT_INI env, else "nxrt.ini" in the current directory (missing file is fine)
    // A key of that ini, as {section, key}, that names a file layered over it (config_load_layer, nxrt/config.h); read right after the
    // ini, before anything else reads the configuration. Null section: no layer. An empty or missing value: no layer.
    const char* layer_section = nullptr;
    const char* layer_key = nullptr;
    const char* log_path = nullptr;     // nullptr: [log] path / NXRT_LOG, else "nxrt.log"
    bool crash_handler = true;          // install the HOST EXCEPTION reporter
    bool watchdog = true;               // start the freeze watchdog ([diag] watchdog_seconds, default 10, < 0 disables)
    bool memguard = true;               // start the memory guard ([memory] limit_gb)
    bool memory_init = true;            // reserve the stack and kernel regions
    bool load_symbols = true;           // load the linker map next to the exe
    bool services = true;               // register the Horizon system services (services.h) in the ipc registry
    bool cache_env = false;             // config lookups cached per thread (config_cache_env): the environment is fixed from here on
};

// Idempotent. Logs the effective configuration. Returns false when a mandatory piece (the address-space layout) failed.
bool init(const InitOptions& opt = {});
// Logs the end-of-run summary (svc, ipc, hle stubs, modules, threads) and stops the watchdog and the memory guard.
void shutdown();
// The same summary as text (also written to the log by shutdown()).
std::string summary();
bool initialised();
const char* abi_source();   // which ABI header the runtime was built against

}  // namespace nxrt
