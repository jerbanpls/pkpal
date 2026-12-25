// SPDX-License-Identifier: GPL-3.0-or-later
// Writing a settings file whole: the bytes go to <path>.tmp first, which is then renamed over the file, so a crash or a full disk never
// leaves half a file behind. The data is on the disk before the rename: a power cut keeps the old file or the new one, never an empty one.
// The folder is created when missing. Used for controls.ini (play_config_io.cpp) and the ini editor
// (nxrt/ini_edit.h).
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace nxrt {

// false with a message in *err (when given) if the folder, the temp file or the rename failed; the temp file is removed then.
bool write_file_atomic(const std::string& path, std::string_view data, std::string* err);

// The file as it is now, for an edit that writes it back. A missing file is the empty text; one that is there and cannot be read whole is
// false with a message in *err (when given): writing it back would lose what it holds.
bool read_file_for_edit(const std::string& path, std::string* text, std::string* err);

// Puts a closed file's data on the disk. 0 when it is there, or when the file system has no flush; else the host's error.
uint32_t flush_file(const std::filesystem::path& file);

}  // namespace nxrt
