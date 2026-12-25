// SPDX-License-Identifier: GPL-3.0-or-later
// fsp-srv (S3c): the file system service of the application.
//   * RomFS: OpenDataStorageByCurrentProcess returns an IStorage over a RomFS image synthesised from the loose game folder
//     ([fs] romfs, default game/romfs; fs_romfs.h). The SDK parses the RomFS itself (nn::fs::MountRom), so the storage is byte addressed.
//     OpenDataFileSystemByCurrentProcess serves the same folder as a read-only IFileSystem. The player's mod folder is layered
//     over it ([fs] romfs_mod).
//   * Save data: account, device and cache saves live in folders under [fs] save_dir (default %APPDATA%\<game save_folder>\save, nxrt/game.h) with the journal
//     semantics of fs_volume.h: writes are invisible to the committed state until IFileSystem::Commit.
//   * SD card, game card, BIS: absent (the results of a console without them).
// Command ids, argument layouts: Switchbrew "Filesystem services", ScarletNX fs.swipc (GPL-3.0-or-later), Ryujinx IFileSystemProxy (MIT).
// The commit/recovery design is smo-recomp runtime/fs/nnfs.c (GPL-3.0), see fs_volume.h.
#define _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include "fs_romfs.h"
#include "nxrt/nup.h"
#include "fs_volume.h"
#include "fs_save_missing.h"
#include "fs_save_overlay.h"
#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/gauge.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"
#include "services_internal.h"

namespace stdfs = std::filesystem;

namespace nxrt::services {

namespace {

using ipc::Incoming;
using ipc::Outgoing;
using ipc::Service;
using fs::Volume;

constexpr size_t kPathBuf = 0x301;
constexpr uint32_t kUnsupportedWrite = fs::rc::kReadOnlyFileSystem;

// ---- process-wide state ---------------------------------------------------------------------------------------------------------

struct FsState {
    std::mutex mu;
    std::shared_ptr<fs::RomfsImage> rom;
    bool rom_failed = false;
    std::string rom_error;                                 // why the RomFS image could not be built
    std::map<uint64_t, std::shared_ptr<fs::RomfsImage>> aoc;   // add-on id -> its RomFS image (null: could not be built)
    std::map<std::string, std::weak_ptr<Volume>> saves;   // key -> open volume (one at a time per save)
    std::map<uint64_t, std::string> ids;                  // SaveDataId -> key, for the commands that name a save by id
};
FsState& st() {
    static FsState s;
    return s;
}

// ---- save data keys ---------------------------------------------------------------------------------------------------------------

struct SaveAttr {
    uint64_t application_id = 0;
    uint8_t uid[16] = {};
    uint64_t system_id = 0;
    uint8_t type = 0, rank = 0;
    uint16_t index = 0;
    uint8_t raw[0x40] = {};
};

SaveAttr parse_attr(const uint8_t* p) {
    SaveAttr a;
    std::memcpy(a.raw, p, 0x40);
    std::memcpy(&a.application_id, p, 8);
    std::memcpy(a.uid, p + 8, 16);
    std::memcpy(&a.system_id, p + 24, 8);
    a.type = p[32];
    a.rank = p[33];
    std::memcpy(&a.index, p + 34, 2);
    if (a.application_id == 0) a.application_id = profile().program_id;
    return a;
}

std::string hex_of(const uint8_t* p, size_t n) {
    char b[3];
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof b, "%02x", p[i]);
        s += b;
    }
    return s;
}

// The folder name (relative, '/' separated) of a save: SaveDataType 0 System, 1 Account, 2 Bcat, 3 Device, 4 Temporary, 5 Cache, 6 SystemBcat.
std::string save_key(const SaveAttr& a) {
    std::string k;
    if (a.application_id != profile().program_id) {
        char b[24];
        std::snprintf(b, sizeof b, "app%016llx/", static_cast<unsigned long long>(a.application_id));
        k = b;
    }
    char b[40];
    switch (a.type) {
        case 1: k += "account/" + hex_of(a.uid, 16); break;
        case 3: k += "device"; break;
        case 5: std::snprintf(b, sizeof b, "cache/%u", a.index); k += b; break;
        case 0:
        case 6: std::snprintf(b, sizeof b, "system/%016llx", static_cast<unsigned long long>(a.system_id)); k += b; break;
        case 2: k += "bcat"; break;
        default: std::snprintf(b, sizeof b, "temporary/%u", a.index); k += b; break;
    }
    return k;
}

uint64_t save_id_of(const std::string& key) {
    uint64_t h = 1469598103934665603ull;   // FNV-1a
    for (unsigned char c : key) h = (h ^ c) * 1099511628211ull;
    return h;
}

stdfs::path root_of(const std::string& key) {
    stdfs::path p = stdfs::u8path(save_dir());
    p /= stdfs::u8path(key);
    return p;
}
stdfs::path meta_of(const std::string& key) { return stdfs::path(root_of(key).string() + ".meta"); }

struct SaveMeta {
    int64_t size = 0, journal = 0;
    uint64_t owner = 0;
    std::string attr_hex;
    bool ok = false;
};
SaveMeta read_meta(const std::string& key) {
    SaveMeta m;
    std::ifstream in(meta_of(key));
    std::string line;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "size") m.size = std::strtoll(v.c_str(), nullptr, 10);
        else if (k == "journal") m.journal = std::strtoll(v.c_str(), nullptr, 10);
        else if (k == "owner") m.owner = std::strtoull(v.c_str(), nullptr, 16);
        else if (k == "attr") m.attr_hex = v;
        m.ok = true;
    }
    return m;
}
void write_meta(const std::string& key, const SaveMeta& m) {
    std::error_code ec;
    stdfs::create_directories(meta_of(key).parent_path(), ec);
    const stdfs::path tmp(meta_of(key).string() + ".tmp");
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << "size=" << m.size << "\njournal=" << m.journal << "\nowner=" << std::hex << m.owner << std::dec << "\nattr=" << m.attr_hex << "\n";
    }
    stdfs::rename(tmp, meta_of(key), ec);
}

bool save_exists(const std::string& key) {
    std::error_code ec;
    return stdfs::exists(meta_of(key), ec) && stdfs::is_directory(root_of(key), ec);
}

uint32_t create_save(const SaveAttr& a, int64_t size, int64_t journal, uint64_t owner) {
    const std::string key = save_key(a);
    if (save_exists(key)) return fs::rc::kPathAlreadyExists;
    std::error_code ec;
    stdfs::create_directories(root_of(key), ec);
    if (ec) return fs::rc::kGenericFailure;
    SaveMeta m;
    m.size = size;
    m.journal = journal;
    m.owner = owner ? owner : profile().save_data_owner_id;
    m.attr_hex = hex_of(a.raw, 0x40);
    write_meta(key, m);
    std::lock_guard<std::mutex> lk(st().mu);
    st().ids[save_id_of(key)] = key;
    NXLOG_I("fs", "save data created: %s (%lld bytes, journal %lld)", key.c_str(), static_cast<long long>(size), static_cast<long long>(journal));
    return 0;
}

std::shared_ptr<Volume> open_save_volume(const std::string& key, bool read_only) {
    std::lock_guard<std::mutex> lk(st().mu);
    auto it = st().saves.find(key);
    if (!read_only && it != st().saves.end())
        if (auto v = it->second.lock()) return v;
    const SaveMeta m = read_meta(key);
    auto v = std::make_shared<Volume>(root_of(key).string(), true, read_only, static_cast<uint64_t>(m.size));
    if (!v->ok()) return nullptr;
    if (!read_only) st().saves[key] = v;
    st().ids[save_id_of(key)] = key;
    return v;
}

// ---- the interfaces -----------------------------------------------------------------------------------------------------------

bool get_path(const Incoming& req, size_t n, std::string* out, uint32_t* err) {
    const ipc::GuestBuffer b = req.input(n);
    if (!b.addr) {
        *err = fs::rc::kInvalidArgument;
        return false;
    }
    return fs::normalize_path(reinterpret_cast<const char*>(static_cast<uintptr_t>(b.addr)), static_cast<size_t>(std::min<uint64_t>(b.size, kPathBuf)), out, err);
}

#define PATH_OR_FAIL(var, n)                       \
    std::string var;                               \
    {                                              \
        uint32_t perr = 0;                         \
        if (!get_path(req, n, &var, &perr)) return perr; \
    }

// Gauges (include/nxrt/gauge.h). An open file or directory counts while its service object lives: the command handlers hold OpenCount.
GaugeCounter g_open_files("fs.open_files");
GaugeCounter g_open_dirs("fs.open_dirs");
GaugeCounter g_bytes_read("fs.bytes_read");   // bytes returned by IFile::Read so far
struct OpenCount {
    explicit OpenCount(GaugeCounter& g) : c(g) { c.add(1); }
    ~OpenCount() { c.sub(1); }
    OpenCount(const OpenCount&) = delete;
    OpenCount& operator=(const OpenCount&) = delete;
    GaugeCounter& c;
};

// `keep` holds the Volume alive for as long as the file: the game may close the file-system session (unmount) while a file is
// open, and the Volume's destructor drops its work folder -- the open file then vanished and every write failed with ENOENT.
std::shared_ptr<Service> make_file(std::shared_ptr<fs::VFile> f, const std::string& path, std::shared_ptr<fs::Volume> keep = nullptr) {
    auto open = std::make_shared<OpenCount>(g_open_files);
    return make_iface("nn::fssrv::sf::IFile", [f, path, open, keep](Service& s) {
        s.on(0, "Read", [f, open](Incoming& req, Outgoing& rsp) -> uint32_t {
            const int64_t off = req.read<int64_t>(8);
            const uint64_t size = req.read<uint64_t>(16);
            const ipc::GuestBuffer out = req.output(0);
            if (!out.addr && size) return fs::rc::kInvalidArgument;
            uint64_t got = 0;
            const uint32_t r = f->read(off, reinterpret_cast<void*>(static_cast<uintptr_t>(out.addr)), std::min(size, out.size), &got);
            if (r) return r;
            g_bytes_read.add(static_cast<int64_t>(got));
            rsp.put<uint64_t>(got);
            return 0;
        });
        s.on(1, "Write", [f](Incoming& req, Outgoing&) -> uint32_t {
            const int64_t off = req.read<int64_t>(8);
            const uint64_t size = req.read<uint64_t>(16);
            const ipc::GuestBuffer in = req.input(0);
            if (!in.addr && size) return fs::rc::kInvalidArgument;
            if (in.size < size) return fs::rc::kInvalidArgument;
            const uint32_t r = f->write(off, reinterpret_cast<const void*>(static_cast<uintptr_t>(in.addr)), size);
            if (r) return r;
            if (req.read<uint32_t>(0) & 1) return f->flush();   // WriteOption flush
            return 0;
        });
        s.on(2, "Flush", [f](Incoming&, Outgoing&) -> uint32_t { return f->flush(); });
        s.on(3, "SetSize", [f](Incoming& req, Outgoing&) -> uint32_t { return f->set_size(req.read<int64_t>(0)); });
        s.on(4, "GetSize", [f](Incoming&, Outgoing& rsp) -> uint32_t {
            int64_t sz = 0;
            const uint32_t r = f->get_size(&sz);
            if (r) return r;
            rsp.put<int64_t>(sz);
            return 0;
        });
        s.on(5, "OperateRange", [](Incoming&, Outgoing& rsp) -> uint32_t {   // QueryRangeInfo (0x40 bytes), nothing to report
            rsp.bytes.insert(rsp.bytes.end(), 0x40, uint8_t{0});
            return 0;
        });
    });
}

std::shared_ptr<Service> make_dir(std::vector<fs::DirItem> items) {
    auto list = std::make_shared<std::vector<fs::DirItem>>(std::move(items));
    auto pos = std::make_shared<size_t>(0);
    auto open = std::make_shared<OpenCount>(g_open_dirs);
    return make_iface("nn::fssrv::sf::IDirectory", [list, pos, open](Service& s) {
        s.on(0, "Read", [list, pos, open](Incoming& req, Outgoing& rsp) -> uint32_t {
            const ipc::GuestBuffer out = req.output(0);
            const size_t cap = static_cast<size_t>(out.size / 0x310);
            size_t n = 0;
            while (n < cap && *pos < list->size()) {
                uint8_t* e = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(out.addr)) + n * 0x310;
                std::memset(e, 0, 0x310);
                const fs::DirItem& it = (*list)[*pos];
                std::memcpy(e, it.name.data(), std::min<size_t>(it.name.size(), 0x300));
                e[0x304] = it.is_dir ? 0 : 1;
                const int64_t sz = it.is_dir ? 0 : it.size;
                std::memcpy(e + 0x308, &sz, 8);
                n++;
                (*pos)++;
            }
            rsp.put<int64_t>(static_cast<int64_t>(n));
            return 0;
        });
        s.on(1, "GetEntryCount", [list](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<int64_t>(static_cast<int64_t>(list->size()));
            return 0;
        });
    });
}

// The test switches of fs_save_overlay.h, per save command: `ov` null = off. snap(ov, p): the path is the snapshot's to answer (not a
// kept folder); trace logs each mutation of the disk volume.
bool snap(const std::shared_ptr<fs::SaveOverlay>& ov, const std::string& p) { return ov && ov->snapshot() && !ov->kept(p); }
void trace(const std::shared_ptr<fs::SaveOverlay>& ov, const std::string& label, const char* op, const std::string& p, uint32_t r,
           const std::string& more = "") {
    if (ov && ov->tracing()) NXLOG_I("fs.trace", "%s %s%s%s -> 0x%x", op, label.c_str(), p.c_str(), more.c_str(), r);
}

std::shared_ptr<Service> make_filesystem(std::shared_ptr<Volume> v, std::string label, std::shared_ptr<fs::SaveOverlay> ov = nullptr) {
    return make_iface("nn::fssrv::sf::IFileSystem", [v, label, ov](Service& s) {
        s.on(0, "CreateFile", [v, label, ov](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            const int64_t size = req.read<int64_t>(8);
            if (snap(ov, p)) {
                ov->drop("CreateFile", p, (" size " + std::to_string(size)).c_str());
                return 0;
            }
            // A kept file can sit in a folder only the snapshot's image has (the game sees the image's folders and never creates
            // them): make its parent folders on disk first, or the create fails and the game's next open of the file comes back empty.
            if (ov && ov->snapshot()) {
                for (size_t at = p.find('/', 1); at != std::string::npos; at = p.find('/', at + 1)) {
                    const std::string dir = p.substr(0, at);
                    uint32_t type = 0;
                    if (v->entry_type(dir, &type) == 0) continue;
                    const uint32_t rd = v->create_dir(dir);
                    NXLOG_I("fs.snap", "CreateFile %s (kept): its folder %s was only in the image: made on disk -> 0x%x", p.c_str(),
                            dir.c_str(), rd);
                }
            }
            const uint32_t r = v->create_file(p, size);
            trace(ov, label, "CreateFile", p, r, " size " + std::to_string(size));
            return r;
        });
        s.on(1, "DeleteFile", [v, label, ov](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            if (snap(ov, p)) {
                ov->drop("DeleteFile", p);
                return 0;
            }
            const uint32_t r = v->delete_file(p);
            trace(ov, label, "DeleteFile", p, r);
            return r;
        });
        s.on(2, "CreateDirectory", [v, label, ov](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            if (snap(ov, p)) {
                ov->drop("CreateDirectory", p);
                return ov->image_dir(p) ? fs::rc::kPathAlreadyExists : 0;
            }
            const uint32_t r = v->create_dir(p);
            trace(ov, label, "CreateDirectory", p, r);
            return r;
        });
        s.on(3, "DeleteDirectory", [v, label, ov](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            if (snap(ov, p)) {
                ov->drop("DeleteDirectory", p);
                return 0;
            }
            const uint32_t r = v->delete_dir(p);
            trace(ov, label, "DeleteDirectory", p, r);
            return r;
        });
        s.on(4, "DeleteDirectoryRecursively", [v, label, ov](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            if (snap(ov, p)) {
                ov->drop("DeleteDirectoryRecursively", p);
                return 0;
            }
            const uint32_t r = v->delete_dir_recursive(p);
            trace(ov, label, "DeleteDirectoryRecursively", p, r);
            return r;
        });
        s.on(5, "RenameFile", [v, label, ov](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(a, 0);
            PATH_OR_FAIL(b, 1);
            if (snap(ov, a) || snap(ov, b)) {
                ov->drop("RenameFile", a, (" -> " + b).c_str());
                return 0;
            }
            const uint32_t r = v->rename_file(a, b);
            trace(ov, label, "RenameFile", a, r, " -> " + b);
            return r;
        });
        s.on(6, "RenameDirectory", [v, label, ov](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(a, 0);
            PATH_OR_FAIL(b, 1);
            if (snap(ov, a) || snap(ov, b)) {
                ov->drop("RenameDirectory", a, (" -> " + b).c_str());
                return 0;
            }
            const uint32_t r = v->rename_dir(a, b);
            trace(ov, label, "RenameDirectory", a, r, " -> " + b);
            return r;
        });
        s.on(7, "GetEntryType", [v, ov](Incoming& req, Outgoing& rsp) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            uint32_t t = 0;
            if (snap(ov, p)) {
                if (ov->image_file(p)) t = 1;
                else if (ov->image_dir(p)) t = 0;
                else return fs::rc::kPathNotFound;
                rsp.put<uint32_t>(t);
                return 0;
            }
            const uint32_t r = v->entry_type(p, &t);
            if (r) return r;
            rsp.put<uint32_t>(t);
            return 0;
        });
        s.on(8, "OpenFile", [v, label, ov](Incoming& req, Outgoing& rsp) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            std::shared_ptr<fs::VFile> f;
            const uint32_t mode = req.read<uint32_t>(0);
            const bool write = (mode & (fs::kModeWrite | fs::kModeAppend)) != 0;
            if (snap(ov, p)) {
                uint32_t r = ov->open_image(p, mode, &f);
                if (r && write) {
                    f = ov->dropped_writer(p, mode);
                    r = 0;
                }
                if (r) {
                    NXLOG_I("fs.snap", "OpenFile %s (mode %u): not in the snapshot -> 0x%x", p.c_str(), mode, r);
                    return r;
                }
                rsp.put_service(make_file(f, p, v));
                return 0;
            }
            uint32_t r = v->open_file(p, mode, &f);
            if (r == fs::rc::kPathNotFound && write && v->journalled() && !v->read_only()) {
                // The game does not check that creating its save file worked: a missing one is made here, or no later save would succeed.
                const uint32_t made = v->create_file(p, 0);
                if (made && made != fs::rc::kPathAlreadyExists) {   // "already exists": another thread was faster
                    NXLOG_W("fs", "OpenFile %s%s for writing: not there, and creating it failed -> 0x%x", label.c_str(), p.c_str(), made);
                } else {
                    r = v->open_file(p, mode, &f);
                    if (r) NXLOG_W("fs", "OpenFile %s%s for writing: not there, created, but opening it failed -> 0x%x", label.c_str(), p.c_str(), r);
                    else NXLOG_W("fs", "OpenFile %s%s for writing: not there, created and opened", label.c_str(), p.c_str());
                }
            }
            diag_note_file("open", (label + p).c_str());
            if (r) {
                if (r == fs::rc::kPathNotFound && v->journalled()) fs::note_missing_save_file(*v, label, p);
                if (write) {   // named at warning level: the game may write on with the handle it never got
                    static std::atomic<int> told{0};
                    if (told.fetch_add(1, std::memory_order_relaxed) < 20)
                        NXLOG_W("fs", "OpenFile %s%s for writing failed (mode %u) -> 0x%x", label.c_str(), p.c_str(), mode, r);
                } else {
                    NXLOG_D("fs", "OpenFile %s%s (mode %u) -> 0x%x", label.c_str(), p.c_str(), mode, r);
                }
                return r;
            }
            if (ov) f = ov->traced(f, p, mode, label.c_str());
            rsp.put_service(make_file(f, p, v));
            return 0;
        });
        s.on(9, "OpenDirectory", [v, label, ov](Incoming& req, Outgoing& rsp) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            std::vector<fs::DirItem> items;
            uint32_t r = 0;
            if (snap(ov, p)) {
                // The image's entries, plus the disk's entries that are kept folders (the root lists both kinds).
                if (!ov->image_dir(p)) return fs::rc::kPathNotFound;
                ov->list_image(p, &items);
                std::vector<fs::DirItem> disk;
                if (v->list_dir(p, &disk) == 0)
                    for (const fs::DirItem& it : disk)
                        if (ov->kept((p == "/" ? "" : p) + "/" + it.name)) items.push_back(it);
                std::sort(items.begin(), items.end(), [](const fs::DirItem& a, const fs::DirItem& b) { return a.name < b.name; });
                std::string names;
                for (const fs::DirItem& it : items) names += " " + it.name;
                NXLOG_I("fs.snap", "OpenDirectory %s from the snapshot:%s", p.c_str(), names.c_str());
            } else {
                r = v->list_dir(p, &items);
            }
            diag_note_file("dir", (label + p).c_str());
            if (r) return r;
            const uint32_t mode = req.read<uint32_t>(0);   // 1 directories, 2 files
            std::vector<fs::DirItem> keep;
            for (const fs::DirItem& it : items)
                if ((it.is_dir && (mode & 1)) || (!it.is_dir && (mode & 2))) keep.push_back(it);
            rsp.put_service(make_dir(std::move(keep)));
            return 0;
        });
        s.on(10, "Commit", [v, label, ov](Incoming&, Outgoing&) -> uint32_t {
            const uint32_t r = v->commit();
            if (ov && ov->snapshot())
                NXLOG_I("fs.snap", "Commit %s -> 0x%x (kept folders only; %llu mutations dropped so far)", label.c_str(), r,
                        static_cast<unsigned long long>(ov->dropped_count()));
            trace(ov, label, "Commit", "", r);
            return r;
        });
        s.on(11, "GetFreeSpaceSize", [v](Incoming& req, Outgoing& rsp) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            const uint64_t cap = v->capacity();
            const uint64_t used = v->used_bytes();
            rsp.put<int64_t>(cap ? static_cast<int64_t>(cap > used ? cap - used : 0) : (int64_t{1} << 40));
            return 0;
        });
        s.on(12, "GetTotalSpaceSize", [v](Incoming& req, Outgoing& rsp) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            rsp.put<int64_t>(v->capacity() ? static_cast<int64_t>(v->capacity()) : (int64_t{1} << 40));
            return 0;
        });
        s.on(13, "CleanDirectoryRecursively", [v](Incoming& req, Outgoing&) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            return v->clean_dir_recursive(p);
        });
        s.on(14, "GetFileTimeStampRaw", [v, ov](Incoming& req, Outgoing& rsp) -> uint32_t {
            PATH_OR_FAIL(p, 0);
            fs::FileTimes t;
            uint32_t r = 0;
            if (snap(ov, p)) {
                if (!ov->image_file(p)) return fs::rc::kPathNotFound;
                t = ov->image_times();
            } else {
                r = v->file_times(p, &t);
            }
            if (r) return r;
            rsp.put<int64_t>(t.created);
            rsp.put<int64_t>(t.modified);
            rsp.put<int64_t>(t.accessed);
            rsp.put<uint64_t>(t.valid ? 1 : 0);   // is_valid + padding
            return 0;
        });
        s.on(15, "QueryEntry", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
        s.on(16, "GetFileSystemAttribute", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.bytes.insert(rsp.bytes.end(), 0xC0, uint8_t{0});
            return 0;
        });
    });
}

std::shared_ptr<Service> make_storage_rom(std::shared_ptr<fs::RomfsImage> img) {
    return make_iface("nn::fssrv::sf::IStorage", [img](Service& s) {
        s.on(0, "Read", [img](Incoming& req, Outgoing&) -> uint32_t {
            const int64_t off = req.read<int64_t>(0);
            const int64_t size = req.read<int64_t>(8);
            if (off < 0 || size < 0) return fs::rc::kOutOfRange;
            if (size == 0) return 0;
            const ipc::GuestBuffer out = req.output(0);
            if (!out.addr || out.size < static_cast<uint64_t>(size)) return fs::rc::kInvalidArgument;
            if (static_cast<uint64_t>(off) + static_cast<uint64_t>(size) > img->size()) return fs::rc::kOutOfRange;
            return img->read(static_cast<uint64_t>(off), reinterpret_cast<void*>(static_cast<uintptr_t>(out.addr)), static_cast<uint64_t>(size)) ? 0 : fs::rc::kGenericFailure;
        });
        s.on(1, "Write", [](Incoming&, Outgoing&) -> uint32_t { return kUnsupportedWrite; });
        s.on(2, "Flush", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
        s.on(3, "SetSize", [](Incoming&, Outgoing&) -> uint32_t { return kUnsupportedWrite; });
        s.on(4, "GetSize", [img](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<int64_t>(static_cast<int64_t>(img->size()));
            return 0;
        });
        s.on(5, "OperateRange", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.bytes.insert(rsp.bytes.end(), 0x40, uint8_t{0});
            return 0;
        });
    });
}

// The RomFS image the game reads: [fs] romfs over [fs] romfs_base, under [fs] romfs_mod.
std::shared_ptr<fs::RomfsImage> rom_image() {
    std::lock_guard<std::mutex> lk(st().mu);
    if (st().rom) return st().rom;
    if (st().rom_failed) return nullptr;
    auto img = std::make_shared<fs::RomfsImage>();
    std::string err;
    const std::string dir = romfs_dir();
    const std::string base = romfs_base_dir();
    const std::string mod = romfs_mod_dir();
    if (!img->build(dir, &err, base, mod)) {
        NXLOG_E("fs", "RomFS folder '%s'%s%s%s%s cannot be served: %s (set [fs] romfs)", dir.c_str(), base.empty() ? "" : " over ", base.c_str(),
                mod.empty() ? "" : " with mod ", mod.c_str(), err.c_str());
        st().rom_failed = true;
        st().rom_error = err;
        return nullptr;
    }
    const fs::RomfsImage::Stats s = img->stats();
    NXLOG_I("fs", "RomFS image from %s: %u files, %u directories, %llu bytes of data, image size %llu", dir.c_str(), s.files, s.dirs,
            static_cast<unsigned long long>(s.data_bytes), static_cast<unsigned long long>(img->size()));
    if (!base.empty())
        NXLOG_I("fs", "RomFS: %u of the %u files come from the base game's RomFS %s ([fs] romfs_base)", s.base_files, s.files, base.c_str());
    if (!mod.empty()) {
        NXLOG_I("fs", "RomFS: %u of the %u files come from the mod folder %s ([fs] romfs_mod), %u of them replace a game file", s.mod_files, s.files,
                mod.c_str(), s.mod_replaced);
        if (s.mod_files > 0 && s.mod_replaced == 0)
            NXLOG_W("fs", "none of the %u files in the mod folder replaces a game file. The mod folder must hold the same files and folders as the game's "
                          "RomFS (for example LD_C0_R.BIN at its top level), not the folder around it. Check the folder set as Replacement game files.",
                    s.mod_files);
    }
    st().rom = img;
    return img;
}

// The RomFS image of an installed add-on ([fs] aoc_dir, add_on_contents()), built on first use. Null for an id that is not installed.
std::shared_ptr<fs::RomfsImage> aoc_image(uint64_t id) {
    const auto& list = add_on_contents();
    const auto it = std::find_if(list.begin(), list.end(), [id](const AddOnContent& a) { return a.id == id; });
    if (it == list.end()) return nullptr;
    std::lock_guard<std::mutex> lk(st().mu);
    if (const auto c = st().aoc.find(id); c != st().aoc.end()) return c->second;
    auto img = std::make_shared<fs::RomfsImage>();
    std::string err;
    if (!img->build(it->romfs, &err)) {
        NXLOG_E("aoc", "add-on 0x%016llX: RomFS folder '%s' cannot be served: %s", static_cast<unsigned long long>(id), it->romfs.c_str(), err.c_str());
        img = nullptr;
    } else {
        const fs::RomfsImage::Stats s = img->stats();
        NXLOG_I("aoc", "add-on 0x%016llX: RomFS image from %s: %u files, %llu bytes of data", static_cast<unsigned long long>(id),
                it->romfs.c_str(), s.files, static_cast<unsigned long long>(s.data_bytes));
    }
    st().aoc[id] = img;
    return img;
}

std::shared_ptr<Service> make_event_notifier() {
    auto ev = std::make_shared<ServiceEvent>(false);
    return make_iface("nn::fssrv::sf::IEventNotifier", [ev](Service& s) {
        s.on(0, "GetEventHandle", [ev](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.copied.push_back(ev->new_handle());
            return 0;
        });
    });
}

std::shared_ptr<Service> make_device_operator() {
    return make_iface("nn::fssrv::sf::IDeviceOperator", [](Service& s) {
        s.on(0, "IsSdCardInserted", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
        s.on(200, "IsGameCardInserted", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
    });
}

std::shared_ptr<Service> make_multi_commit() {
    auto list = std::make_shared<std::vector<std::shared_ptr<Service>>>();
    return make_iface("nn::fssrv::sf::IMultiCommitManager", [list](Service& s) {
        s.on(1, "Add", [list](Incoming& req, Outgoing&) -> uint32_t {
            if (!req.services.empty() && req.services[0]) list->push_back(req.services[0]);
            return 0;
        });
        s.on(2, "Commit", [list](Incoming&, Outgoing&) -> uint32_t {
            // The file systems were added as objects; each one commits through its own Commit command.
            for (auto& fsys : *list) {
                ipc::Incoming r;
                r.number = 10;
                ipc::Outgoing rr;
                const uint32_t res = fsys->respond(r, rr);
                if (res) return res;
            }
            return 0;
        });
    });
}

// SaveDataInfo (0x60 bytes): Switchbrew "Filesystem services".
void fill_info(uint8_t* e, const std::string& key) {
    std::memset(e, 0, 0x60);
    const SaveMeta m = read_meta(key);
    uint8_t attr[0x40] = {};
    for (size_t i = 0; i < 0x40 && i * 2 + 1 < m.attr_hex.size(); ++i) attr[i] = static_cast<uint8_t>(std::strtoul(m.attr_hex.substr(i * 2, 2).c_str(), nullptr, 16));
    const uint64_t id = save_id_of(key);
    std::memcpy(e, &id, 8);
    e[8] = 1;            // SaveDataSpaceId::User
    e[9] = attr[32];     // type
    std::memcpy(e + 0x10, attr + 8, 16);   // user id
    std::memcpy(e + 0x20, attr + 24, 8);   // system save data id
    std::memcpy(e + 0x28, attr, 8);        // application id
    std::memcpy(e + 0x30, &m.size, 8);
    std::memcpy(e + 0x38, attr + 34, 2);   // index
    e[0x3A] = attr[33];                    // rank
}

void collect_saves(std::vector<std::string>* keys) {
    std::error_code ec;
    const stdfs::path base = stdfs::u8path(save_dir());
    for (stdfs::recursive_directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".meta") continue;
        const auto u8rel = it->path().lexically_relative(base).generic_u8string();
        std::string rel(u8rel.begin(), u8rel.end());
        rel.resize(rel.size() - 5);
        keys->push_back(rel);
    }
    std::sort(keys->begin(), keys->end());
}

std::shared_ptr<Service> make_info_reader() {
    auto keys = std::make_shared<std::vector<std::string>>();
    collect_saves(keys.get());
    {
        std::lock_guard<std::mutex> lk(st().mu);
        for (const std::string& k : *keys) st().ids[save_id_of(k)] = k;
    }
    auto pos = std::make_shared<size_t>(0);
    return make_iface("nn::fssrv::sf::ISaveDataInfoReader", [keys, pos](Service& s) {
        s.on(0, "ReadSaveDataInfo", [keys, pos](Incoming& req, Outgoing& rsp) -> uint32_t {
            const ipc::GuestBuffer out = req.output(0);
            const size_t cap = static_cast<size_t>(out.size / 0x60);
            size_t n = 0;
            while (n < cap && *pos < keys->size()) fill_info(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(out.addr)) + 0x60 * n++, (*keys)[(*pos)++]);
            rsp.put<int64_t>(static_cast<int64_t>(n));
            return 0;
        });
    });
}

// ---- fsp-srv ----------------------------------------------------------------------------------------------------------------------

// The common tail of the save data opens: space id 1 (User) and 100/0 (system) are served; the SD card spaces are absent.
uint32_t open_save(uint8_t space, const SaveAttr& a, bool read_only, std::shared_ptr<Service>* out) {
    if (space == 2 || space == 4) return fs::rc::kPortSdCardNoDevice;
    const std::string key = save_key(a);
    // The running title's device save data (type 3) exists before it starts on the console: the system creates it at launch from
    // control.nacp's DeviceSaveDataSize (Ryujinx: EnsureApplicationSaveData when the application is loaded). Here it is made on the
    // first open, when the title profile gives a device save size.
    const TitleProfile& p = profile();
    if (a.type == 3 && a.application_id == p.program_id && p.device_save_size > 0 && !save_exists(key)) {
        SaveAttr d;
        d.application_id = p.program_id;
        d.type = 3;
        std::memcpy(d.raw, &d.application_id, 8);
        d.raw[32] = 3;
        create_save(d, static_cast<int64_t>(p.device_save_size), static_cast<int64_t>(p.device_save_journal), p.save_data_owner_id);
    }
    // Likewise the account save data of the user the title starts with (the console's launch path ensures it for the preselected
    // user; Ryujinx EnsureApplicationSaveData with the current profile): some titles mount it without EnsureSaveData first
    // (Mario Kart World: nn::fs::MountSaveData(name, uid) right at boot, and a failure aborts).
    if (a.type == 1 && (a.application_id == p.program_id || a.application_id == 0) && p.account_save_size > 0 && !save_exists(key)) {
        uint64_t hi = 0, lo = 0;
        std::memcpy(&hi, a.uid, 8);
        std::memcpy(&lo, a.uid + 8, 8);
        if (hi == p.user_uid_hi && lo == p.user_uid_lo) {
            NXLOG_I("fs", "OpenSaveDataFileSystem %s: creating the account save data of the starting user", key.c_str());
            fsapi::ensure_account_save(hi, lo, nullptr);
        }
    }
    if (!save_exists(key)) {
        NXLOG_I("fs", "OpenSaveDataFileSystem %s: no such save data", key.c_str());
        return fs::rc::kTargetNotFound;
    }
    auto v = open_save_volume(key, read_only);
    if (!v) return fs::rc::kGenericFailure;
    diag_note_file("save", key.c_str());
    fs::note_copied_save_files(*v, "save:" + key);
    *out = make_filesystem(v, "save:" + key, fs::SaveOverlay::for_save(key));
    return 0;
}

std::shared_ptr<Service> make_fsp() {
    auto s = std::make_shared<Service>("fsp-srv");
    s->on(1, "SetCurrentProcess", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(2, "OpenDataFileSystemByCurrentProcess", [](Incoming&, Outgoing& rsp) -> uint32_t {
        // a .nup, and a RomFS layered with the base game or a mod, are served as the RomFS image (OpenDataStorage) only
        if (nup::is_nup(romfs_dir()) || !romfs_base_dir().empty() || !romfs_mod_dir().empty()) return fs::rc::kTargetNotFound;
        auto v = std::make_shared<Volume>(romfs_dir(), false, true, 0);
        if (!v->ok()) return fs::rc::kTargetNotFound;
        rsp.put_service(make_filesystem(v, "rom:"));
        return 0;
    });
    s->on(8, "OpenFileSystemWithId", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    s->on(9, "OpenDataFileSystemByProgramId", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    s->on(11, "OpenBisFileSystem", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    s->on(18, "OpenSdCardFileSystem", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kPortSdCardNoDevice; });
    s->on(19, "FormatSdCardFileSystem", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kPortSdCardNoDevice; });
    s->on(22, "CreateSaveDataFileSystem", [](Incoming& req, Outgoing&) -> uint32_t {
        if (req.args.size() < 0x90) return fs::rc::kInvalidArgument;
        const SaveAttr a = parse_attr(req.args.data());
        const int64_t size = req.read<int64_t>(0x40), journal = req.read<int64_t>(0x48);
        const uint64_t owner = req.read<uint64_t>(0x58);
        return create_save(a, size, journal, owner);
    });
    s->on(23, "CreateSaveDataFileSystemBySystemSaveDataId", [](Incoming& req, Outgoing&) -> uint32_t {
        if (req.args.size() < 0x80) return fs::rc::kInvalidArgument;
        const SaveAttr a = parse_attr(req.args.data());
        return create_save(a, req.read<int64_t>(0x40), req.read<int64_t>(0x48), req.read<uint64_t>(0x58));
    });
    s->on(25, "DeleteSaveDataFileSystemBySaveDataSpaceId", [](Incoming& req, Outgoing&) -> uint32_t {
        std::string key;
        {
            std::lock_guard<std::mutex> lk(st().mu);
            auto it = st().ids.find(req.read<uint64_t>(8));
            if (it == st().ids.end()) return fs::rc::kTargetNotFound;
            key = it->second;
            st().saves.erase(key);
        }
        std::error_code ec;
        stdfs::remove_all(root_of(key), ec);
        stdfs::remove(meta_of(key), ec);
        return 0;
    });
    s->on(27, "IsExFatSupported", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put<uint8_t>(0);
        return 0;
    });
    s->on(28, "DeleteSaveDataFileSystemBySaveDataAttribute", [](Incoming& req, Outgoing&) -> uint32_t {
        if (req.args.size() < 0x48) return fs::rc::kInvalidArgument;
        const std::string key = save_key(parse_attr(req.args.data() + 8));
        if (!save_exists(key)) return fs::rc::kTargetNotFound;
        {
            std::lock_guard<std::mutex> lk(st().mu);
            st().saves.erase(key);
        }
        std::error_code ec;
        stdfs::remove_all(root_of(key), ec);
        stdfs::remove(meta_of(key), ec);
        return 0;
    });
    s->on(32, "ExtendSaveDataFileSystem", [](Incoming& req, Outgoing&) -> uint32_t {
        std::string key;
        {
            std::lock_guard<std::mutex> lk(st().mu);
            auto it = st().ids.find(req.read<uint64_t>(8));
            if (it == st().ids.end()) return fs::rc::kTargetNotFound;
            key = it->second;
        }
        SaveMeta m = read_meta(key);
        m.size = std::max<int64_t>(m.size, req.read<int64_t>(16));
        m.journal = std::max<int64_t>(m.journal, req.read<int64_t>(24));
        write_meta(key, m);
        return 0;
    });
    s->on(33, "DeleteCacheStorage", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    s->on(34, "GetCacheStorageSize", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    s->on(51, "OpenSaveDataFileSystem", [](Incoming& req, Outgoing& rsp) -> uint32_t {
        if (req.args.size() < 0x48) return fs::rc::kInvalidArgument;
        std::shared_ptr<Service> fsys;
        const uint32_t r = open_save(req.read<uint8_t>(0), parse_attr(req.args.data() + 8), false, &fsys);
        if (r) return r;
        rsp.put_service(fsys);
        return 0;
    });
    s->on(52, "OpenSaveDataFileSystemBySystemSaveDataId", [](Incoming& req, Outgoing& rsp) -> uint32_t {
        if (req.args.size() < 0x48) return fs::rc::kInvalidArgument;
        std::shared_ptr<Service> fsys;
        const uint32_t r = open_save(req.read<uint8_t>(0), parse_attr(req.args.data() + 8), false, &fsys);
        if (r) return r;
        rsp.put_service(fsys);
        return 0;
    });
    s->on(53, "OpenReadOnlySaveDataFileSystem", [](Incoming& req, Outgoing& rsp) -> uint32_t {
        if (req.args.size() < 0x48) return fs::rc::kInvalidArgument;
        std::shared_ptr<Service> fsys;
        const uint32_t r = open_save(req.read<uint8_t>(0), parse_attr(req.args.data() + 8), true, &fsys);
        if (r) return r;
        rsp.put_service(fsys);
        return 0;
    });
    auto extra = [](Incoming& req, Outgoing&, uint64_t id) -> uint32_t {   // SaveDataExtraData (0x200 bytes) into the output buffer
        std::string key;
        {
            std::lock_guard<std::mutex> lk(st().mu);
            auto it = st().ids.find(id);
            if (it == st().ids.end()) return fs::rc::kTargetNotFound;
            key = it->second;
        }
        const SaveMeta m = read_meta(key);
        uint8_t e[0x200] = {};
        for (size_t i = 0; i < 0x40 && i * 2 + 1 < m.attr_hex.size(); ++i) e[i] = static_cast<uint8_t>(std::strtoul(m.attr_hex.substr(i * 2, 2).c_str(), nullptr, 16));
        std::memcpy(e + 0x40, &m.owner, 8);
        std::memcpy(e + 0x58, &m.size, 8);       // available size
        std::memcpy(e + 0x60, &m.journal, 8);    // journal size
        buf_write(req.output(0), e, sizeof e);
        return 0;
    };
    s->on(57, "ReadSaveDataFileSystemExtraDataBySaveDataSpaceId", [extra](Incoming& req, Outgoing& rsp) -> uint32_t { return extra(req, rsp, req.read<uint64_t>(8)); });
    s->on(58, "ReadSaveDataFileSystemExtraData", [extra](Incoming& req, Outgoing& rsp) -> uint32_t { return extra(req, rsp, req.read<uint64_t>(0)); });
    s->on(59, "WriteSaveDataFileSystemExtraData", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(66, "WriteSaveDataFileSystemExtraData2", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    auto reader = [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put_service(make_info_reader());
        return 0;
    };
    s->on(60, "OpenSaveDataInfoReader", reader);
    s->on(61, "OpenSaveDataInfoReaderBySaveDataSpaceId", reader);
    s->on(62, "OpenSaveDataInfoReaderOnlyCacheStorage", reader);
    s->on(100, "OpenImageDirectoryFileSystem", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    s->on(110, "OpenContentStorageFileSystem", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    auto rom_storage = [](Incoming&, Outgoing& rsp) -> uint32_t {
        auto img = rom_image();
        if (!img) return fs::rc::kTargetNotFound;
        rsp.put_service(make_storage_rom(img));
        return 0;
    };
    s->on(200, "OpenDataStorageByCurrentProcess", rom_storage);
    s->on(201, "OpenDataStorageByProgramId", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    // (u8 storage id, 7 bytes padding, u64 data id): nn::fs::MountAddOnContent opens an add-on's RomFS this way
    s->on(202, "OpenDataStorageByDataId", [](Incoming& req, Outgoing& rsp) -> uint32_t {
        const uint64_t id = req.read<uint64_t>(8);
        auto img = aoc_image(id);
        NXLOG_I("fs", "OpenDataStorageByDataId(storage %u, 0x%016llX): %s", req.read<uint8_t>(0), static_cast<unsigned long long>(id),
                img ? "served from [fs] aoc_dir" : "not installed");
        if (!img) return fs::rc::kTargetNotFound;
        rsp.put_service(make_storage_rom(img));
        return 0;
    });
    s->on(203, "OpenPatchDataStorageByCurrentProcess", [](Incoming&, Outgoing&) -> uint32_t { return fs::rc::kTargetNotFound; });
    s->on(205, "OpenDataStorageWithProgramIndex", rom_storage);
    s->on(400, "OpenDeviceOperator", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put_service(make_device_operator());
        return 0;
    });
    for (uint32_t id : {500u, 501u, 510u}) {
        s->on(id, id == 500 ? "OpenSdCardDetectionEventNotifier" : id == 501 ? "OpenGameCardDetectionEventNotifier" : "OpenSystemDataUpdateEventNotifier",
                   [](Incoming&, Outgoing& rsp) -> uint32_t {
                       rsp.put_service(make_event_notifier());
                       return 0;
                   });
    }
    s->on(511, "NotifySystemDataUpdateEvent", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(600, "SetCurrentPosixTime", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(601, "QuerySaveDataTotalSize", [](Incoming& req, Outgoing& rsp) -> uint32_t {
        rsp.put<int64_t>(req.read<int64_t>(0) + req.read<int64_t>(8));
        return 0;
    });
    s->on(620, "SetSdCardEncryptionSeed", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(630, "SetSdCardAccessibility", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(631, "IsSdCardAccessible", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put<uint8_t>(0);
        return 0;
    });
    s->on(800, "GetAndClearFileSystemProxyErrorInfo", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.bytes.insert(rsp.bytes.end(), 0x80, uint8_t{0});
        return 0;
    });
    s->on(1001, "SetSaveDataSize", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(1003, "DisableAutoSaveDataCreation", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(1004, "SetGlobalAccessLogMode", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(1005, "GetGlobalAccessLogMode", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put<uint32_t>(0);
        return 0;
    });
    s->on(1006, "OutputAccessLogToSdCard", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(1009, "GetAndClearMemoryReportInfo", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.bytes.insert(rsp.bytes.end(), 0x80, uint8_t{0});
        return 0;
    });
    s->on(1011, "GetProgramIndexForAccessLog", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put<uint32_t>(0);
        rsp.put<uint32_t>(0);
        return 0;
    });
    s->on(1012, "GetFsStackUsage", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put<uint32_t>(0);
        return 0;
    });
    s->on(1013, "UnsetSaveDataRootPath", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(1016, "FlushAccessLogOnSdCard", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(1017, "OutputApplicationInfoAccessLog", [](Incoming&, Outgoing&) -> uint32_t { return 0; });
    s->on(1200, "OpenMultiCommitManager", [](Incoming&, Outgoing& rsp) -> uint32_t {
        rsp.put_service(make_multi_commit());
        return 0;
    });
    return s;
}

}  // namespace

void register_fs() {
    add("fsp-srv", [] { return make_fsp(); });
    NXLOG_I("fs", "fsp-srv: RomFS from '%s', save data in '%s'", romfs_dir().c_str(), save_dir().c_str());
}

void fs_reset() {
    std::lock_guard<std::mutex> lk(st().mu);
    st().rom.reset();
    st().rom_failed = false;
    st().rom_error.clear();
    st().saves.clear();
    st().ids.clear();
}

RomfsSummary romfs_summary() {
    RomfsSummary r;
    const std::shared_ptr<fs::RomfsImage> img = rom_image();
    if (!img) {
        std::lock_guard<std::mutex> lk(st().mu);
        r.error = st().rom_error.empty() ? "the RomFS folder cannot be served" : st().rom_error;
        return r;
    }
    const fs::RomfsImage::Stats s = img->stats();
    r.ok = true;
    r.files = s.files;
    r.dirs = s.dirs;
    r.bytes = s.data_bytes;
    r.base_files = s.base_files;
    return r;
}

namespace fsapi {

void set_save_commit_hold(bool (*fn)(const std::string& root, const std::string& rel)) { fs::Volume::set_commit_hold(fn); }

uint32_t ensure_account_save(uint64_t uid_hi, uint64_t uid_lo, bool* created) {
    if (created) *created = false;
    SaveAttr a;
    a.application_id = profile().program_id;
    std::memcpy(a.uid, &uid_hi, 8);
    std::memcpy(a.uid + 8, &uid_lo, 8);
    a.type = 1;
    std::memcpy(a.raw, &a.application_id, 8);
    std::memcpy(a.raw + 8, a.uid, 16);
    a.raw[32] = 1;
    const TitleProfile& p = profile();
    const uint32_t r = create_save(a, static_cast<int64_t>(p.account_save_size), static_cast<int64_t>(p.account_save_journal), p.save_data_owner_id);
    if (r == fs::rc::kPathAlreadyExists) return 0;
    if (r == 0 && created) *created = true;
    return r;
}

uint32_t account_save_size(uint64_t uid_hi, uint64_t uid_lo, int64_t* size, int64_t* journal) {
    SaveAttr a;
    std::memcpy(a.uid, &uid_hi, 8);
    std::memcpy(a.uid + 8, &uid_lo, 8);
    a.type = 1;
    a.application_id = profile().program_id;
    const std::string key = save_key(a);
    if (!save_exists(key)) return fs::rc::kTargetNotFound;
    const SaveMeta m = read_meta(key);
    if (size) *size = m.size;
    if (journal) *journal = m.journal;
    return 0;
}

}  // namespace fsapi

}  // namespace nxrt::services
