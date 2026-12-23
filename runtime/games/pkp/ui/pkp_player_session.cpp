// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pkp_player_session.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <utility>

#include "nxrt/file_write.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::player_session {
namespace {

constexpr size_t kMaxFile = 128 * 1024, kMaxId = 64, kMaxName = 256, kMaxPlayers = 256;

// Reads only the bounded snapshot the launcher writes; it is not a profile store reader.
class Reader {
    std::ifstream file_;
public:
    explicit Reader(const std::filesystem::path& path) : file_(path, std::ios::binary | std::ios::ate) {
        const auto n = file_.tellg();
        if (n < 16 || n > static_cast<std::streamoff>(kMaxFile)) file_.setstate(std::ios::failbit);
        else file_.seekg(0);
    }
    bool bytes(char* out, size_t n) { return static_cast<bool>(file_.read(out, static_cast<std::streamsize>(n))); }
    bool number(uint32_t& n) {
        std::array<unsigned char, 4> b{};
        if (!bytes(reinterpret_cast<char*>(b.data()), b.size())) return false;
        n = uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
        return true;
    }
    bool text(std::string& s, size_t max) {
        uint32_t n = 0;
        if (!number(n) || n > max) return false;
        s.resize(n);
        return bytes(s.data(), n) && s.find('\0') == std::string::npos;
    }
    bool end() { return file_ && file_.peek() == std::char_traits<char>::eof(); }
};

bool safe_id(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

}  // namespace

List read() {
    List list;
    const char* dir = std::getenv("RECOMPIA_SESSION_DIR");
    if (!dir || !*dir) {
        list.error = "Player selection is available when singleplayer is started through PKPal or --play. Co-op keeps its own players.";
        return list;
    }
    list.directory = std::u8string(reinterpret_cast<const char8_t*>(dir));
    const auto& root = list.directory;
    Reader r(root / "players.bin");
    std::array<char, 8> magic{};
    uint32_t active = 0, count = 0;
    bool ok = r.bytes(magic.data(), magic.size()) && std::string_view(magic.data(), magic.size()) == "RCPPLY01"
        && r.number(active) && r.number(count) && count > 0 && count <= kMaxPlayers && active < count;
    for (uint32_t i = 0; ok && i < count; ++i) {
        Player p;
        ok = r.text(p.id, kMaxId) && safe_id(p.id) && r.text(p.name, kMaxName)
            && std::none_of(list.players.begin(), list.players.end(), [&](const Player& other) { return p.id == other.id; });
        if (ok) list.players.push_back(std::move(p));
    }
    if (!ok || !r.end()) {
        list.players.clear();
        list.error = "The player list could not be read. Close the game and choose a player in the launcher.";
        NXLOG_W("pkp", "player session: malformed or unsupported snapshot");
        return list;
    }
    list.active = list.next = static_cast<int>(active);
    std::ifstream pending(root / "next-player", std::ios::binary);
    std::array<char, kMaxId + 2> request{};
    pending.read(request.data(), request.size());
    const size_t n = static_cast<size_t>(pending.gcount());
    if (n > 0 && n <= kMaxId + 1 && request[n - 1] == '\n') {
        const std::string_view id(request.data(), n - 1);
        for (size_t i = 0; i < list.players.size(); ++i)
            if (list.players[i].id == id) list.next = static_cast<int>(i);
    }
    return list;
}

bool request(const List& list, int index, std::string* error) {
    if (index < 0 || static_cast<size_t>(index) >= list.players.size() || list.directory.empty()) {
        if (error) *error = "That player is not in this session's list.";
        return false;
    }
    const auto path = list.directory / "next-player";
    const auto utf8 = path.u8string();
    const std::string filename(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    if (!write_file_atomic(filename, list.players[index].id + "\n", error)) return false;
    NXLOG_I("pkp", "player session: next-start player queued (index %d); current account unchanged", index);
    return true;
}

}  // namespace nxrt::games::pkp::player_session
