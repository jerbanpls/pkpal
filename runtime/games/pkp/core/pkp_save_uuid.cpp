// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: repair of the shared player UUID (pkp_save_uuid.h). CMNDAT layout from berichan/PokoHex (GPL-3.0, SaveFile.cs):
// magic 0x31227687, end of the compressed data at +0x10, zlib stream from 0x130. The rewrite is the one work/tools/pkp_uuid.py made
// (checked in game: a save so changed joins a host made from the same original save).
#include "core/pkp_save_uuid.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_files.h"
#include "core/pkp_settings.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "miniz.h"
#include "nxrt/log.h"
#include "nxrt/entropy.h"
#include "nxrt/file_write.h"

namespace nxrt::games::pkp {
namespace {

namespace stdfs = std::filesystem;
constexpr const char* kTag = "pkp";

// The UUID every save made before the RandomEntropy fix has (in memory order, as the save stores it).
constexpr uint8_t kShared[16] = {0xb9, 0xae, 0x85, 0xed, 0x20, 0xe7, 0x4f, 0x6b, 0x89, 0xa1, 0x9f, 0x30, 0xfc, 0xf9, 0xf0, 0xf9};
constexpr uint32_t kCmnMagic = 0x31227687;
constexpr size_t kCmnHeader = 0x130;
constexpr size_t kCmnEndAt = 0x10;
constexpr size_t kCmnVersionAt = 4;
constexpr size_t kUserIdAt = 0x61;   // SYDAT: the player's UUID

// Where an unpacked CMNDAT keeps the player's look and name, by the version of the game that wrote it.
struct CmnLayout {
    uint32_t since;      // CMNDAT versions from this one on
    size_t look, look_bytes, name, name_langs;
    uint8_t look_max;    // the highest byte a real look holds
};
constexpr CmnLayout kCmn201 = {0, 0x21ff84, 12, 0x46e0cc, 9, 0x7f}, kCmn300 = {0x02000258, 0x22039e, 22, 0x478a81, 10, 0xb5};

using Bytes = std::vector<uint8_t>;

using save_files::u8;

bool read_all(const stdfs::path& p, Bytes* out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return f.good() || f.eof();
}

// Writes next to the file, then replaces it with one rename, once the data is on the disk.
bool write_replace(const stdfs::path& p, const Bytes& b) {
    stdfs::path tmp = p;
    tmp += ".uuidtmp";   // not wstring(): libstdc++ converts it with the "C" locale and throws on a non-ASCII save path
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
        f.flush();
        if (!f) return false;
    }
    if (!flush_file(tmp) && MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    std::error_code ec;
    stdfs::remove(tmp, ec);
    return false;
}

size_t replace_all(Bytes& b, const uint8_t* from, const uint8_t* to) {
    size_t n = 0;
    if (b.size() < 16) return 0;
    for (size_t i = 0; i + 16 <= b.size();) {
        if (std::memcmp(b.data() + i, from, 16) == 0) {
            std::memcpy(b.data() + i, to, 16);
            ++n;
            i += 16;
        } else {
            ++i;
        }
    }
    return n;
}

uint32_t rd32(const Bytes& b, size_t at) {
    uint32_t v;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}

// A file with the UUID replaced: *count places, *out the new contents. False when it cannot be read or is not the expected layout.
bool rewrite(const stdfs::path& p, bool cmndat, const uint8_t* uuid, size_t* count, Bytes* out, std::string* why) {
    Bytes file;
    if (!read_all(p, &file)) { *why = "cannot be read"; return false; }
    if (!cmndat) {
        *out = file;
        *count = replace_all(*out, kShared, uuid);
        return true;
    }
    if (file.size() < kCmnHeader || rd32(file, 0) != kCmnMagic) { *why = "not a game common save"; return false; }
    const uint32_t end = rd32(file, kCmnEndAt);
    if (end <= kCmnHeader || end > file.size()) { *why = "bad compressed size"; return false; }
    size_t raw_n = 0;
    void* raw_p = tinfl_decompress_mem_to_heap(file.data() + kCmnHeader, end - kCmnHeader, &raw_n, TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (!raw_p) { *why = "does not decompress"; return false; }
    Bytes raw(static_cast<uint8_t*>(raw_p), static_cast<uint8_t*>(raw_p) + raw_n);
    mz_free(raw_p);
    *count = replace_all(raw, kShared, uuid);
    if (*count == 0) { *out = file; return true; }
    size_t z_n = 0;
    const int flags = static_cast<int>(tdefl_create_comp_flags_from_zip_params(9, 15, MZ_DEFAULT_STRATEGY));   // zlib header, level 9
    void* z_p = tdefl_compress_mem_to_heap(raw.data(), raw.size(), &z_n, flags);
    if (!z_p) { *why = "does not compress"; return false; }
    Bytes z(static_cast<uint8_t*>(z_p), static_cast<uint8_t*>(z_p) + z_n);
    mz_free(z_p);
    // the round trip must give back exactly what was meant to be written
    size_t back_n = 0;
    void* back = tinfl_decompress_mem_to_heap(z.data(), z.size(), &back_n, TINFL_FLAG_PARSE_ZLIB_HEADER);
    const bool same = back && back_n == raw.size() && std::memcmp(back, raw.data(), raw.size()) == 0;
    if (back) mz_free(back);
    if (!same) { *why = "round trip differs"; return false; }
    const size_t new_end = kCmnHeader + z.size();
    if (new_end > 0x7fffffff) { *why = "too large"; return false; }
    out->assign((std::max)(new_end, file.size()), 0);   // as pkp_uuid.py: never shorter than before, zeros after the stream
    std::memcpy(out->data(), file.data(), kCmnHeader);
    std::memcpy(out->data() + kCmnHeader, z.data(), z.size());
    const uint32_t e32 = static_cast<uint32_t>(new_end);
    std::memcpy(out->data() + kCmnEndAt, &e32, 4);
    return true;
}

std::string uuid_str(const uint8_t* u) {
    char s[40];
    std::snprintf(s, sizeof s, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", u[0], u[1], u[2], u[3], u[4], u[5], u[6],
                  u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    return s;
}

void repair() {
    const stdfs::path root = save_files::account_dir();
    std::error_code ec;
    if (!stdfs::is_directory(root, ec)) return;   // no save yet: a new game gets a random UUID now
    if (save_files::commit_pending()) {
        NXLOG_W(kTag, "player UUID: not checked, the save has an interrupted commit (%s.commit) the game finishes first; checked again next start",
                u8(root).c_str());
        return;
    }
    struct Part {
        const char* rel;
        bool cmndat;
        size_t count = 0;
        Bytes data;
    };
    // SYDAT first: it says which UUID a repair that was cut off had chosen
    Part parts[] = {{"S00/SYDAT.BIN", false}, {"G00/CMNDAT.BIN", true}, {"B00/CMNDAT.BIN", true}};

    uint8_t uuid[16];
    do {
        entropy::fill(uuid, sizeof uuid);
        uuid[6] = static_cast<uint8_t>((uuid[6] & 0x0F) | 0x40);   // version 4
        uuid[8] = static_cast<uint8_t>((uuid[8] & 0x3F) | 0x80);   // RFC 4122 variant
    } while (std::memcmp(uuid, kShared, 16) == 0);
    Bytes system;
    static const uint8_t kNone[16] = {};
    if (read_all(root / parts[0].rel, &system) && system.size() >= kUserIdAt + 16 && std::memcmp(system.data() + kUserIdAt, kShared, 16) != 0 &&
        std::memcmp(system.data() + kUserIdAt, kNone, 16) != 0)
        std::memcpy(uuid, system.data() + kUserIdAt, 16);

    size_t total = 0;
    for (Part& pt : parts) {
        const stdfs::path p = root / stdfs::path(pt.rel);
        if (!stdfs::is_regular_file(p, ec)) continue;
        std::string why;
        if (!rewrite(p, pt.cmndat, uuid, &pt.count, &pt.data, &why)) {
            NXLOG_W(kTag, "player UUID: %s %s; the save is left as it is", u8(p).c_str(), why.c_str());
            return;
        }
        total += pt.count;
    }
    if (total == 0) {
        NXLOG_I(kTag, "player UUID: this save has its own (not the shared one), nothing to repair");
        return;
    }

    // a copy of the whole account folder first
    stdfs::path backup;
    std::string error;
    if (!save_files::copy_account("uuid-backup", 0, &backup, &error)) {
        NXLOG_E(kTag, "player UUID: the backup to %s failed (%s); the save is left as it is", u8(backup).c_str(), error.c_str());
        return;
    }

    for (const Part& pt : parts) {
        if (pt.count == 0) continue;
        const stdfs::path p = root / stdfs::path(pt.rel);
        if (write_replace(p, pt.data)) continue;
        const DWORD err = GetLastError();
        // put back what was already written, from the backup; the parts from this one on are still the player's own
        bool whole = true;
        for (const Part& q : parts) {
            if (&q == &pt) break;
            Bytes old;
            if (q.count) whole &= read_all(backup / stdfs::path(q.rel), &old) && write_replace(root / stdfs::path(q.rel), old);
        }
        NXLOG_E(kTag, "player UUID: writing %s failed (Win32 error %lu); the save %s %s", u8(p).c_str(), static_cast<unsigned long>(err),
                whole ? "is as it was. A copy:" : "could not be put back whole. Its copy from before:", u8(backup).c_str());
        return;
    }
    NXLOG_W(kTag, "player UUID: this save had %s, the UUID every save made with older builds shares (Link Play refused visits with error "
            "9005); now %s (%zu places: S00 %zu, G00 %zu, B00 %zu). Backup: %s",
            uuid_str(kShared).c_str(), uuid_str(uuid).c_str(), total, parts[0].count, parts[1].count, parts[2].count, u8(backup).c_str());
}

}  // namespace

void save_uuid_repair() {
    static std::atomic<bool> done{false};
    if (done.exchange(true)) return;
    if (!settings::get_bool(settings::Key::UuidRepair)) {
        NXLOG_I(kTag, "player UUID: repair off ([pkp] uuid_repair = false)");
        return;
    }
    repair();
}

bool save_identity(std::string* uuid_hex, std::string* name, std::string* why) {
    constexpr size_t kUserNameAt = 0x40, kUserNameSize = 0x21;
    const stdfs::path p = save_files::account_dir() / "S00" / "SYDAT.BIN";
    Bytes b;
    if (!read_all(p, &b)) {
        *why = "no " + u8(p);
        return false;
    }
    if (b.size() < kUserIdAt + 16) {
        *why = u8(p) + " is " + std::to_string(b.size()) + " bytes, too short";
        return false;
    }
    static const uint8_t kZero[16] = {};
    if (std::memcmp(b.data() + kUserIdAt, kZero, 16) == 0) {
        *why = u8(p) + " has no player UUID (all zero)";
        return false;
    }
    char hex[33];
    for (size_t i = 0; i < 16; ++i) std::snprintf(hex + 2 * i, 3, "%02x", b[kUserIdAt + i]);
    *uuid_hex = hex;
    const char* n = reinterpret_cast<const char*>(b.data() + kUserNameAt);
    name->assign(n, strnlen(n, kUserNameSize));
    return true;
}

namespace {

bool read_cmndat_unpacked(Bytes* raw_out, const CmnLayout** at, std::string* why, bool log_src) {
    // A world client's save holds only S00; the launcher puts the player's own single-player CMNDAT beside it (#1264,
    // launcher world_server.rs LOOK_SOURCE_DIR), outside account/ so the game never loads it.
    const stdfs::path own = save_files::account_dir() / "G00" / "CMNDAT.BIN";
    const stdfs::path copy = save_files::save_dir() / "look-source" / "CMNDAT.BIN";
    std::error_code ec;
    const stdfs::path p = stdfs::is_regular_file(own, ec) ? own : copy;
    Bytes file;
    if (!read_all(p, &file)) {
        *why = "no " + u8(own) + " and no " + u8(copy) + " (no single-player save)";
        return false;
    }
    if (log_src)
        NXLOG_I(kTag, "look: read from %s (%s)", u8(p).c_str(), p == own ? "this launch's own save" : "the launcher's copy of the single-player save");
    if (file.size() < kCmnHeader || rd32(file, 0) != kCmnMagic) {
        *why = u8(p) + " is not a game common save";
        return false;
    }
    *at = rd32(file, kCmnVersionAt) >= kCmn300.since ? &kCmn300 : &kCmn201;
    const uint32_t end = rd32(file, kCmnEndAt);
    if (end <= kCmnHeader || end > file.size()) {
        *why = u8(p) + " has a bad compressed size";
        return false;
    }
    size_t raw_n = 0;
    void* raw_p = tinfl_decompress_mem_to_heap(file.data() + kCmnHeader, end - kCmnHeader, &raw_n, TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (!raw_p) {
        *why = u8(p) + " does not decompress";
        return false;
    }
    const uint8_t* raw = static_cast<const uint8_t*>(raw_p);
    raw_out->assign(raw, raw + raw_n);
    mz_free(raw_p);
    return true;
}

}  // namespace

bool save_look(std::vector<uint8_t>* look, std::string* why) {
    // m_CharacterCreate[0] in the unpacked CMNDAT (record 0 = the owner's look). The file keeps sex and parts, then the old colours, then
    // the bytes 3.0.0 added; the game's record has those before the colours.
    namespace L = layout;
    constexpr size_t kOld = L::kLookBaseParts + L::kLookColours;
    const CmnLayout* at = nullptr;
    Bytes raw;
    if (!read_cmndat_unpacked(&raw, &at, why, true)) return false;
    if (raw.size() < at->look + at->look_bytes) {
        *why = "CMNDAT is too short for the look (" + std::to_string(raw.size()) + " bytes unpacked)";
        return false;
    }
    const uint8_t* f = raw.data() + at->look;
    bool sane = f[0] <= 1, any = false;   // sex 0 / 1; every part and colour index is small; all zero is no look
    for (size_t i = 0; i < at->look_bytes; ++i) sane = sane && f[i] <= at->look_max, any = any || f[i] != 0;
    if (!sane || !any) {
        *why = "CMNDAT holds no look where this game version keeps it (another save version?)";
        look->clear();
        return false;
    }
    look->assign(L::kLookBytes, 0);
    uint8_t* out = look->data();
    std::copy_n(f, L::kLookBaseParts, out);
    std::copy_n(f + L::kLookBaseParts, L::kLookColours, out + L::kLookBaseParts + L::kLookNewParts);
    uint8_t &hat = out[2], &fresh = out[L::kLookBaseParts];
    if (at->look_bytes == kOld + L::kLookNewParts) {
        std::copy_n(f + kOld, L::kLookNewParts, &fresh);
    } else if (hat == 7) {   // an older save: two hats became a part of their own, moved as the game does when it loads one
        hat = 0;
        fresh = 1;
    } else if (hat == 0x20) {
        fresh = 2;
    }
    return true;
}

bool save_character_name(std::string* name, std::string* why) {
    // m_PlayerName in unpacked CMNDAT: a slot of 0x19 bytes NUL-ended UTF-8 per language.
    constexpr size_t kNameStride = 0x19;
    const CmnLayout* at = nullptr;
    Bytes raw;
    if (!read_cmndat_unpacked(&raw, &at, why, false)) return false;
    if (raw.size() < at->name + kNameStride * at->name_langs) {
        *why = "CMNDAT is too short for m_PlayerName (" + std::to_string(raw.size()) + " bytes unpacked)";
        return false;
    }
    for (size_t i = 0; i < at->name_langs; ++i) {
        const char* p = reinterpret_cast<const char*>(raw.data() + at->name + i * kNameStride);
        const size_t n = strnlen(p, kNameStride);
        if (n > 0) {
            name->assign(p, n);
            return true;
        }
    }
    *why = "m_PlayerName is empty in every language slot";
    return false;
}

namespace {
void install(const FeatureInstall&) { save_uuid_repair(); }
}  // namespace

const Feature kSaveUuidFeature = {.name = "save_uuid", .install = &install};

}  // namespace nxrt::games::pkp
