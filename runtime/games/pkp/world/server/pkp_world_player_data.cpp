// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the game data the world keeps per player (pkp_world_player_data.h). One mutex guards everything (the game thread reads
// and writes it, the session layer seats players and takes what to send; both rarely).
#include "world/server/pkp_world_player_data.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include "core/pkp_save_files.h"
#include "nxrt/file_write.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::player_data {
namespace {

using proto::kTag;
constexpr const char* kHead = "recompia-world-player-data 1";

struct Data {
    std::set<uint16_t> claims;
    std::map<uint16_t, Fields> friends;
    std::vector<uint8_t> stamp;   // the player's own stamp card (empty: none recorded)
};
struct Seat {
    std::string uuid, name, who;   // name: the join name (the game's m_PlayerName in the acting scope); who: the log label
};

std::mutex g_mu;
std::map<std::string, Data> g_data;
std::array<Seat, players::kSlots> g_seats{};
std::array<bool, players::kSlots> g_send{};
bool g_dirty = false;
double g_flushed_s = 0, g_now_s = 0;
uint64_t g_writes = 0;

std::string path() { return save_files::u8(save_files::save_dir() / "world-server" / "player-data.txt"); }

Data* data_of(unsigned slot) {
    if (slot >= players::kSlots || g_seats[slot].uuid.empty()) return nullptr;
    return &g_data[g_seats[slot].uuid];
}

bool all_zero(const Fields& f) {
    for (uint8_t b : f)
        if (b) return false;
    return true;
}

proto::PlayerData pack(const Data& d) {
    proto::PlayerData p;
    p.claimed.assign(d.claims.begin(), d.claims.end());
    for (const auto& [chara, f] : d.friends) {
        proto::FriendRow r;
        r.chara = chara;
        std::memcpy(r.bytes, f.data(), f.size());
        p.friends.push_back(r);
    }
    p.stamp = d.stamp;
    return p;
}

void mark(unsigned slot) {
    g_dirty = true;
    if (slot < players::kSlots) g_send[slot] = true;
}

void write_locked(double now_s, bool force, const char* why) {
    if (!g_dirty || (!force && now_s - g_flushed_s < kFlushSeconds)) return;
    std::ostringstream o;
    o << kHead << '\n';
    char t[48];
    for (const auto& [uuid, d] : g_data) {
        o << uuid << '\t';
        if (d.claims.empty()) o << '-';
        bool first = true;
        for (uint16_t id : d.claims) {
            o << (first ? "" : ",") << id;
            first = false;
        }
        o << '\t';
        first = true;
        for (const auto& [chara, f] : d.friends) {
            if (all_zero(f)) continue;
            o << (first ? "" : ",") << chara << ':';
            for (uint8_t b : f) {
                std::snprintf(t, sizeof t, "%02x", b);
                o << t;
            }
            first = false;
        }
        if (first) o << '-';
        o << '\t';
        if (d.stamp.empty()) o << '-';
        for (uint8_t b : d.stamp) {
            std::snprintf(t, sizeof t, "%02x", b);
            o << t;
        }
        o << '\n';
    }
    std::string err;
    const std::string p = path();
    g_flushed_s = now_s;
    if (!write_file_atomic(p, o.str(), &err)) {
        NXLOG_W(kTag, "player data: could not write %s (%s): %s; tried again in %.0f s", p.c_str(), why, err.c_str(), kFlushSeconds);
        return;
    }
    g_dirty = false;
    ++g_writes;
    if (force || g_writes <= 3 || g_writes % 60 == 0)
        NXLOG_I(kTag, "player data: %zu players written to %s (%s; write %llu)", g_data.size(), p.c_str(), why,
                static_cast<unsigned long long>(g_writes));
}

}  // namespace

void load() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_data.clear();
    g_dirty = false;
    const std::string p = path();
    std::ifstream f(save_files::from_u8(p));
    if (!f) {
        NXLOG_I(kTag, "player data: none at %s yet: every player starts with no claims and no friendships of its own", p.c_str());
        return;
    }
    std::string line;
    std::getline(f, line);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != kHead) {
        NXLOG_W(kTag, "player data: %s starts with '%s', not '%s': not read (kept until the next write replaces it)", p.c_str(), line.c_str(), kHead);
        return;
    }
    size_t bad = 0, claims = 0, rows = 0, stamps = 0;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
        if (b == std::string::npos || !proto::valid_uuid(line.substr(0, a))) {
            if (++bad <= 5) NXLOG_W(kTag, "player data: a line of %s does not parse: '%s'", p.c_str(), line.c_str());
            continue;
        }
        Data& d = g_data[line.substr(0, a)];
        std::stringstream cs(line.substr(a + 1, b - a - 1));
        for (std::string id; std::getline(cs, id, ',');)
            if (id != "-" && !id.empty()) d.claims.insert(static_cast<uint16_t>(std::strtoul(id.c_str(), nullptr, 10))), ++claims;
        const size_t e = line.find('\t', b + 1);   // a 4th field: the stamp card in hex ("-": none); older files have three
        if (e != std::string::npos) {
            const std::string s = line.substr(e + 1);
            if (s != "-" && s.size() % 2 == 0 && s.size() <= 2 * proto::kMaxStampBytes) {
                d.stamp.resize(s.size() / 2);
                for (size_t k = 0; k < d.stamp.size(); ++k) d.stamp[k] = static_cast<uint8_t>(std::strtoul(s.substr(2 * k, 2).c_str(), nullptr, 16));
                ++stamps;
            }
        }
        std::stringstream fs(line.substr(b + 1, e == std::string::npos ? std::string::npos : e - b - 1));
        for (std::string row; std::getline(fs, row, ',');) {
            const size_t c = row.find(':');
            if (c == std::string::npos || row.size() - c - 1 != 2 * proto::kFriendBytes) continue;
            Fields v{};
            for (size_t k = 0; k < v.size(); ++k) v[k] = static_cast<uint8_t>(std::strtoul(row.substr(c + 1 + 2 * k, 2).c_str(), nullptr, 16));
            d.friends[static_cast<uint16_t>(std::strtoul(row.substr(0, c).c_str(), nullptr, 10))] = v;
            ++rows;
        }
    }
    NXLOG_I(kTag, "player data: %zu players from %s (%zu claims, %zu friendship rows, %zu stamp cards%s)", g_data.size(), p.c_str(), claims, rows,
            stamps, bad ? ", some lines skipped" : "");
}

void seat(unsigned slot, const std::string& uuid, const std::string& name_, const std::string& who_) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_seats[slot] = {uuid, name_, who_};
    const Data& d = g_data[uuid];
    g_send[slot] = true;
    NXLOG_I(kTag, "player data: %s seated in slot %u: %zu claims, %zu friendship rows, %zu stamp card bytes of its own", who_.c_str(), slot,
            d.claims.size(), d.friends.size(), d.stamp.size());
}

void unseat(unsigned slot) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_seats[slot] = {};
    g_send[slot] = false;
}

void resend(unsigned slot) {
    if (slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_send[slot] = !g_seats[slot].uuid.empty();
}

void game_frame(double now_s) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_now_s = now_s;
    write_locked(now_s, false, "changed");
}

bool seated(unsigned slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    return slot < players::kSlots && !g_seats[slot].uuid.empty();
}

std::string who(unsigned slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (slot >= players::kSlots) return "?";
    return g_seats[slot].who.empty() ? "slot " + std::to_string(slot) : g_seats[slot].who + " (slot " + std::to_string(slot) + ")";
}

std::string name(unsigned slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    return slot < players::kSlots ? g_seats[slot].name : std::string();
}

std::string uuid(unsigned slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    return slot < players::kSlots ? g_seats[slot].uuid : std::string();
}

bool claimed(unsigned slot, uint16_t id) {
    std::lock_guard<std::mutex> lk(g_mu);
    const Data* d = data_of(slot);
    return d && d->claims.count(id);
}

void add_claim(unsigned slot, uint16_t id) {
    std::lock_guard<std::mutex> lk(g_mu);
    Data* d = data_of(slot);
    if (!d) return;
    d->claims.insert(id);
    mark(slot);
}

int clear_claim(uint16_t id) {
    std::lock_guard<std::mutex> lk(g_mu);
    int n = 0;
    for (auto& [uuid, d] : g_data) {
        if (!d.claims.erase(id)) continue;
        ++n;
        g_dirty = true;
        for (unsigned s = 0; s < players::kSlots; ++s)
            if (g_seats[s].uuid == uuid) g_send[s] = true;
    }
    return n;
}

std::set<uint16_t> all_claims() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::set<uint16_t> v;
    for (const auto& [uuid, d] : g_data) v.insert(d.claims.begin(), d.claims.end());
    return v;
}

Fields friend_row(unsigned slot, uint16_t chara) {
    std::lock_guard<std::mutex> lk(g_mu);
    const Data* d = data_of(slot);
    if (!d) return Fields{};
    auto it = d->friends.find(chara);
    return it == d->friends.end() ? Fields{} : it->second;
}

std::map<uint16_t, Fields> friend_rows(unsigned slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    const Data* d = data_of(slot);
    return d ? d->friends : std::map<uint16_t, Fields>{};
}

void set_friend_row(unsigned slot, uint16_t chara, const Fields& f) {
    std::lock_guard<std::mutex> lk(g_mu);
    Data* d = data_of(slot);
    if (!d) return;
    d->friends[chara] = f;
    mark(slot);
}

void set_stamp(unsigned slot, const std::vector<uint8_t>& card) {
    std::lock_guard<std::mutex> lk(g_mu);
    Data* d = data_of(slot);
    if (!d) return;
    d->stamp = card;
    mark(slot);
}

void seed_friend_row(const std::string& uuid, uint16_t chara, const Fields& f) {
    if (uuid.empty()) return;
    std::lock_guard<std::mutex> lk(g_mu);
    Data& d = g_data[uuid];
    if (all_zero(f)) d.friends.erase(chara);
    else d.friends[chara] = f;
    g_dirty = true;
}

std::vector<Fields> all_rows(uint16_t chara) {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<Fields> v;
    for (const auto& [uuid, d] : g_data) {
        auto it = d.friends.find(chara);
        if (it != d.friends.end()) v.push_back(it->second);
    }
    return v;
}

std::vector<Send> take() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<Send> v;
    for (unsigned s = 0; s < players::kSlots; ++s) {
        if (!g_send[s] || g_seats[s].uuid.empty()) continue;
        g_send[s] = false;
        v.push_back({s, pack(g_data[g_seats[s].uuid])});
    }
    return v;
}

void flush(double now_s, bool force, const char* why) {
    std::lock_guard<std::mutex> lk(g_mu);
    write_locked(now_s > 0 ? now_s : g_now_s, force, why);
}

}  // namespace nxrt::games::pkp::world::server::player_data
