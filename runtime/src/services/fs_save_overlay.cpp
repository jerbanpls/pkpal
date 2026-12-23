// SPDX-License-Identifier: GPL-3.0-or-later
// Test switches on a save data volume: trace and snapshot (fs_save_overlay.h).
#define _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING
#include "fs_save_overlay.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/qpc.h"
#include "nxrt/services_api.h"
#include "nxrt/text.h"

namespace stdfs = std::filesystem;

namespace nxrt::services::fs {

namespace {

constexpr const char* kSnap = "fs.snap";
constexpr const char* kTrace = "fs.trace";

double secs() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }

// Counts what went through a file; logged once at close.
struct Tally {
    std::atomic<uint64_t> writes{0}, bytes{0}, end{0}, reads{0}, read_bytes{0}, sizes{0};
    std::atomic<int64_t> last_size{-1};
    void wrote(int64_t off, uint64_t n) {
        writes.fetch_add(1, std::memory_order_relaxed);
        bytes.fetch_add(n, std::memory_order_relaxed);
        const uint64_t e = static_cast<uint64_t>(off) + n;
        uint64_t cur = end.load(std::memory_order_relaxed);
        while (e > cur && !end.compare_exchange_weak(cur, e, std::memory_order_relaxed)) {
        }
    }
};

// A file of the memory image. Read only: shares the image's bytes. Opened for writing: a private copy that is thrown away at close
// (the write is dropped), logged then.
class MemFile final : public VFile {
public:
    MemFile(std::shared_ptr<const std::vector<uint8_t>> img, std::string path, uint32_t mode, const char* what)
        : img_(std::move(img)), path_(std::move(path)), mode_(mode), what_(what), opened_(secs()) {
        if (mode_ & (kModeWrite | kModeAppend)) copy_ = img_ ? *img_ : std::vector<uint8_t>{};
    }
    ~MemFile() override {
        const double held = secs() - opened_;
        if (mode_ & (kModeWrite | kModeAppend))
            NXLOG_I(kSnap, "DROPPED write %s (%s, mode %u): %llu writes, %llu bytes, end %llu, set size %llu x (last %lld), open %.3f s", path_.c_str(),
                    what_, mode_, ull(t_.writes), ull(t_.bytes), ull(t_.end), ull(t_.sizes), static_cast<long long>(t_.last_size.load()), held);
        else
            NXLOG_I(kSnap, "served read %s from memory: %llu reads, %llu bytes of %zu, open %.3f s", path_.c_str(), ull(t_.reads),
                    ull(t_.read_bytes), img_ ? img_->size() : size_t{0}, held);
    }
    uint32_t read(int64_t offset, void* dst, uint64_t size, uint64_t* got) override {
        if (!(mode_ & kModeRead)) return rc::kReadNotPermitted;
        std::lock_guard<std::mutex> lk(mu_);
        const std::vector<uint8_t>& b = (mode_ & (kModeWrite | kModeAppend)) ? copy_ : *img_;
        if (offset < 0) return rc::kOutOfRange;
        const uint64_t off = static_cast<uint64_t>(offset);
        const uint64_t n = off >= b.size() ? 0 : std::min<uint64_t>(size, b.size() - off);
        if (n) std::memcpy(dst, b.data() + off, static_cast<size_t>(n));
        *got = n;
        t_.reads.fetch_add(1, std::memory_order_relaxed);
        t_.read_bytes.fetch_add(n, std::memory_order_relaxed);
        return 0;
    }
    uint32_t write(int64_t offset, const void* src, uint64_t size) override {
        if (!(mode_ & (kModeWrite | kModeAppend))) return rc::kWriteNotPermitted;
        if (offset < 0) return rc::kOutOfRange;
        std::lock_guard<std::mutex> lk(mu_);
        const uint64_t e = static_cast<uint64_t>(offset) + size;
        if (e > copy_.size()) copy_.resize(static_cast<size_t>(e));
        if (size) std::memcpy(copy_.data() + offset, src, static_cast<size_t>(size));
        t_.wrote(offset, size);
        return 0;
    }
    uint32_t flush() override { return 0; }
    uint32_t set_size(int64_t size) override {
        if (!(mode_ & (kModeWrite | kModeAppend))) return rc::kWriteNotPermitted;
        if (size < 0) return rc::kOutOfRange;
        std::lock_guard<std::mutex> lk(mu_);
        copy_.resize(static_cast<size_t>(size));
        t_.sizes.fetch_add(1, std::memory_order_relaxed);
        t_.last_size.store(size, std::memory_order_relaxed);
        return 0;
    }
    uint32_t get_size(int64_t* size) override {
        std::lock_guard<std::mutex> lk(mu_);
        *size = static_cast<int64_t>((mode_ & (kModeWrite | kModeAppend)) ? copy_.size() : (img_ ? img_->size() : 0));
        return 0;
    }

private:
    static unsigned long long ull(const std::atomic<uint64_t>& a) { return static_cast<unsigned long long>(a.load()); }
    std::shared_ptr<const std::vector<uint8_t>> img_;
    std::vector<uint8_t> copy_;
    std::string path_;
    uint32_t mode_;
    const char* what_;
    double opened_;
    std::mutex mu_;
    Tally t_;
};

// A disk file with its traffic logged at close (trace mode).
class TraceFile final : public VFile {
public:
    TraceFile(std::shared_ptr<VFile> f, std::string path, uint32_t mode, std::string where)
        : f_(std::move(f)), path_(std::move(path)), where_(std::move(where)), mode_(mode), opened_(secs()) {
        int64_t sz = -1;
        f_->get_size(&sz);
        size0_ = sz;
    }
    ~TraceFile() override {
        int64_t sz = -1;
        f_->get_size(&sz);
        const bool w = (mode_ & (kModeWrite | kModeAppend)) != 0;
        NXLOG_I(kTrace, "%s %s%s (mode %u): size %lld -> %lld, %llu writes %llu bytes end %llu, %llu reads %llu bytes, set size %llu x (last %lld), open %.3f s",
                w ? "WRITE closed" : "read closed", where_.c_str(), path_.c_str(), mode_, static_cast<long long>(size0_), static_cast<long long>(sz),
                ull(t_.writes), ull(t_.bytes), ull(t_.end), ull(t_.reads), ull(t_.read_bytes), ull(t_.sizes),
                static_cast<long long>(t_.last_size.load()), secs() - opened_);
    }
    uint32_t read(int64_t offset, void* dst, uint64_t size, uint64_t* got) override {
        const uint32_t r = f_->read(offset, dst, size, got);
        if (!r) {
            t_.reads.fetch_add(1, std::memory_order_relaxed);
            t_.read_bytes.fetch_add(*got, std::memory_order_relaxed);
        }
        return r;
    }
    uint32_t write(int64_t offset, const void* src, uint64_t size) override {
        const uint32_t r = f_->write(offset, src, size);
        if (!r) t_.wrote(offset, size);
        else NXLOG_W(kTrace, "write %s%s @%lld +%llu -> 0x%x", where_.c_str(), path_.c_str(), static_cast<long long>(offset),
                     static_cast<unsigned long long>(size), r);
        return r;
    }
    uint32_t flush() override { return f_->flush(); }
    uint32_t set_size(int64_t size) override {
        t_.sizes.fetch_add(1, std::memory_order_relaxed);
        t_.last_size.store(size, std::memory_order_relaxed);
        return f_->set_size(size);
    }
    uint32_t get_size(int64_t* size) override { return f_->get_size(size); }

private:
    static unsigned long long ull(const std::atomic<uint64_t>& a) { return static_cast<unsigned long long>(a.load()); }
    std::shared_ptr<VFile> f_;
    std::string path_, where_;
    uint32_t mode_;
    int64_t size0_ = -1;
    double opened_;
    Tally t_;
};

// fsapi::set_save_image_provider / set_save_write_tap (set once, early; read at mounts and opens)
std::mutex g_api_mu;
fsapi::SaveImageProvider g_provider = nullptr;
std::vector<std::string> g_provider_keep;
std::atomic<fsapi::SaveWriteTap> g_tap{nullptr};

fsapi::SaveImageProvider provider() {
    std::lock_guard<std::mutex> lk(g_api_mu);
    return g_provider;
}

// A disk file opened for writing whose writes the tap sees first.
class TapFile final : public VFile {
public:
    TapFile(std::shared_ptr<VFile> f, std::string key, std::string path) : f_(std::move(f)), key_(std::move(key)), path_(std::move(path)) {}
    uint32_t read(int64_t offset, void* dst, uint64_t size, uint64_t* got) override { return f_->read(offset, dst, size, got); }
    uint32_t write(int64_t offset, const void* src, uint64_t size) override {
        if (fsapi::SaveWriteTap t = g_tap.load(std::memory_order_acquire)) t(key_, path_, offset, src, size);
        return f_->write(offset, src, size);
    }
    uint32_t flush() override { return f_->flush(); }
    uint32_t set_size(int64_t size) override { return f_->set_size(size); }
    uint32_t get_size(int64_t* size) override { return f_->get_size(size); }

private:
    std::shared_ptr<VFile> f_;
    std::string key_, path_;
};

bool under(const std::string& path, const std::string& dir) {
    if (dir.empty() || dir == "/") return true;
    return path == dir || (path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/');
}

}  // namespace

SaveOverlay::SaveOverlay(std::string key, bool snap) : key_(std::move(key)) {
    trace_ = config_get_bool("fs", "save_trace", false);
    snap_ = snap;
    std::string keep = config_get_str("fs", "save_snapshot_keep", "");
    size_t at = 0;
    while (at <= keep.size()) {
        const size_t comma = keep.find(',', at);
        std::string one = text::trim(keep.substr(at, comma == std::string::npos ? std::string::npos : comma - at));
        if (!one.empty()) {
            if (one[0] != '/') one = "/" + one;
            while (one.size() > 1 && one.back() == '/') one.pop_back();
            keep_.push_back(one);
        }
        if (comma == std::string::npos) break;
        at = comma + 1;
    }
    {
        std::lock_guard<std::mutex> lk(g_api_mu);
        if (snap_ && g_provider) keep_.insert(keep_.end(), g_provider_keep.begin(), g_provider_keep.end());
    }
    if (snap_) {
        if (provider()) load_provided();
        else load_image();
    }
    if (trace_) NXLOG_I(kTrace, "save trace on for %s", key_.c_str());
}

namespace {
// Every overlay of this process, by save key (one per key, made at the save's first mount).
struct Registry {
    std::mutex mu;
    std::map<std::string, std::shared_ptr<SaveOverlay>> all;
};
Registry& registry() {
    static Registry r;
    return r;
}
}  // namespace

void SaveOverlay::release() {
    if (!snap_.exchange(false, std::memory_order_acq_rel)) return;
    NXLOG_I(kSnap, "save %s: snapshot mode off (released): every path goes to the disk volume from now on (%llu mutations were dropped)",
            key_.c_str(), static_cast<unsigned long long>(dropped_count()));
}

int SaveOverlay::release_all() {
    std::vector<std::shared_ptr<SaveOverlay>> ovs;
    {
        std::lock_guard<std::mutex> lk(registry().mu);
        for (const auto& [k, o] : registry().all)
            if (o && o->snapshot()) ovs.push_back(o);
    }
    for (const auto& o : ovs) o->release();
    return static_cast<int>(ovs.size());
}

std::shared_ptr<SaveOverlay> SaveOverlay::for_save(const std::string& key) {
    std::mutex& mu = registry().mu;
    std::map<std::string, std::shared_ptr<SaveOverlay>>& all = registry().all;
    const bool trace = config_get_bool("fs", "save_trace", false);
    const bool snap = (!config_get_str("fs", "save_snapshot", "").empty() || provider()) &&
                      key.rfind(config_get_str("fs", "save_snapshot_key", "account/"), 0) == 0;
    const bool tap = g_tap.load(std::memory_order_acquire) != nullptr;
    if (!trace && !snap && !tap) return nullptr;
    std::lock_guard<std::mutex> lk(mu);
    auto& o = all[key];
    if (!o) o = std::make_shared<SaveOverlay>(key, snap);   // trace only for a save the snapshot key does not name
    return o;
}

void SaveOverlay::load_image() {
    const double t0 = secs();
    const stdfs::path root = stdfs::u8path(config_get_str("fs", "save_snapshot", ""));
    std::error_code ec;
    uint64_t total = 0;
    for (auto it = stdfs::recursive_directory_iterator(root, ec); !ec && it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
        std::string rel = "/" + stdfs::relative(it->path(), root, ec).generic_string();
        if (it->is_directory(ec)) {
            dirs_.insert(rel);
            continue;
        }
        std::ifstream in(it->path(), std::ios::binary);
        auto bytes = std::make_shared<std::vector<uint8_t>>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        total += bytes->size();
        NXLOG_I(kSnap, "snapshot file %s: %zu bytes", rel.c_str(), bytes->size());
        files_[rel] = std::move(bytes);
        for (size_t s = rel.rfind('/'); s != std::string::npos && s > 0; s = rel.rfind('/', s - 1)) dirs_.insert(rel.substr(0, s));
    }
    loaded_at_ = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    std::string keep;
    for (const std::string& k : keep_) keep += (keep.empty() ? "" : ",") + k;
    NXLOG_I(kSnap, "save %s served from snapshot %s: %zu files, %zu folders, %llu bytes, read in %.3f s%s; kept on disk: %s", key_.c_str(),
            root.string().c_str(), files_.size(), dirs_.size(), static_cast<unsigned long long>(total), secs() - t0,
            ec ? " (listing failed)" : "", keep.empty() ? "nothing" : keep.c_str());
}

void SaveOverlay::load_provided() {
    const double t0 = secs();
    NXLOG_I(kSnap, "save %s: asking the save image provider for its files (the game waits for them)", key_.c_str());
    std::vector<fsapi::SaveImageFile> got;
    std::string why;
    const bool ok = provider()(key_, &got, &why);
    uint64_t total = 0;
    for (fsapi::SaveImageFile& f : got) {
        std::string rel = f.path.empty() || f.path[0] != '/' ? "/" + f.path : f.path;
        total += f.bytes.size();
        NXLOG_I(kSnap, "image file %s: %zu bytes", rel.c_str(), f.bytes.size());
        for (size_t s = rel.rfind('/'); s != std::string::npos && s > 0; s = rel.rfind('/', s - 1)) dirs_.insert(rel.substr(0, s));
        files_[rel] = std::make_shared<const std::vector<uint8_t>>(std::move(f.bytes));
    }
    loaded_at_ = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    std::string keep;
    for (const std::string& k : keep_) keep += (keep.empty() ? "" : ",") + k;
    if (ok)
        NXLOG_I(kSnap, "save %s served from memory: %zu files, %zu folders, %llu bytes, after %.3f s; kept on disk: %s", key_.c_str(), files_.size(),
                dirs_.size(), static_cast<unsigned long long>(total), secs() - t0, keep.empty() ? "nothing" : keep.c_str());
    else
        NXLOG_W(kSnap, "save %s: the image provider has no files (%s) after %.3f s: the save shows only what is kept on disk (%s)", key_.c_str(),
                why.c_str(), secs() - t0, keep.empty() ? "nothing" : keep.c_str());
}

bool SaveOverlay::kept(const std::string& path) const {
    for (const std::string& k : keep_)
        if (under(path, k)) return true;
    return false;
}

bool SaveOverlay::image_file(const std::string& path, int64_t* size) const {
    std::lock_guard<std::mutex> fl(files_mu_);
    auto it = files_.find(path);
    if (it == files_.end()) return false;
    if (size) *size = static_cast<int64_t>(it->second->size());
    return true;
}

bool SaveOverlay::image_dir(const std::string& path) const {
    std::lock_guard<std::mutex> fl(files_mu_);
    return path == "/" || path.empty() || dirs_.count(path) != 0;
}

uint32_t SaveOverlay::open_image(const std::string& path, uint32_t mode, std::shared_ptr<VFile>* out) {
    std::shared_ptr<const std::vector<uint8_t>> img;
    {
        std::lock_guard<std::mutex> fl(files_mu_);
        auto it = files_.find(path);
        if (it == files_.end()) return rc::kPathNotFound;
        img = it->second;
    }
    const bool w = (mode & (kModeWrite | kModeAppend)) != 0;
    if (w) {
        std::lock_guard<std::mutex> lk(mu_);
        ++dropped_;
    }
    NXLOG_I(kSnap, "%s %s (mode %u, %zu bytes in the image)", w ? "open for writing (dropped copy)" : "open for reading", path.c_str(), mode,
            img->size());
    *out = std::make_shared<MemFile>(std::move(img), path, mode, "image file");
    return 0;
}

void SaveOverlay::update_files(const std::vector<std::pair<std::string, std::shared_ptr<const std::vector<uint8_t>>>>& files) {
    std::lock_guard<std::mutex> fl(files_mu_);
    for (const auto& [path, bytes] : files) {
        const std::string rel = path.empty() || path[0] != '/' ? "/" + path : path;
        const auto it = files_.find(rel);
        NXLOG_I(kSnap, "save %s: image file %s %s: %zu bytes (was %zu)", key_.c_str(), rel.c_str(), it == files_.end() ? "added" : "replaced",
                bytes->size(), it == files_.end() ? size_t{0} : it->second->size());
        for (size_t s = rel.rfind('/'); s != std::string::npos && s > 0; s = rel.rfind('/', s - 1)) dirs_.insert(rel.substr(0, s));
        files_[rel] = bytes;
    }
}

int SaveOverlay::update_all(const std::vector<std::pair<std::string, std::shared_ptr<const std::vector<uint8_t>>>>& files) {
    std::vector<std::shared_ptr<SaveOverlay>> ovs;
    {
        std::lock_guard<std::mutex> lk(registry().mu);
        for (const auto& [k, o] : registry().all)
            if (o && o->snapshot()) ovs.push_back(o);
    }
    for (const auto& o : ovs) o->update_files(files);
    return static_cast<int>(ovs.size());
}

std::shared_ptr<VFile> SaveOverlay::dropped_writer(const std::string& path, uint32_t mode) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        ++dropped_;
    }
    NXLOG_I(kSnap, "open for writing (dropped, new file) %s (mode %u)", path.c_str(), mode);
    return std::make_shared<MemFile>(nullptr, path, mode | kModeRead, "not in the image");
}

void SaveOverlay::list_image(const std::string& path, std::vector<DirItem>* out) const {
    std::lock_guard<std::mutex> fl(files_mu_);
    const std::string base = path == "/" ? "" : path;
    auto child = [&](const std::string& p, std::string* name) {
        if (p.size() <= base.size() + 1 || p.compare(0, base.size(), base) != 0 || p[base.size()] != '/') return false;
        *name = p.substr(base.size() + 1);
        return name->find('/') == std::string::npos;
    };
    std::string name;
    for (const std::string& d : dirs_)
        if (child(d, &name)) out->push_back({name, true, 0});
    for (const auto& [p, b] : files_)
        if (child(p, &name)) out->push_back({name, false, static_cast<int64_t>(b->size())});
}

FileTimes SaveOverlay::image_times() const {
    FileTimes t;
    t.created = t.modified = t.accessed = loaded_at_;
    t.valid = true;
    return t;
}

void SaveOverlay::drop(const char* op, const std::string& path, const char* more) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        ++dropped_;
    }
    NXLOG_I(kSnap, "DROPPED %s %s%s", op, path.c_str(), more);
}

uint64_t SaveOverlay::dropped_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return dropped_;
}

std::shared_ptr<VFile> SaveOverlay::traced(std::shared_ptr<VFile> f, const std::string& path, uint32_t mode, const char* where) {
    if (f && (mode & (kModeWrite | kModeAppend)) && g_tap.load(std::memory_order_acquire)) f = std::make_shared<TapFile>(std::move(f), key_, path);
    if (!trace_ || !f) return f;
    NXLOG_I(kTrace, "open %s%s mode %u", where, path.c_str(), mode);
    return std::make_shared<TraceFile>(std::move(f), path, mode, where);
}

}  // namespace nxrt::services::fs

namespace nxrt::services::fsapi {

void set_save_image_provider(SaveImageProvider fn, const std::vector<std::string>& keep) {
    std::lock_guard<std::mutex> lk(fs::g_api_mu);
    fs::g_provider = fn;
    fs::g_provider_keep.clear();
    for (std::string k : keep) {
        if (k.empty()) continue;
        if (k[0] != '/') k = "/" + k;
        while (k.size() > 1 && k.back() == '/') k.pop_back();
        fs::g_provider_keep.push_back(k);
    }
    NXLOG_I(fs::kSnap, "save image provider %s (%zu folders kept on disk)", fn ? "set" : "cleared", fs::g_provider_keep.size());
}

int release_save_images() {
    const int n = fs::SaveOverlay::release_all();
    NXLOG_I(fs::kSnap, "save images released: %d save(s) back on the disk volume", n);
    return n;
}

int update_save_images(const std::vector<SaveImageFile>& files) {
    std::vector<std::pair<std::string, std::shared_ptr<const std::vector<uint8_t>>>> v;
    v.reserve(files.size());
    for (const SaveImageFile& f : files) v.emplace_back(f.path, std::make_shared<const std::vector<uint8_t>>(f.bytes));
    const int n = fs::SaveOverlay::update_all(v);
    NXLOG_I(fs::kSnap, "save images updated: %zu files into %d save(s)", files.size(), n);
    return n;
}

void set_save_write_tap(SaveWriteTap fn) {
    fs::g_tap.store(fn, std::memory_order_release);
    NXLOG_I(fs::kTrace, "save write tap %s", fn ? "set" : "cleared");
}

}  // namespace nxrt::services::fsapi
