// SPDX-License-Identifier: GPL-3.0-or-later
// Reader for .nup game packages (https://github.com/a55uka/nup, SPEC.md format 1): one file holding a title's ExeFS and RomFS trees.
// The game is served straight from it: RomFS reads and ExeFS module loads become positioned reads of the package file, so nothing is
// unpacked. Only stored (codec 0, "raw") files can be served that way; a zstd file is one frame for the whole file, with no random
// access into it. A package with compressed files is refused, unless the caller takes them as `packed` entries: the RomFS layering
// (fs_romfs) serves a package as [fs] romfs_base under a folder that holds the unpacked copies of its compressed files.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nxrt::nup {

struct File {
    std::string path;           // inside its subtree, '/'-separated, no leading slash ("data/a.bin")
    uint64_t size = 0;
    uint64_t offset = 0;        // absolute offset of the data in the package file
    bool packed = false;        // compressed in the package: `size` is its unpacked size, `offset` cannot be read in place
};

struct Content {
    uint32_t version = 0;       // of the package used (0 = base game)
    std::vector<File> exefs;    // empty when the package has no ExeFS
    std::vector<File> romfs;    // empty when the package has no RomFS
};

// True when `path` names a regular file whose first bytes are the .nup magic.
bool is_nup(const std::string& path);

// Reads the table of contents and lists the ExeFS and RomFS of the package to run: the highest update, else the base game (add-ons
// are ignored). False with *err set when the file is not a valid package, or holds a compressed file and `allow_packed` is false
// (with it, compressed files are listed with `packed` set).
bool open(const std::string& path, Content& out, std::string* err = nullptr, bool allow_packed = false);

// Reads a whole file of the package (an ExeFS module). Refuses a packed one. The ExeFS of a package with compressed files is
// therefore served only from an unpacked folder ([fs] exefs); open() without allow_packed refuses such a package.
bool read_file(const std::string& path, const File& f, std::vector<uint8_t>& out, std::string* err = nullptr);

}  // namespace nxrt::nup
