// SPDX-License-Identifier: GPL-3.0-or-later
// World server: per-world server.toml configuration (pkp_world_server_config.h).
#include "world/server/pkp_world_server_config.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "core/pkp_save_files.h"
#include "nxrt/config.h"
#include "nxrt/file_write.h"
#include "nxrt/log.h"
#include "nxrt/text.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::server_config {
namespace {

using proto::kTag;

bool locked_by_env_or_cli(const char* section, const char* key) {
    const char* src = nxrt::config_source(section, key);
    return std::strcmp(src, "env") == 0 || std::strcmp(src, "cli") == 0;
}

std::string toml_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool parse_toml_string(const std::string& raw, std::string* out) {
    const std::string s = text::trim(raw);
    if (s.size() < 2 || (s.front() != '"' && s.front() != '\'')) return false;
    const char quote = s.front();
    std::string v;
    for (size_t i = 1; i < s.size(); ++i) {
        const char c = s[i];
        if (quote == '"' && c == '\\' && i + 1 < s.size()) {
            const char n = s[++i];
            if (n == 'n') v.push_back('\n');
            else if (n == 'r') v.push_back('\r');
            else if (n == 't') v.push_back('\t');
            else v.push_back(n);
        } else if (c == quote) {
            // allow trailing whitespace or inline # comment
            const std::string rest = text::trim(s.substr(i + 1));
            if (!rest.empty() && rest.front() != '#') return false;
            *out = std::move(v);
            return true;
        } else {
            v.push_back(c);
        }
    }
    return false;
}

bool parse_toml_int(const std::string& raw, int* out) {
    std::string s = raw;
    const size_t hash = s.find('#');
    if (hash != std::string::npos) s.resize(hash);
    s = text::trim(s);
    if (s.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    *out = static_cast<int>(v);
    return true;
}

bool parse_toml_bool(const std::string& raw, bool* out) {
    std::string s = raw;
    const size_t hash = s.find('#');
    if (hash != std::string::npos) s.resize(hash);
    s = text::lower(text::trim(s));
    if (s == "true" || s == "1" || s == "yes" || s == "on") {
        *out = true;
        return true;
    }
    if (s == "false" || s == "0" || s == "no" || s == "off") {
        *out = false;
        return true;
    }
    return false;
}

std::string format_default(const Values& v) {
    std::ostringstream os;
    os << "# PKPal world server configuration\n"
       << "# Command-line flags (--port, --password, --max-players) and NXRT_* environment variables win over this file.\n\n"
       << "world_name = " << toml_escape(v.world_name) << "\n"
       << "port = " << v.port << "\n"
       << "max_players = " << v.max_players << "\n"
       << "password = " << toml_escape(v.password) << "\n"
       << "autosave_minutes = " << v.autosave_minutes << "\n"
       << "backup_every = " << v.backup_every << "\n"
       << "backups_kept = " << v.backups_kept << "\n"
       << "# When true, freezes the world clock and AI while 0 players are connected; the world date then lags real time permanently by the total time paused.\n"
       << "pause_when_empty = " << (v.pause_when_empty ? "true" : "false") << "\n"
       << "log_level = " << toml_escape(v.log_level) << "\n"
       << "relay = " << toml_escape(v.relay) << "\n"
       << "server_id = " << toml_escape(v.server_id) << "\n"
       << "# Automatic single-player save import runs whenever world-server/players.txt does not exist (first boot or if players.txt is removed).\n"
       << "import_uuid = " << toml_escape(v.import_uuid) << "\n";
    return os.str();
}

void apply_int(const char* key, int value, const char* toml_key) {
    if (locked_by_env_or_cli("pkp", key)) {
        NXLOG_I(kTag, "server_config: ignoring server.toml %s = %d (overridden by %s)", toml_key, value, nxrt::config_source("pkp", key));
        return;
    }
    nxrt::config_set("pkp", key, std::to_string(value).c_str());
}

void apply_bool(const char* key, bool value, const char* toml_key) {
    if (locked_by_env_or_cli("pkp", key)) {
        NXLOG_I(kTag, "server_config: ignoring server.toml %s = %s (overridden by %s)", toml_key, value ? "true" : "false",
                nxrt::config_source("pkp", key));
        return;
    }
    nxrt::config_set("pkp", key, value ? "true" : "false");
}

void apply_str(const char* key, const std::string& value, const char* toml_key, bool secret = false) {
    if (locked_by_env_or_cli("pkp", key)) {
        NXLOG_I(kTag, "server_config: ignoring server.toml %s (overridden by %s)", toml_key, nxrt::config_source("pkp", key));
        return;
    }
    nxrt::config_set("pkp", key, value.c_str());
    if (!secret) NXLOG_D(kTag, "server_config: [pkp] %s = '%s' (server.toml)", key, value.c_str());
}

}  // namespace

Values load() {
    Values v;
    const std::filesystem::path dir = save_files::save_dir();
    const std::filesystem::path file = dir / "server.toml";
    const std::string path_u8 = save_files::u8(file);

    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) {
        std::filesystem::create_directories(dir, ec);
        std::string err;
        if (nxrt::write_file_atomic(path_u8, format_default(v), &err))
            NXLOG_I(kTag, "server_config: wrote default %s", path_u8.c_str());
        else
            NXLOG_W(kTag, "server_config: could not write default %s: %s", path_u8.c_str(), err.c_str());
        return v;
    }

    std::ifstream in(file);
    if (!in) {
        NXLOG_W(kTag, "server_config: could not open %s; using defaults/ini", path_u8.c_str());
        return v;
    }

    bool has_port = false, has_max = false, has_pass = false, has_auto = false, has_every = false, has_keep = false, has_log = false,
         has_relay = false, has_sid = false, has_import = false, has_pause = false;
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        ++lineno;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = text::trim(line);
        if (t.empty() || t.front() == '#' || t.front() == '[') continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) {
            NXLOG_W(kTag, "server_config: %s:%d: expected key = value", path_u8.c_str(), lineno);
            continue;
        }
        const std::string k = text::lower(text::trim(t.substr(0, eq)));
        const std::string raw = t.substr(eq + 1);
        std::string sv;
        int iv = 0;
        bool bv = false;
        if (k == "world_name" && parse_toml_string(raw, &sv)) {
            v.world_name = sv;
        } else if (k == "port" && parse_toml_int(raw, &iv)) {
            v.port = iv;
            has_port = true;
        } else if (k == "max_players" && parse_toml_int(raw, &iv)) {
            v.max_players = iv;
            has_max = true;
        } else if (k == "password" && parse_toml_string(raw, &sv)) {
            v.password = sv;
            has_pass = true;
        } else if (k == "autosave_minutes" && parse_toml_int(raw, &iv)) {
            v.autosave_minutes = iv;
            has_auto = true;
        } else if (k == "backup_every" && parse_toml_int(raw, &iv)) {
            v.backup_every = iv;
            has_every = true;
        } else if (k == "backups_kept" && parse_toml_int(raw, &iv)) {
            v.backups_kept = iv;
            has_keep = true;
        } else if (k == "pause_when_empty" && parse_toml_bool(raw, &bv)) {
            v.pause_when_empty = bv;
            has_pause = true;
        } else if (k == "log_level" && parse_toml_string(raw, &sv)) {
            v.log_level = sv;
            has_log = true;
        } else if (k == "relay" && parse_toml_string(raw, &sv)) {
            v.relay = sv;
            has_relay = true;
        } else if (k == "server_id" && parse_toml_string(raw, &sv)) {
            v.server_id = sv;
            has_sid = true;
        } else if (k == "import_uuid" && parse_toml_string(raw, &sv)) {
            v.import_uuid = sv;
            has_import = true;
        } else {
            NXLOG_W(kTag, "server_config: %s:%d: unknown or invalid entry '%s'", path_u8.c_str(), lineno, k.c_str());
        }
    }

    if (has_port) apply_int("world_port", v.port, "port");
    if (has_max) apply_int("world_max_players", v.max_players, "max_players");
    if (has_pass) apply_str("world_password", v.password, "password", true);
    if (has_auto) apply_int("world_autosave_minutes", v.autosave_minutes, "autosave_minutes");
    if (has_every) apply_int("world_backup_every", v.backup_every, "backup_every");
    if (has_keep) apply_int("world_backups_kept", v.backups_kept, "backups_kept");
    if (has_relay) apply_str("world_relay", v.relay, "relay");
    if (has_sid) apply_str("world_server_id", v.server_id, "server_id");
    if (has_import) apply_str("world_import_uuid", v.import_uuid, "import_uuid");
    if (has_pause) apply_bool("world_pause_when_empty", v.pause_when_empty, "pause_when_empty");
    if (has_log && !v.log_level.empty()) {
        if (locked_by_env_or_cli("log", "level")) {
            NXLOG_I(kTag, "server_config: ignoring server.toml log_level = '%s' (overridden by %s)", v.log_level.c_str(),
                    nxrt::config_source("log", "level"));
        } else {
            nxrt::config_set("log", "level", v.log_level.c_str());
            nxrt::log_set_level(nxrt::log_parse_level(v.log_level.c_str(), nxrt::log_level()));
        }
    }

    NXLOG_I(kTag,
            "server_config: loaded %s (world '%s', port %d, max_players %d, password %s, autosave %d min, backup every %d, keep %d, pause_empty %s, "
            "log_level '%s', relay '%s', server id '%s')",
            path_u8.c_str(), v.world_name.c_str(), v.port, v.max_players, v.password.empty() ? "none" : "set",
            v.autosave_minutes, v.backup_every, v.backups_kept, v.pause_when_empty ? "true" : "false", v.log_level.c_str(), v.relay.c_str(),
            v.server_id.c_str());
    return v;
}

}  // namespace nxrt::games::pkp::world::server::server_config
