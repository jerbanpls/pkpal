// SPDX-License-Identifier: GPL-3.0-or-later
// Test switches on a save data volume (fsp-srv, fs.cpp), off unless configured. Both are generic: no title, folder or file name is
// known here; the folders to keep and the snapshot come from the config.
//   * [fs] save_trace = true: every mutation of a save volume is logged (create, delete, rename, open for writing with the writes'
//     count, bytes and end offset at close, set size, commit), and every open for reading with its size. Tag "fs.trace".
//   * [fs] save_snapshot = <folder>: a "client with no save". The folder's files (read once into memory at the first mount) stand for
//     the volume's files: reads, listings, entry types and time stamps of those paths are answered from memory. Paths under a folder
//     named in [fs] save_snapshot_keep (comma list, e.g. "/A,/B") go to the disk volume as usual. Every other mutation (create,
//     delete, rename, write, set size) is dropped and logged, answering success; a file opened for writing gets a private copy that
//     is thrown away at close. Other disk paths are hidden (not found). [fs] save_snapshot_key (default "account/") picks the saves it
//     applies to by the start of their key (fs.cpp save_key). Tag "fs.snap".
//   * fsapi::set_save_image_provider (nxrt/services_api.h): the same as save_snapshot, with the files handed over in memory by a game
//     module (a client whose world comes from a server) instead of read from a folder; its keep list adds to save_snapshot_keep.
//   * fsapi::set_save_write_tap: every write to a disk file of a save volume is shown to the tap first (a server capturing its own save).
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "fs_volume.h"

namespace nxrt::services::fs {

class SaveOverlay {
public:
    // The overlay for the save `key`, or null when no switch (trace, snapshot or image, write tap) is on for it. One object per key for
    // the whole process.
    static std::shared_ptr<SaveOverlay> for_save(const std::string& key);

    bool tracing() const { return trace_; }
    bool snapshot() const { return snap_.load(std::memory_order_acquire); }
    const std::string& key() const { return key_; }

    // Routing (snapshot mode): kept = goes to the disk volume; image = served from memory.
    bool kept(const std::string& path) const;
    bool image_file(const std::string& path, int64_t* size = nullptr) const;
    bool image_dir(const std::string& path) const;

    uint32_t open_image(const std::string& path, uint32_t mode, std::shared_ptr<VFile>* out);   // reads; writes go to a dropped copy
    std::shared_ptr<VFile> dropped_writer(const std::string& path, uint32_t mode);               // a path not in the image, not kept
    void list_image(const std::string& path, std::vector<DirItem>* out) const;                  // the image's children of `path`
    FileTimes image_times() const;
    void drop(const char* op, const std::string& path, const char* more = "");                 // log a dropped mutation
    // A disk file of this save: wrapped for the write tap (opened for writing) and the trace, when they are on.
    std::shared_ptr<VFile> traced(std::shared_ptr<VFile> f, const std::string& path, uint32_t mode, const char* where);
    uint64_t dropped_count() const;
    // Snapshot mode off for good: from now on every path of this save goes to the disk volume (fsapi::release_save_images). The image
    // stays in memory (a read that already chose it may still be using it).
    void release();
    // release() on every overlay in snapshot mode; returns how many.
    static int release_all();
    // Adds or replaces image files ("/DIR/FILE" -> bytes) of an overlay still in snapshot mode (fsapi::update_save_images).
    void update_files(const std::vector<std::pair<std::string, std::shared_ptr<const std::vector<uint8_t>>>>& files);
    // update_files() on every overlay in snapshot mode; returns how many.
    static int update_all(const std::vector<std::pair<std::string, std::shared_ptr<const std::vector<uint8_t>>>>& files);

    SaveOverlay(std::string key, bool snap);

private:
    void load_image();
    void load_provided();
    std::string key_;
    bool trace_ = false;
    std::atomic<bool> snap_{false};
    std::vector<std::string> keep_;
    // files_ and dirs_ change after the mount only through update_files (files_mu_); readers take it too
    mutable std::mutex files_mu_;
    std::map<std::string, std::shared_ptr<const std::vector<uint8_t>>> files_;   // "/DIR/FILE" -> bytes
    std::set<std::string> dirs_;                                                  // "/DIR" (and parents)
    int64_t loaded_at_ = 0;
    mutable std::mutex mu_;
    uint64_t dropped_ = 0;
};

}  // namespace nxrt::services::fs
