// SPDX-License-Identifier: GPL-3.0-or-later
// write_file_atomic (nxrt/file_write.h).
#include "nxrt/file_write.h"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace nxrt {

uint32_t flush_file(const std::filesystem::path& file) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    const DWORD e = FlushFileBuffers(h) ? 0 : GetLastError();
    CloseHandle(h);
    return e == ERROR_INVALID_FUNCTION || e == ERROR_NOT_SUPPORTED || e == ERROR_INVALID_PARAMETER ? 0 : e;   // no flush here (fs_volume.cpp)
}

bool read_file_for_edit(const std::string& path, std::string* text, std::string* err) {
    text->clear();
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(path), ec) && !ec) return true;
    std::FILE* f = ec ? nullptr : std::fopen(path.c_str(), "rb");
    bool ok = f != nullptr;
    if (f) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text->append(buf, n);
        ok = !std::ferror(f);
        std::fclose(f);
    }
    if (!ok && err) *err = "cannot read " + path;
    return ok;
}

bool write_file_atomic(const std::string& path, std::string_view data, std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path target(path);
    if (fs::is_symlink(target, ec))   // a settings file kept elsewhere: the file it leads to is replaced, not the link
        if (const fs::path real = fs::canonical(target, ec); !ec) target = real;
    if (target.has_parent_path()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            if (err) *err = "cannot create folder for " + path + ": " + ec.message();
            return false;
        }
    }
    const std::string tmp = target.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (err) *err = "cannot write " + tmp;
            return false;
        }
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out) {
            if (err) *err = "cannot write " + tmp;
            out.close();
            fs::remove(tmp, ec);
            return false;
        }
    }
    if (const uint32_t e = flush_file(fs::path(tmp))) {
        if (err) *err = "cannot write " + tmp + " to the disk (host error " + std::to_string(e) + ")";
        fs::remove(tmp, ec);
        return false;
    }
    fs::rename(tmp, target, ec);   // replaces an existing file on Windows
#if defined(_WIN32)
    // Another program (a virus scanner, a sync client) has the file open for a moment.
    for (int left = 10; left && (ec.value() == ERROR_ACCESS_DENIED || ec.value() == ERROR_SHARING_VIOLATION); --left) {
        Sleep(20);
        fs::rename(tmp, target, ec);
    }
#endif
    if (ec) {
        std::error_code rm_ec;
        fs::remove(tmp, rm_ec);
        if (err) *err = "cannot replace " + path + ": " + ec.message();
        return false;
    }
    return true;
}

}  // namespace nxrt
