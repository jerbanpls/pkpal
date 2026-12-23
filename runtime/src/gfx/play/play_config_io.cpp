// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode: the settings files on disk (load_settings, save_settings): controls.ini alone, or the shared controls.ini and the active
// player's own file ([play] player_controls, nxrt/play_files.h). The player's part (play_config_table.h SettingScope) is read from the
// player's file alone; the shared file's player sections are only its seed and are never taken out of it. The file format is described
// in play_types.h.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "nxrt/file_write.h"
#include "ini_text.h"
#include "play_config_table.h"
#include "play_types.h"

namespace nxrt::play {
namespace {

namespace fs = std::filesystem;

// The file's text, without a UTF-8 byte order mark (written by some editors). *f records whether it exists and why it cannot be read.
bool read_file(const std::string& path, std::string* text, FileLoad* f) {
    f->path = path;
    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (ec) {
        f->err = "cannot check " + path + ": " + ec.message();
        return false;
    }
    if (!exists) return false;   // a first run: no file yet, not an error
    f->existed = true;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        f->err = "cannot open " + path;
        return false;
    }
    text->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (text->compare(0, 3, "\xEF\xBB\xBF") == 0) text->erase(0, 3);
    return true;
}

// One file's settings: its text read as `part`, or the factory settings when it is missing or does not parse (f->ok false).
Settings parse_file(const std::string& text, bool have, FilePart part, FileLoad* f) {
    Settings s;
    if (!have) return default_settings();
    std::string perr;
    if (!parse_settings(text, &s, &perr, &f->warnings, part)) {
        f->err = f->path + ": " + perr;
        return default_settings();
    }
    f->ok = true;
    f->migrated = s.migrated;
    f->migration_added = s.migration_added;
    return s;
}

// Any [bindings.<ctx>] header: the text holds a player's part (play_config.cpp reads it the same way).
bool has_bindings(const std::string& text) {
    for (const std::string& raw : cfg::split_lines(text))
        if (cfg::lower(cfg::trim(raw)).compare(0, 10, "[bindings.") == 0) return true;
    return false;
}

// The player's part of `from` (every Player-scope row, [padmap], [switch], the bindings) goes over `to`'s. A row moves through its own
// writer and reader, as a save and a load would move it.
void take_player_part(const Settings& from, Settings* to) {
    for (const SettingDef& d : settings_table()) {
        if (!setting_written(d) || setting_scope(d) != SettingScope::Player) continue;
        std::string msg;
        setting_read(d, setting_key(d), setting_write(d, from), to, &msg);   // its own writer's text: always read back
    }
    for (const SettingSection& sec : setting_sections()) {
        if (sec.scope != SettingScope::Player) continue;
        if (sec.kind == SectionKind::PadMap) std::copy(std::begin(from.pad.remap), std::end(from.pad.remap), std::begin(to->pad.remap));
        if (sec.kind == SectionKind::Switch) std::copy(std::begin(from.out), std::end(from.out), std::begin(to->out));
    }
    to->bindings = from.bindings;
}

}  // namespace

bool load_settings(const SettingsFiles& files, Settings* out, FileLoad* shared, FileLoad* player) {
    std::string shared_text;
    const bool have_shared = read_file(files.shared, &shared_text, shared);
    if (!files.split()) {
        *out = parse_file(shared_text, have_shared, FilePart::Whole, shared);
        return shared->ok || !shared->existed;
    }
    Settings s = parse_file(shared_text, have_shared, FilePart::Pc, shared);
    std::string player_text;
    Settings p;
    if (read_file(files.player, &player_text, player)) {
        p = parse_file(player_text, true, FilePart::Player, player);
    } else if (!player->existed && player->err.empty()) {
        // A player's first start: the player's part of the shared file (the bindings and mouse from before the split), the factory's
        // when it has none (a hand-made file without bindings sections).
        player->made = true;
        player->seeded = have_shared && has_bindings(shared_text);
        FileLoad seed;
        seed.path = files.shared;
        p = parse_file(shared_text, player->seeded, FilePart::Player, &seed);
        player->migration_added = seed.migration_added;
    } else {
        p = default_settings();
    }
    take_player_part(p, &s);
    *out = s;
    return (shared->ok || !shared->existed) && (player->ok || !player->existed);
}

bool save_settings(const SettingsFiles& files, const Settings& s, std::string* err) {
    if (!files.split()) return write_file_atomic(files.shared, format_settings(s), err);
    if (!write_file_atomic(files.player, format_settings(s, FilePart::Player), err)) return false;
    // The shared file stays a whole controls.ini: the PC's part as it is now, and the player's sections it holds as they are on disk
    // (the controls of the players from before the files were split, for a start without a player's file: an older release, no
    // profiles). They are read here again rather than kept from the load, so a launcher edit since then is not undone. When they cannot
    // be read (the file cannot be opened, or a player section does not parse) the file gets the factory's player sections, as a whole
    // file did, and is first kept as .bad, as the load keeps an unreadable file (play_startup.cpp).
    std::string text;
    FileLoad on_disk;
    const bool have = read_file(files.shared, &text, &on_disk);
    Settings whole = s;
    take_player_part(parse_file(text, have, FilePart::Player, &on_disk), &whole);
    if (on_disk.existed && !(have && on_disk.ok)) {
        std::error_code ec;
        fs::copy_file(files.shared, files.shared + ".bad", fs::copy_options::overwrite_existing, ec);
    }
    return write_file_atomic(files.shared, format_settings(whole), err);
}

}  // namespace nxrt::play
