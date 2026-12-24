// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_shaders.h"
#include "nvn_shaders_internal.h"
#include "nvn_shaders_parse.h"
#include "nvn_fnv.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <unordered_set>

#include <nxrt/ftrace.h>
#include <nxrt/config.h>
#include <nxrt/gauge.h>
#include <nxrt/log.h>

#include <zstd.h>

namespace nxrt::nvn::be {

using namespace shader_files;

// ---- the runtime cache ----------------------------------------------------------------------------------------------

// The cache's file helpers, shared with the reflection catalogue (nvn_shaders_refl.cpp): nvn_shaders_internal.h.
namespace shader_files {

bool read_file(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream s;
    s << f.rdbuf();
    out = std::move(s).str();
    return true;
}

// <dir>.preload.pack<suffix>; a trailing separator of the cache directory is dropped, so the file stays beside the directory.
std::string pack_path(std::string dir, const char* suffix) {
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    return dir + ".preload.pack" + suffix;
}

uint64_t fnv1a64(std::string_view s) {
    uint64_t h = kFnvBasis;
    for (unsigned char c : s) h = fnv_step(h, c);
    return h;
}

std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

uint64_t now_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

}  // namespace shader_files

namespace {

// Tab-separated column `col` (0-based) of one line; empty if the line has fewer columns.
std::string column_text(std::string_view line, int col) {
    size_t start = 0;
    for (int i = 0; i < col; i++) {
        size_t tab = line.find('\t', start);
        if (tab == std::string_view::npos) return {};
        start = tab + 1;
    }
    size_t tab = line.find('\t', start);
    return std::string(line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start));
}

// Bytes of the file that grew past `known` bytes (read from offset `known`), cut after its last newline: a row the writer has not
// finished is left for the next read. Empty if the file did not grow or cannot be read.
std::string read_new_rows(const std::string& path, size_t known) {
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec || size <= known) return {};
    std::ifstream f(path, std::ios::binary);
    if (!f || !f.seekg(static_cast<std::streamoff>(known))) return {};
    std::string tail(static_cast<size_t>(size - known), '\0');
    f.read(tail.data(), static_cast<std::streamsize>(tail.size()));
    tail.resize(static_cast<size_t>(f.gcount()));
    return tail.substr(0, tail.rfind('\n') + 1);   // npos + 1 == 0: no complete row yet
}
}  // namespace

std::vector<RowRef> index_rows(std::string_view text, size_t base) {
    std::vector<RowRef> rows;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        size_t next = nl == std::string_view::npos ? text.size() : nl + 1;
        size_t end = nl == std::string_view::npos ? text.size() : nl;
        if (end > pos && text[end - 1] == '\r') end--;
        std::string_view line = text.substr(pos, end - pos);
        std::string hash(line.substr(0, line.find('\t')));
        if (!hash.empty()) rows.push_back({std::move(hash), base + pos, end - pos});
        pos = next;
    }
    return rows;
}

namespace {

// ---- the preload pack ---------------------------------------------------------------------------------------------
// <dir>.preload.pack (shader_cache/spirv.preload.pack: beside the cache directory, not in it; under Wine a file name that is not there
// costs a case-insensitive scan of its whole directory, 3 s for the 99k-file cache on a microSD card) holds the .spv files of the order
// file in one file, in that order, each one zstd frame. Read as thousands of
// separate files from a microSD card (the Steam Deck), the boot preload ran at ~15 MB/s and the game sat on a black screen for a minute
// or more; the pack is ~4x smaller and is read front to back (pack_prefetch).
// Layout, little endian: PackHeader, the frames, then `count` PackDiskEntry. line_hash is FNV-1a 64 of the shader's results.tsv line when
// the entry was written: an entry whose line has changed since (the shader was translated again) is not used, its .spv file is.
// The runtime writes the pack itself: when a run's boot preload is done and the order file lists shaders the pack lacks, a background
// thread (lowest priority) writes <dir>.preload.pack.new from the pack's own frames and the missing .spv files; the next start renames it to
// preload.pack before opening it (the open pack is never replaced under a running game). [nvn] shader_pack = 0: no pack, read or written.
constexpr char kPackMagic[8] = {'N', 'X', 'S', 'P', 'A', 'C', 'K', '1'};
constexpr uint32_t kPackVersion = 1;
constexpr int kPackLevel = 6;            // zstd level: ~3.8x on SPIR-V at ~200 MB/s (level 19 is ~5x at ~5 MB/s)
struct PackHeader {
    char magic[8];
    uint32_t version;
    uint32_t count;
    uint64_t index_offset;
    uint64_t reserved;
};
struct PackDiskEntry {
    char hash[16];
    uint64_t line_hash;
    uint64_t offset;
    uint32_t csize;
    uint32_t usize;
};
static_assert(sizeof(PackHeader) == 32 && sizeof(PackDiskEntry) == 40, "preload.pack layout");

bool pack_enabled() {
    static const bool on = nxrt::config_get_bool("nvn", "shader_pack", true);
    return on;
}

// A positional read: threads share the handle (under Wine a pread; Windows serialises reads on a synchronous handle, still correct).
bool read_at(void* file, uint64_t off, void* dst, uint32_t n) {
    OVERLAPPED ov = {};
    ov.Offset = static_cast<DWORD>(off);
    ov.OffsetHigh = static_cast<DWORD>(off >> 32);
    DWORD got = 0;
    return ReadFile(static_cast<HANDLE>(file), dst, n, &got, &ov) && got == n;
}

}  // namespace

// open(), lock_ held: lines_ is in place, `rows` is the text it points into.
void ShaderCache::pack_open(std::string_view rows) {
    if (!pack_enabled()) return;
    const std::wstring path = widen(pack_path(dir_, "")), fresh = widen(pack_path(dir_, ".new"));
    if (GetFileAttributesW(fresh.c_str()) != INVALID_FILE_ATTRIBUTES && !MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        NXLOG_W("nvn", "shader pack: preload.pack.new could not replace preload.pack (error %lu)", static_cast<unsigned long>(GetLastError()));
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    PackHeader h = {};
    LARGE_INTEGER size = {};
    const bool head_ok = GetFileSizeEx(f, &size) && read_at(f, 0, &h, sizeof h) && !std::memcmp(h.magic, kPackMagic, sizeof h.magic) &&
                         h.version == kPackVersion && h.count <= 1000000 && h.index_offset >= sizeof h &&
                         h.index_offset + uint64_t{h.count} * sizeof(PackDiskEntry) == static_cast<uint64_t>(size.QuadPart);
    std::vector<PackDiskEntry> idx(head_ok ? h.count : 0);
    if (!head_ok || (h.count && !read_at(f, h.index_offset, idx.data(), static_cast<uint32_t>(idx.size() * sizeof(PackDiskEntry))))) {
        NXLOG_W("nvn", "shader pack: preload.pack is not a pack this runtime reads: the .spv files are read (and a new pack written)");
        CloseHandle(f);
        return;
    }
    size_t stale = 0;
    uint64_t bytes = 0;
    pack_digest_ = fnv1a64(std::string_view(reinterpret_cast<const char*>(idx.data()), idx.size() * sizeof(PackDiskEntry)));
    pack_size_ = static_cast<uint64_t>(size.QuadPart);
    pack_count_ = h.count;
    uint32_t slot = 0;
    for (const PackDiskEntry& e : idx) {
        const uint32_t this_slot = slot++;
        std::string hash(e.hash, sizeof e.hash);
        auto ln = lines_.find(hash);
        if (ln == lines_.end() || fnv1a64(rows.substr(ln->second.offset, ln->second.length)) != e.line_hash ||
            e.offset < sizeof h || e.csize == 0 || e.offset + e.csize > h.index_offset || e.usize == 0 || e.usize % 4 || e.usize > (64u << 20)) {
            stale++;
            continue;
        }
        bytes += e.usize;
        pack_.emplace(std::move(hash), PackEntry{e.offset, e.csize, e.usize, this_slot});
    }
    pack_file_ = f;
    pack_data_end_ = h.index_offset;
    cat_open();
    NXLOG_I("nvn", "shader pack: preload.pack has %zu shaders (%llu MiB of SPIR-V in %llu MiB)%s", pack_.size(),
            static_cast<unsigned long long>(bytes >> 20), static_cast<unsigned long long>(h.index_offset >> 20),
            stale ? (", " + std::to_string(stale) + " translated again since and read from their .spv files").c_str() : "");
}

bool ShaderCache::pack_stale(const std::string& hash) {
    std::lock_guard lk(loose_mu_);
    return pack_stale_.count(hash) != 0;
}

bool ShaderCache::pack_read(const std::string& hash, std::string& out) {
    if (!pack_file_) return false;
    auto it = pack_.find(hash);
    if (it == pack_.end()) return false;
    const PackEntry& e = it->second;
    thread_local std::string comp;
    comp.resize(e.csize);
    if (!read_at(pack_file_, e.offset, comp.data(), e.csize)) return false;
    out.resize(e.usize);
    const size_t n = ZSTD_decompress(out.data(), out.size(), comp.data(), comp.size());
    if (ZSTD_isError(n) || n != e.usize) {
        out.clear();
        return false;
    }
    return true;
}

bool ShaderCache::read_spv(const std::string& hash, std::string& out, SpirvFrom* from) {
    if (!pack_stale(hash) && pack_read(hash, out)) {
        pre_from_pack_.fetch_add(1, std::memory_order_relaxed);
        if (from) *from = SpirvFrom::Pack;
        return true;
    }
    if (archive_has(hash) && archive_read(hash, out)) {
        from_archive_.fetch_add(1, std::memory_order_relaxed);
        if (from) *from = SpirvFrom::Archive;
        return true;
    }
    pre_from_files_.fetch_add(1, std::memory_order_relaxed);
    if (from) *from = SpirvFrom::Memory;
    return read_file(dir_ + "/" + hash + ".spv", out);
}

// ---- words on demand (SpirvFrom) ------------------------------------------------------------------------------------

void ShaderCache::keep_recent(const TranslatedShader* s, SpirvWords w) {
    const size_t bytes = w->size() * 4;
    std::lock_guard lk(recent_mu_);
    recent_at_ = now_ms();
    for (const auto& [k, v] : recent_)
        if (k == s) return;
    recent_.emplace_back(s, std::move(w));
    recent_bytes_ += bytes;
    size_t drop = 0;
    while (drop + 1 < recent_.size() && recent_bytes_ > kRecentBytes) recent_bytes_ -= recent_[drop++].second->size() * 4;
    recent_.erase(recent_.begin(), recent_.begin() + static_cast<std::ptrdiff_t>(drop));
}

void ShaderCache::drop_idle_words() {
    std::vector<std::pair<const TranslatedShader*, SpirvWords>> gone;   // freed after the lock
    std::lock_guard lk(recent_mu_);
    if (recent_.empty() || now_ms() - recent_at_ < kRecentIdleMs) return;
    gone.swap(recent_);
    recent_bytes_ = 0;
}

void ShaderCache::drop_words(TranslatedShader& info) {
    if (info.spirv_from == SpirvFrom::Memory || info.spirv.empty()) return;
    auto w = std::make_shared<const std::vector<uint32_t>>(std::move(info.spirv));
    info.spirv = std::vector<uint32_t>();
    keep_recent(&info, std::move(w));
}

SpirvWords ShaderCache::words(const TranslatedShader* s) {
    {
        std::lock_guard lk(recent_mu_);
        for (size_t i = recent_.size(); i-- > 0;)
            if (recent_[i].first == s) {
                recent_at_ = now_ms();
                SpirvWords w = recent_[i].second;
                if (i + 1 != recent_.size()) {   // used again: to the back, so it is dropped last
                    auto e = std::move(recent_[i]);
                    recent_.erase(recent_.begin() + static_cast<std::ptrdiff_t>(i));
                    recent_.push_back(std::move(e));
                }
                return w;
            }
    }
    NXFT("shader.words");
    std::string bytes;
    const bool ok = s->spirv_from == SpirvFrom::Pack ? pack_read(s->hash, bytes) : archive_read(s->hash, bytes);
    if (!ok || bytes.size() != size_t(s->spirv_words) * 4) {
        std::lock_guard lk(recent_mu_);
        if (unreadable_.insert(s->hash).second)
            NXLOG_E("nvn", "shader %s: its SPIR-V could not be read again from the %s (%zu bytes, %u words expected): no module is made from it",
                    s->hash.c_str(), s->spirv_from == SpirvFrom::Pack ? "preload pack" : "shader archive", bytes.size(), s->spirv_words);
        return nullptr;
    }
    auto w = std::make_shared<std::vector<uint32_t>>(bytes.size() / 4);
    std::memcpy(w->data(), bytes.data(), bytes.size());
    SpirvWords out = std::move(w);
    keep_recent(s, out);
    return out;
}

SpirvWords shader_words(const TranslatedShader* s) {
    if (!s) return nullptr;
    if (s->spirv_from == SpirvFrom::Memory) return SpirvWords(SpirvWords{}, &s->spirv);   // aliasing, owns nothing: a TranslatedShader lives on
    return shader_cache().words(s);
}

// ---- the shader archive -------------------------------------------------------------------------------------------
// <dir>.archive/ (shader_cache/spirv.archive: beside the cache directory, like the preload pack) holds segment files NNNNNN.pack, each in
// the preload pack's layout (PackHeader, one zstd frame per shader, PackDiskEntry index; line_hash unused, 0). The launcher writes them:
// a new setup translates straight into segments, and "Make shader files smaller" moves an existing cache of loose <hash>.spv files into
// them (about 26 GB of SPIR-V compresses to a fraction of that; nothing is translated again). A higher segment number wins when a hash is in
// two segments, and a loose <hash>.spv in the cache directory wins over the archive: a shader translated again (a translator fix, or one
// translated while the game runs) is written there and used at once, until the launcher folds it into a new segment. The runtime only reads
// segments, opened once at start ([nvn] shader_archive = 0: ignored).
namespace {

std::string archive_dir_of(std::string dir) {
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    return dir + ".archive";
}

bool archive_enabled() {
    static const bool on = nxrt::config_get_bool("nvn", "shader_archive", true);
    return on;
}

// The names in `dir` that match `pattern` (FindFirstFileEx: one listing, not a probe per name).
std::vector<std::string> list_names(const std::string& dir, const wchar_t* pattern) {
    std::vector<std::string> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((widen(dir) + L"\\" + pattern).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const int n = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nullptr, 0, nullptr, nullptr);
        if (n <= 1) continue;
        std::string s(static_cast<size_t>(n - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, s.data(), n, nullptr, nullptr);
        out.push_back(std::move(s));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

}  // namespace

// open(), lock_ held: lines_ is in place.
void ShaderCache::archive_open() {
    if (!archive_enabled()) return;
    const std::string adir = archive_dir_of(dir_);
    std::vector<std::string> names = list_names(adir, L"*.pack");
    // NNNNNN.pack only (a .pack.tmp the launcher is still writing does not match *.pack's name test below), in segment order
    names.erase(std::remove_if(names.begin(), names.end(), [](const std::string& n) {
                    return n.size() != 11 || n.compare(6, 5, ".pack") || !std::all_of(n.begin(), n.begin() + 6, [](char c) { return c >= '0' && c <= '9'; });
                }), names.end());
    std::sort(names.begin(), names.end());
    if (names.empty()) return;
    uint64_t raw = 0, comp = 0;
    size_t bad = 0;
    for (const std::string& name : names) {
        HANDLE f = CreateFileW(widen(adir + "/" + name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            bad++;
            continue;
        }
        PackHeader h = {};
        LARGE_INTEGER size = {};
        const bool head_ok = GetFileSizeEx(f, &size) && read_at(f, 0, &h, sizeof h) && !std::memcmp(h.magic, kPackMagic, sizeof h.magic) &&
                             h.version == kPackVersion && h.count <= 1000000 && h.index_offset >= sizeof h &&
                             h.index_offset + uint64_t{h.count} * sizeof(PackDiskEntry) == static_cast<uint64_t>(size.QuadPart);
        std::vector<PackDiskEntry> idx(head_ok ? h.count : 0);
        if (!head_ok || (h.count && !read_at(f, h.index_offset, idx.data(), static_cast<uint32_t>(idx.size() * sizeof(PackDiskEntry))))) {
            NXLOG_W("nvn", "shader archive: %s is not a segment this runtime reads: skipped", name.c_str());
            CloseHandle(f);
            bad++;
            continue;
        }
        const uint32_t seg = static_cast<uint32_t>(archive_files_.size());
        archive_files_.push_back(f);
        for (const PackDiskEntry& e : idx) {
            if (e.offset < sizeof h || e.csize == 0 || e.offset + e.csize > h.index_offset || e.usize == 0 || e.usize % 4 || e.usize > (64u << 20))
                continue;
            archive_.insert_or_assign(std::string(e.hash, sizeof e.hash), ArchiveEntry{seg, e.csize, e.usize, e.offset});   // later segment wins
        }
        comp += h.index_offset;
    }
    for (const auto& [hash, e] : archive_) raw += e.usize;
    // The loose files that override an archived shader. One listing of the directory; after a full move it holds only the shaders
    // translated since.
    size_t loose_total = 0;
    if (!archive_.empty()) {
        for (std::string& n : list_names(dir_, L"*.spv")) {
            if (n.size() != 20) continue;
            loose_total++;
            n.resize(16);
            if (archive_.count(n)) loose_.insert(std::move(n));
        }
    }
    NXLOG_I("nvn", "shader archive: %zu shaders in %zu segment(s) (%llu MiB of SPIR-V in %llu MiB)%s; %zu loose .spv file(s), %zu of them "
                   "newer than their archived copy", archive_.size(), archive_files_.size(), static_cast<unsigned long long>(raw >> 20),
            static_cast<unsigned long long>(comp >> 20), bad ? (", " + std::to_string(bad) + " unreadable segment(s) skipped").c_str() : "",
            loose_total, loose_.size());
}

bool ShaderCache::archive_has(const std::string& hash) {
    if (archive_.empty() || !archive_.count(hash)) return false;
    std::lock_guard lk(loose_mu_);
    return !loose_.count(hash);
}

bool ShaderCache::archive_frame(const std::string& hash, std::string& comp, uint32_t& usize) {
    auto it = archive_.find(hash);
    if (it == archive_.end()) return false;
    const ArchiveEntry& e = it->second;
    comp.resize(e.csize);
    if (!read_at(archive_files_[e.seg], e.offset, comp.data(), e.csize)) return false;
    usize = e.usize;
    return true;
}

bool ShaderCache::archive_read(const std::string& hash, std::string& out) {
    thread_local std::string comp;
    uint32_t usize = 0;
    if (!archive_frame(hash, comp, usize)) return false;
    out.resize(usize);
    const size_t n = ZSTD_decompress(out.data(), out.size(), comp.data(), comp.size());
    if (ZSTD_isError(n) || n != usize) {
        NXLOG_W("nvn", "shader archive: %s does not decompress: its loose .spv is tried", hash.c_str());
        out.clear();
        return false;
    }
    return true;
}

void ShaderCache::archive_note_rows(const std::vector<RowRef>& rows) {
    if (archive_.empty()) return;
    for (const RowRef& r : rows) {
        if (!archive_.count(r.hash)) continue;
        if (GetFileAttributesW(widen(dir_ + "/" + r.hash + ".spv").c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        std::lock_guard lk(loose_mu_);
        loose_.insert(r.hash);
    }
}

// Reads the frames front to back on its own handle, ahead of the workers: one sequential read of the card, whose data the workers' reads
// then find in the operating system's cache.
void ShaderCache::pack_prefetch() {
    log_set_thread_name("nvn-pack-read");
    const uint64_t t0 = now_ms();
    HANDLE f = CreateFileW(widen(pack_path(dir_, "")).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::vector<char> buf(8u << 20);
    uint64_t off = 0;
    while (off < pack_data_end_ && !pack_stop_.load(std::memory_order_relaxed)) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<uint64_t>(buf.size(), pack_data_end_ - off));
        if (!ReadFile(f, buf.data(), want, &got, nullptr) || got == 0) break;
        off += got;
    }
    CloseHandle(f);
    const uint64_t ms = std::max<uint64_t>(1, now_ms() - t0);
    NXLOG_I("nvn", "shader pack: read %llu MiB in %.1f s (%.0f MB/s)", static_cast<unsigned long long>(off >> 20), ms / 1000.0,
            static_cast<double>(off) / 1000.0 / static_cast<double>(ms));
}

// The last preload worker, as it ends.
void ShaderCache::preload_done() {
    NXLOG_I("nvn", "shader preload: done after %.1f s (%llu .spv reads from preload.pack, %llu from the shader archive, %llu from separate files so far)",
            (now_ms() - pre_start_ms_) / 1000.0, static_cast<unsigned long long>(pre_from_pack_.load()),
            static_cast<unsigned long long>(from_archive_.load()), static_cast<unsigned long long>(pre_from_files_.load()));
    if (cat_on_) NXLOG_I("nvn", "reflection catalogue: %llu shaders prepared from it", static_cast<unsigned long long>(cat_hits_.load()));
    cat_write();
}

// Started with the preload when the pack lacks shaders of the order file; writes once the preload is done (or after 90 s: workers wait
// while the prepared shaders the game has not taken fill [nvn] shader_preload_mb, and may then never end), so the boot reads come first.
void ShaderCache::pack_build(size_t missing) {
    log_set_thread_name("nvn-pack-write");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    while (pre_live_.load() > 0 && now_ms() - pre_start_ms_ < 90000) {
        if (pack_stop_.load()) return;
        Sleep(250);
    }
    const uint64_t t0 = now_ms();
    const std::string tmp_path = pack_path(dir_, ".tmp");
    const std::wstring tmp = widen(tmp_path), out = widen(pack_path(dir_, ".new"));
    NXLOG_I("nvn", "shader pack: writing preload.pack.new (%zu shaders of the order file, %zu not in preload.pack yet)", pre_list_.size(), missing);
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        NXLOG_W("nvn", "shader pack: cannot create %s (error %lu)", tmp_path.c_str(), static_cast<unsigned long>(GetLastError()));
        return;
    }
    auto put = [f](const void* p, size_t n) {
        DWORD w = 0;
        return WriteFile(f, p, static_cast<DWORD>(n), &w, nullptr) && w == n;
    };
    PackHeader h = {};
    std::memcpy(h.magic, kPackMagic, sizeof h.magic);
    h.version = kPackVersion;
    bool ok = put(&h, sizeof h);     // count and index_offset are filled in at the end
    uint64_t off = sizeof h, raw_total = 0;
    std::vector<PackDiskEntry> idx;
    idx.reserve(pre_list_.size());
    std::unordered_set<std::string> seen;
    std::string raw, comp, row;
    size_t reused = 0, compressed = 0, skipped = 0;
    ZSTD_CCtx* cc = ZSTD_createCCtx();
    for (const std::string& hash : pre_list_) {
        if (!ok || !cc) break;
        if (pack_stop_.load(std::memory_order_relaxed)) {
            ok = false;
            break;
        }
        if (hash.size() != sizeof(PackDiskEntry::hash) || !seen.insert(hash).second) continue;
        PackDiskEntry e = {};
        std::memcpy(e.hash, hash.data(), sizeof e.hash);
        RowPlace at;
        {
            std::lock_guard lk(lock_);
            if (auto ln = lines_.find(hash); ln != lines_.end()) at = ln->second;
        }
        if (!read_row(hash, at, row)) {
            skipped++;
            continue;
        }
        e.line_hash = fnv1a64(row);
        if (auto it = pack_.find(hash); it != pack_.end() && !pack_stale(hash)) {   // still current in the old pack: its frame as it is
            comp.resize(it->second.csize);
            if (!read_at(pack_file_, it->second.offset, comp.data(), it->second.csize)) {
                skipped++;
                continue;
            }
            e.usize = it->second.usize;
            reused++;
        } else if (uint32_t usize = 0; archive_has(hash) && archive_frame(hash, comp, usize)) {   // the archive's frame as it is
            e.usize = usize;
            reused++;
        } else {
            if (!read_file(dir_ + "/" + hash + ".spv", raw) || raw.empty() || raw.size() % 4 || raw.size() > (64u << 20)) {
                skipped++;
                continue;
            }
            comp.resize(ZSTD_compressBound(raw.size()));
            const size_t n = ZSTD_compressCCtx(cc, comp.data(), comp.size(), raw.data(), raw.size(), kPackLevel);
            if (ZSTD_isError(n)) {
                skipped++;
                continue;
            }
            comp.resize(n);
            e.usize = static_cast<uint32_t>(raw.size());
            compressed++;
        }
        e.offset = off;
        e.csize = static_cast<uint32_t>(comp.size());
        ok = put(comp.data(), comp.size());
        off += comp.size();
        raw_total += e.usize;
        idx.push_back(e);
    }
    if (cc) ZSTD_freeCCtx(cc);
    ok = ok && cc && !idx.empty();
    if (ok) {
        h.count = static_cast<uint32_t>(idx.size());
        h.index_offset = off;
        LARGE_INTEGER zero = {};
        ok = put(idx.data(), idx.size() * sizeof(PackDiskEntry)) && SetFilePointerEx(f, zero, nullptr, FILE_BEGIN) && put(&h, sizeof h);
    }
    ok = ok && FlushFileBuffers(f);   // on the card before the rename: a card pulled early leaves the old pack, never half a new one
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), out.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        if (!pack_stop_.load()) NXLOG_W("nvn", "shader pack: writing preload.pack.new failed (error %lu)", static_cast<unsigned long>(GetLastError()));
        return;
    }
    NXLOG_I("nvn", "shader pack: wrote preload.pack.new in %.1f s: %zu shaders (%zu from preload.pack, %zu compressed, %zu skipped), "
                   "%llu MiB of SPIR-V in %llu MiB; it is used from the next start", (now_ms() - t0) / 1000.0, idx.size(), reused, compressed, skipped,
            static_cast<unsigned long long>(raw_total >> 20), static_cast<unsigned long long>(off >> 20));
}

bool ShaderCache::open(const std::string& dir) {
    std::lock_guard lk(lock_);
    if (open_) return false;  // one directory per cache: loaded ShaderInfos keep their addresses
    std::string text;
    rows_file_ = CreateFileW(widen(dir + "/results.tsv").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (rows_file_ == INVALID_HANDLE_VALUE) rows_file_ = nullptr;
    if (!rows_file_ || !read_file(dir + "/results.tsv", text)) {
        NXLOG_W("nvn", "shader cache %s: no readable results.tsv", dir.c_str());
        close_rows();
        return false;
    }
    int resources_col = -1;
    bool header = true;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        size_t next = nl == std::string::npos ? text.size() : nl + 1;
        size_t end = nl == std::string::npos ? text.size() : nl;
        if (end > pos && text[end - 1] == '\r') end--;
        std::string_view line(text.data() + pos, end - pos);
        if (header) {
            header = false;
            int col = 0;
            for (size_t start = 0;; col++) {
                size_t tab = line.find('\t', start);
                const std::string_view name = line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start);
                if (name == "resources") resources_col = col;
                if (name == "stage") stage_col_ = col;
                if (tab == std::string_view::npos) break;
                start = tab + 1;
            }
            if (resources_col < 0) {
                NXLOG_W("nvn", "shader cache %s: results.tsv has no resources column", dir.c_str());
                close_rows();
                return false;
            }
        } else if (!line.empty()) {
            std::string hash(line.substr(0, line.find('\t')));
            // a shader translated again gets a second row (the launcher appends it): the last row is its current translation
            if (!hash.empty()) lines_.insert_or_assign(std::move(hash), RowPlace{pos, end - pos});
        }
        pos = next;
    }
    rows_end_ = text.size();
    resources_col_ = resources_col;
    dir_ = dir;
    open_ = true;
    NXLOG_I("nvn", "shader cache %s: %zu records", dir.c_str(), lines_.size());
    pack_open(text);
    archive_open();
    start_preload();
    if (const int ms = static_cast<int>(nxrt::config_get_int("nvn", "shader_rescan_ms", 1000)); ms > 0)
        rescan_thread_.start("nvn-shader-rescan", 16, [this, ms] { rescan_worker(ms); });
    return true;
}

// The file only grows while the game runs (its writers append), and a file put in its place leaves the open one as it was: a place stays true.
bool ShaderCache::read_row(const std::string& hash, RowPlace at, std::string& row) {
    if (!at.length) return false;
    row.resize(at.length);
    if (read_at(rows_file_, at.offset, row.data(), static_cast<uint32_t>(at.length)) && row.starts_with(hash) &&
        (row.size() == hash.size() || row[hash.size()] == '\t'))
        return true;
    static std::atomic<bool> told{false};
    if (!told.exchange(true)) NXLOG_E("nvn", "shader %s: its row of results.tsv could not be read again: used without its record (logged once)", hash.c_str());
    return false;
}

bool ShaderCache::read_record(const std::string& hash, RowPlace at, std::string& record) {
    std::string row;
    if (!read_row(hash, at, row)) return false;
    record = column_text(row, resources_col_);
    return true;
}

void ShaderCache::close_rows() {
    if (rows_file_) CloseHandle(static_cast<HANDLE>(rows_file_));
    rows_file_ = nullptr;
}

size_t ShaderCache::rescan() {
    size_t known;
    {
        std::lock_guard lk(lock_);
        if (!open_) return 0;
        known = rows_end_;
    }
    std::string tail = read_new_rows(dir_ + "/results.tsv", known);
    if (tail.empty()) return 0;
    std::vector<RowRef> rows = index_rows(tail, known);
    archive_note_rows(rows);   // before the hashes move into lines_
    size_t forgotten = 0;
    {
        std::lock_guard lk(lock_);
        if (rows_end_ != known) return 0;   // another rescan appended meanwhile: the next one reads from its end
        rows_end_ += tail.size();
        for (RowRef& r : rows) {
            if (pack_.count(r.hash)) {   // translated again while the game runs: the pack's frame is the old translation
                std::lock_guard lk2(loose_mu_);
                pack_stale_.insert(r.hash);
            }
            lines_.insert_or_assign(std::move(r.hash), RowPlace{r.offset, r.length});
        }
        // Every miss that has a row now, not only the new rows' hashes: a find() that was loading when the row arrived may have
        // recorded its miss after the row was indexed.
        for (auto it = by_hash_.begin(); it != by_hash_.end();) {
            if (!it->second && lines_.count(it->first)) {
                it = by_hash_.erase(it);
                missing_--;
                forgotten++;
            } else {
                ++it;
            }
        }
        for (auto it = stubs_.begin(); it != stubs_.end();)
            it = (!it->second && lines_.count(it->first)) ? stubs_.erase(it) : std::next(it);
    }
    if (forgotten) {
        generation_.fetch_add(1, std::memory_order_acq_rel);
        NXLOG_I("nvn", "shader cache: %zu new record(s), %zu missing shader(s) now translated", rows.size(), forgotten);
    }
    return forgotten;
}

void ShaderCache::rescan_worker(int interval_ms) {
    log_set_thread_name("nvn-shader-rescan");
    std::unique_lock lk(rescan_mu_);
    while (!rescan_cv_.wait_for(lk, std::chrono::milliseconds(interval_ms), [this] { return rescan_stop_; })) {
        lk.unlock();
        rescan();
        drop_idle_words();
        lk.lock();
    }
}

// Called from open() with lock_ held: reads the order file and starts the workers (they take lock_ only to look into the maps).
void ShaderCache::start_preload() {
    order_path_ = nxrt::config_get_str("nvn", "shader_order", "shader_order.txt");
    if (order_path_.empty()) return;
    std::string text;
    if (read_file(order_path_, text)) {
        size_t pos = 0;
        while (pos < text.size()) {
            size_t nl = text.find('\n', pos);
            if (nl == std::string::npos) nl = text.size();
            std::string h = text.substr(pos, nl - pos);
            if (!h.empty() && h.back() == '\r') h.pop_back();
            if (!h.empty() && order_known_.insert(h).second) pre_list_.push_back(std::move(h));
            pos = nl + 1;
        }
    }
    const int64_t threads = std::clamp<int64_t>(nxrt::config_get_int("nvn", "shader_preload_threads", 6), 0, 16);
    pre_budget_ = static_cast<size_t>(std::max<int64_t>(64, nxrt::config_get_int("nvn", "shader_preload_mb", 1024))) << 20;
    if (pre_list_.empty() || threads == 0) return;
    NXLOG_I("nvn", "shader preload: %zu shaders from %s on %lld threads", pre_list_.size(), order_path_.c_str(),
            static_cast<long long>(threads));
    pre_start_ms_ = now_ms();
    pre_live_.store(static_cast<int>(threads));
    if (pack_file_ && !pack_.empty()) pack_prefetch_thread_.start("nvn-shader-pack-read", 16, [this] { pack_prefetch(); });
    if (pack_enabled()) {
        size_t missing = 0;
        for (const std::string& h : pre_list_)
            if (!pack_.count(h)) missing++;
        // A handful of new shaders is not worth rewriting a few hundred MB on the card: they are read from their files until more come.
        if (missing >= 32 || (missing && missing * 50 >= pre_list_.size())) pack_build_thread_.start("nvn-shader-pack-write", 16, [this, missing] { pack_build(missing); });
    }
    for (int64_t i = 0; i < threads; ++i) {
        pre_threads_.emplace_back();
        pre_threads_.back().start("nvn-shader-preload", 16, [this] { preload_worker(); });   // SPIR-V reflection recurses
    }
}

void ShaderCache::preload_worker() {
    struct LastOut {
        ShaderCache* c;
        ~LastOut() {
            if (c->pre_live_.fetch_sub(1) == 1) c->preload_done();
        }
    } last_out{this};
    for (;;) {
        std::string hash;
        {
            std::unique_lock lk(pre_mu_);
            // Stay inside the memory budget: the entries the game has not taken yet are all in memory.
            pre_cv_.wait(lk, [this] { return pre_stop_ || pre_bytes_ < pre_budget_ || pre_next_ >= pre_list_.size(); });
            if (pre_stop_ || pre_next_ >= pre_list_.size()) return;
            hash = pre_list_[pre_next_++];
            pre_inflight_.insert(hash);
        }
        std::unique_ptr<Preloaded> p = preload_one(hash);
        {
            std::lock_guard lk(pre_mu_);
            pre_inflight_.erase(hash);
            if (p) {
                pre_bytes_ += p->words.size() * 4;
                pre_.emplace(hash, std::move(p));
            }
        }
        pre_cv_.notify_all();   // find() may be waiting for this very hash
    }
}

// One shader: the file read and the reflection, no lock held for them. Null if the game already has it or needs its own load.
std::unique_ptr<ShaderCache::Preloaded> ShaderCache::preload_one(const std::string& hash) {
    NXFT("shader.preload");
    std::string record;
    RowPlace at;
    bool taken;
    {
        std::lock_guard lk(lock_);
        taken = by_hash_.count(hash) != 0;   // the game got there first
        if (auto it = lines_.find(hash); !taken && it != lines_.end()) at = it->second;
    }
    const bool have_record = read_record(hash, at, record);
    // The game's own load reflected it without noting it: still reflected once here while the catalogue lacks it, for the next run.
    if (taken && (!cat_on_ || !pack_.count(hash) || cat_has(hash))) return nullptr;
    if (!taken)
        if (auto p = cat_preload(hash, have_record ? &record : nullptr)) return p;
    std::string bytes;
    SpirvFrom from = SpirvFrom::Memory;
    if (!read_spv(hash, bytes, &from) || bytes.empty() || bytes.size() % 4) return nullptr;
    auto p = std::make_unique<Preloaded>();
    p->from = from;
    p->words.resize(bytes.size() / 4);
    std::memcpy(p->words.data(), bytes.data(), bytes.size());
    bytes = std::string();
    if (!reflect_module(p->words.data(), p->words.size(), p->refl, nullptr)) return nullptr;
    if (from == SpirvFrom::Pack) cat_note(hash, p->refl);
    if (taken) return nullptr;
    p->word_count = static_cast<uint32_t>(p->words.size());
    if (p->from != SpirvFrom::Memory) p->words = std::vector<uint32_t>();   // read again when a module is made (SpirvFrom)
    {
        std::lock_guard lk(lock_);
        if (by_hash_.count(hash)) return nullptr;
    }
    if (have_record) {
        std::vector<RecordEntry> list;
        if (!parse_record(record, list) || !apply_record(p->refl, list)) return nullptr;   // the game's own load reports it
    }
    return p;
}

// Waits while a worker is reading `hash` (one read, not two), then hands over the prepared entry if there is one.
std::unique_ptr<ShaderCache::Preloaded> ShaderCache::take_preloaded(const std::string& hash) {
    std::unique_lock lk(pre_mu_);
    pre_cv_.wait(lk, [&] { return pre_stop_ || !pre_inflight_.count(hash); });
    auto it = pre_.find(hash);
    if (it == pre_.end()) return nullptr;
    auto p = std::move(it->second);
    pre_.erase(it);
    pre_bytes_ -= std::min(pre_bytes_, p->words.size() * 4);
    lk.unlock();
    pre_cv_.notify_all();   // a paused worker may continue
    return p;
}

// lock_ held. New hashes are collected for the order file in batches (a few thousand in a whole session); a full batch is moved to
// `flush` and the caller appends it after releasing lock_ (no file I/O under the lock).
void ShaderCache::note_order_locked(const std::string& hash, std::string& flush) {
    if (order_path_.empty() || !order_known_.insert(hash).second) return;
    order_pending_ += hash;
    order_pending_ += '\n';
    if (order_pending_.size() < 32 * 41) return;
    flush.swap(order_pending_);
    order_pending_.clear();
}

void ShaderCache::flush_order(const std::string& lines) {
    if (lines.empty()) return;
    std::lock_guard lk(order_io_mu_);
    std::ofstream f(order_path_, std::ios::binary | std::ios::app);
    if (f) f << lines;
}

ShaderCache::~ShaderCache() {
    {
        std::lock_guard lk(pre_mu_);
        pre_stop_ = true;
    }
    pre_cv_.notify_all();
    {
        std::lock_guard lk(rescan_mu_);
        rescan_stop_ = true;
    }
    rescan_cv_.notify_all();
    if (rescan_thread_.joinable()) rescan_thread_.join();
    pack_stop_.store(true);
    for (BigThread& t : pre_threads_)
        if (t.joinable()) t.join();
    if (pack_prefetch_thread_.joinable()) pack_prefetch_thread_.join();
    if (pack_build_thread_.joinable()) pack_build_thread_.join();
    close_rows();
    if (pack_file_) CloseHandle(static_cast<HANDLE>(pack_file_));
    for (void* f : archive_files_) CloseHandle(static_cast<HANDLE>(f));
    if (!order_pending_.empty() && !order_path_.empty()) {
        std::ofstream f(order_path_, std::ios::binary | std::ios::app);
        if (f) f << order_pending_;
    }
}

namespace {
void dump_missing_block(const std::string& hash, const uint8_t* code, const uint8_t* control, uint32_t code_size);
}

const TranslatedShader* ShaderCache::find(const uint8_t* code, const uint8_t* control) {
    if (!code || !control) return nullptr;
    ControlSection c = read_control_section(control);
    if (!c.valid || c.block_size == 0 || c.block_size > 16u << 20) {
        std::lock_guard lk(lock_);
        if (bad_controls_.insert(reinterpret_cast<uintptr_t>(control)).second)
            NXLOG_W("nvn", "shader control %p: bad section (code size %#x)", (const void*)control, c.block_size);
        return nullptr;
    }
    std::string hash = block_key(code, c.block_size);  // a pass over the block: outside the lock
    RowPlace at;
    bool is_open;
    {
        std::lock_guard lk(lock_);
        is_open = open_;
        if (is_open) {
            if (auto it = by_hash_.find(hash); it != by_hash_.end()) return it->second.get();
            if (auto ln = lines_.find(hash); ln != lines_.end()) at = ln->second;
        }
    }
    if (!is_open) {   // no cache at all: every block is missing, and still goes to [nvn] dump_missing
        dump_missing_block(hash, code, control, c.block_size);
        return nullptr;
    }
    std::string record;
    const bool have_record = read_record(hash, at, record);
    return load(hash, code, control, c.block_size, have_record ? &record : nullptr);
}

namespace {
// [nvn] dump_missing (NXRT_NVN_DUMP_MISSING): a folder that receives every block the cache has no translation for, in the layout of
// the shader corpus (code_<hash>.bin, ctrl_<hash>.bin, manifest.tsv), so `spirv_harness --batch <folder>` can translate it.
// The stage is the word at control +0x714 (0 vertex, 1 fragment, 2 geometry, 5 compute).
// The control section's length as the translator reads it (NVN2: its size word, at least 0xd8; NVN1: the fixed 0x880).
uint32_t control_bytes(const uint8_t* control) {
    return read_control_section(control).switch2 ? std::max<uint32_t>(0xd8, rd32(control + 0x30)) : 0x880;
}

void dump_missing_block(const std::string& hash, const uint8_t* code, const uint8_t* control, uint32_t code_size) {
    static const std::string dir = nxrt::config_get_str("nvn", "dump_missing", "");
    if (dir.empty()) return;
    static std::mutex mu;
    static std::unordered_set<std::string> done;
    std::lock_guard<std::mutex> lk(mu);
    if (!done.insert(hash).second) return;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const ControlSection c = read_control_section(control);
    const uint32_t kCtrlBytes = control_bytes(control);
    uint32_t stage_word = 0;
    if (c.switch2) stage_word = static_cast<uint32_t>(c.stage);
    else std::memcpy(&stage_word, control + 0x714, 4);
    const char* stage = stage_word == 0 ? "vertex" : stage_word == 1 ? "fragment" : stage_word == 2 ? "geometry" : stage_word == 3 ? "tess_control"
                      : stage_word == 4 ? "tess_eval" : stage_word == 5 ? "compute" : "unknown";
    {
        std::ofstream f(dir + "/code_" + hash + ".bin", std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(code), code_size);
    }
    {
        std::ofstream f(dir + "/ctrl_" + hash + ".bin", std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(control), kCtrlBytes);
    }
    const std::string manifest = dir + "/manifest.tsv";
    const bool fresh = !std::filesystem::exists(manifest, ec);
    std::ofstream m(manifest, std::ios::app);
    if (fresh) m << "id\tstage\tcode_off\tcode_size\tctrl_off\tctrl_size\tprogram_start\tprogram_bytes\tconst_off\tconst_size\tcode_sha1_16\tcode_file\tctrl_file\n";
    char row[512];
    std::snprintf(row, sizeof row, "run_%s\t%s\t0x0\t0x%x\t0x0\t0x%x\t0x%x\t0x%x\t0x%x\t0x%x\t%s\tcode_%s.bin\tctrl_%s.bin\n", hash.c_str(), stage, code_size,
                  kCtrlBytes, c.program_start, c.program_size, c.constants_at, c.constants_size, hash.c_str(), hash.c_str(), hash.c_str());
    m << row;
}
}  // namespace

const TranslatedShader* ShaderCache::load(const std::string& hash, const uint8_t* code, const uint8_t* control, uint32_t code_size,
                                    const std::string* record_ptr) {
    // No file I/O under lock_. dir_ is written once, by open(), before the cache is used.
    auto miss = [&](const std::string& why) -> const TranslatedShader* {
        {
            std::lock_guard lk(lock_);
            auto r = by_hash_.emplace(hash, nullptr);
            if (!r.second) return r.first->second.get();   // another thread settled this hash while we were loading
            missing_++;
        }
        NXLOG_W("nvn", "shader %s (code %#x bytes): %s", hash.c_str(), code_size, why.c_str());
        return nullptr;
    };
    NXFT("shader.load");
    std::unique_ptr<Preloaded> pre = take_preloaded(hash);   // waits for a worker that is reading this file: one read, not two
    if (!pre) pre = cat_preload(hash, record_ptr);
    std::vector<uint32_t> words;
    SpirvFrom from = SpirvFrom::Memory;
    std::string translated_resources;   // outlives make_translated_shader below: record_ptr may point here
    if (pre) {
        words = std::move(pre->words);
        from = pre->from;
    } else {
        std::string bytes;
        if (!read_spv(hash, bytes, &from) || bytes.empty() || bytes.size() % 4) {
            dump_missing_block(hash, code, control, code_size);
            if (!shader_files::translate_now(hash, code, code_size, control, control_bytes(control), dir_, bytes, translated_resources) || bytes.empty() || bytes.size() % 4)
                return miss("no usable " + dir_ + "/" + hash + ".spv");
            from = SpirvFrom::Memory;   // this session's copy only: the cache gets the block from [nvn] dump_missing
            // the fresh SPIR-V goes with its own record, not with an older results row of the same hash (a failed or lost translation)
            if (!translated_resources.empty()) record_ptr = &translated_resources;
        }
        words.resize(bytes.size() / 4);
        std::memcpy(words.data(), bytes.data(), bytes.size());
    }

    auto info = std::make_unique<TranslatedShader>();
    std::string error;
    if (!make_translated_shader(code, control, std::move(words), record_ptr, *info, &error, pre ? &pre->refl : nullptr)) return miss(error);
    info->spirv_from = from;
    if (pre) info->spirv_words = pre->word_count;
    std::string flush;
    const TranslatedShader* out;
    {
        std::lock_guard lk(lock_);
        auto r = by_hash_.emplace(hash, std::move(info));   // a second reader of the same file loses here and its copy is dropped
        out = r.first->second.get();
        if (r.second) {
            drop_words(*r.first->second);                    // only the winner: recent_ is keyed by the pointer that stays
            loaded_++;
            note_order_locked(hash, flush);
        }
    }
    flush_order(flush);
    return out;
}

const TranslatedShader* ShaderCache::load_stub(const std::string& hash) {
    RowPlace at;
    {
        std::lock_guard lk(lock_);
        if (!open_) return nullptr;
        if (auto it = stubs_.find(hash); it != stubs_.end()) return it->second.get();
        if (auto ln = lines_.find(hash); ln != lines_.end()) at = ln->second;
    }
    std::string record;
    const bool have_record = read_record(hash, at, record);
    std::string bytes;
    SpirvFrom from = SpirvFrom::Memory;
    std::unique_ptr<TranslatedShader> info;
    if (read_spv(hash, bytes, &from) && !bytes.empty() && bytes.size() % 4 == 0) {
        std::vector<uint32_t> words(bytes.size() / 4);
        std::memcpy(words.data(), bytes.data(), bytes.size());
        bytes = std::string();
        info = std::make_unique<TranslatedShader>();
        info->hash = hash;
        std::string error;
        if (!reflect_module(words.data(), words.size(), info->layout, &error)) info.reset();
        if (info && have_record) {
            std::vector<RecordEntry> list;
            if (!parse_record(record, list) || !apply_record(info->layout, list)) info.reset();
        }
        if (info) {
            info->stage = info->layout.stage;
            if (info->stage == StageKind::Compute)
                for (int i = 0; i < 3; i++) info->workgroup[i] = std::max(info->layout.workgroup[i], 1u);
            info->spirv_words = static_cast<uint32_t>(words.size());
            info->spirv_from = from;
            info->spirv = std::move(words);
        }
    }
    std::lock_guard lk(lock_);
    auto r = stubs_.emplace(hash, std::move(info));   // another thread made the stub first: theirs stays, ours is dropped
    if (r.second && r.first->second) drop_words(*r.first->second);
    return r.first->second.get();
}

std::vector<std::string> ShaderCache::ordered_compute() {
    std::vector<std::string> out;
    if (!is_open() || stage_col_ < 0) return out;
    std::string row;
    for (const std::string& hash : pre_list_) {   // written by open() only
        RowPlace at;
        {
            std::lock_guard lk(lock_);
            if (auto it = lines_.find(hash); it != lines_.end()) at = it->second;
        }
        if (read_row(hash, at, row) && column_text(row, stage_col_) == "compute") out.push_back(hash);
    }
    return out;
}

size_t ShaderCache::loaded() const {
    std::lock_guard lk(lock_);
    return loaded_;
}

size_t ShaderCache::missing() const {
    std::lock_guard lk(lock_);
    return missing_;
}

bool ShaderCache::is_open() const {
    std::lock_guard lk(lock_);
    return open_;
}

const std::string& ShaderCache::dir() const { return dir_; }

// The folder of the running executable, or "" when it cannot be read.
static std::string exe_folder() {
    char buf[MAX_PATH];
    const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    return std::filesystem::path(buf).parent_path().string();
}

namespace {
// Gauges (nxrt/gauge.h) for the process cache. Declared after the cache in shader_cache(), so it is destroyed before the cache.
struct ShaderCacheGauges {
    explicit ShaderCacheGauges(const ShaderCache& c) {
        nxrt::gauge_register("nvn.shaders.loaded", [&c] { return static_cast<int64_t>(c.loaded()); });
        nxrt::gauge_register("nvn.shaders.missing", [&c] { return static_cast<int64_t>(c.missing()); });
    }
    ~ShaderCacheGauges() {
        nxrt::gauge_unregister("nvn.shaders.loaded");
        nxrt::gauge_unregister("nvn.shaders.missing");
    }
};
}  // namespace

ShaderCache& shader_cache() {
    static ShaderCache cache;
    static ShaderCacheGauges gauges(cache);
    static std::once_flag once;
    std::call_once(once, [] {
        std::string configured = nxrt::config_get_str("nvn", "shader_cache", "");
        if (!configured.empty()) {
            cache.open(configured);  // logs its own failure
            return;
        }
        // The working directory first, then the folder of the executable.
        std::vector<std::string> candidates = {"./shader_cache/spirv"};
        if (std::string exe = exe_folder(); !exe.empty()) candidates.push_back(exe + "/shader_cache/spirv");
        for (const std::string& dir : candidates) {
            std::error_code ec;
            if (!std::filesystem::exists(dir + "/results.tsv", ec)) continue;
            if (cache.open(dir)) return;
        }
        NXLOG_W("nvn", "no shader cache: set [nvn] shader_cache (NXRT_NVN_SHADER_CACHE) to a folder with results.tsv");
    });
    return cache;
}

}  // namespace nxrt::nvn::be
