// SPDX-License-Identifier: GPL-3.0-or-later
// Configuration: an ini file, optionally a second file layered over it, plus environment-variable switches.
//   [section]
//   key = value        ; comment    # comment
// Lookup order for config_get_*("diag", "watchdog_seconds", def):
//   1. environment variable NXRT_DIAG_WATCHDOG_SECONDS   (NXRT_ + upper-case section + '_' + upper-case key)
//   2. command-line override (config_set_cli, source "cli")
//   3. the layer's value (config_load_layer): a file of the same grammar whose keys win over the ini's
//   4. the ini value (config_set values included), except for a key the layer owns (config_set_layer_owner) while a layer is loaded
//   5. the default
// Keys outside any section use the section name "" and the env name NXRT_<KEY>.
#pragma once
#include <cstdint>
#include <string>

namespace nxrt {

// Loads (replaces) the ini from a file. Returns false when the file cannot be read (the config stays empty). The layer is kept.
bool config_load_file(const char* path);
// Empties the ini and drops the layer (its keys and its path).
void config_clear();
// Programmatic override, as if it were in the ini (tests, defaults). Env, CLI and the layer still win over it.
void config_set(const char* section, const char* key, const char* value);
// Command-line override (source "cli"): wins over the layer and the ini; env still wins over it.
void config_set_cli(const char* section, const char* key, const char* value);

// The layer: a second file whose keys win over the ini's (and lose to env), loaded once at start (nxrt::init, InitOptions::layer_key).
// Loading replaces the previous layer. The path is kept even when the file does not exist yet: the layer is then empty and the first
// config_layer_store creates the file. False when there is no such file or it cannot be read (the layer is empty then).
bool config_load_layer(const char* path);
// The layer's file, or "" when none was loaded.
std::string config_layer_path();
// A value saved to the layer: in force at once (it wins over the ini and config_set) and written into the layer's file in place
// (nxrt/ini_edit.h; the rest of the file kept, the file and its folder created when missing, written atomically). False with *err when
// no layer is loaded or the file could not be written; the value stays in force either way when a layer is loaded.
bool config_layer_store(const char* section, const char* key, const char* value, std::string* err);
// The keys the layer owns (nxrt::init sets it from game::Info::player_key; null: none). While a layer is loaded, such a key is read from
// env and the layer only: a value in the ini (or config_set) is not used, and a key the layer lacks reads its default. The ini keeps its
// own value of the key untouched, for a start without a layer (an older release, no player named). `owns` gets the names as queried.
void config_set_layer_owner(bool (*owns)(const char* section, const char* key));

std::string config_get_str(const char* section, const char* key, const char* def = "");
int64_t config_get_int(const char* section, const char* key, int64_t def = 0);      // decimal, 0x hex, optional k/m/g suffix not supported
double config_get_double(const char* section, const char* key, double def = 0.0);
bool config_get_bool(const char* section, const char* key, bool def = false);       // 1/0 true/false yes/no on/off, case-insensitive
bool config_has(const char* section, const char* key);                              // set by env or ini

// Where a value came from: "env", "cli", "layer", "ini" or "default". For the startup dump.
const char* config_source(const char* section, const char* key);
// Logs (Info, tag "config") every key read so far with its effective value and source.
void config_log_effective();
// Caches lookups per thread from now on (on = true) or stops caching. The caller promises that the process environment does not
// change any more (the cache cannot see _putenv); ini changes through this API are seen at once. [config] cache = false refuses.
// Returns whether the cache is on. nxrt::init turns it on when InitOptions::cache_env is set (the game exe).
bool config_cache_env(bool on);
// The environment variable name used for a key, e.g. NXRT_DIAG_WATCHDOG_SECONDS.
std::string config_env_name(const char* section, const char* key);

}  // namespace nxrt
