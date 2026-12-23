// SPDX-License-Identifier: GPL-3.0-or-later
// nxrt/build_id.h: the identity of the binary this code is linked into, read from the loaded image's own headers.
#include "nxrt/build_id.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "nxrt/log.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#endif

namespace nxrt {
namespace {

std::string hex(const uint8_t* p, size_t n) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof b, "%02x", p[i]);
        s += b;
    }
    return s;
}

#if defined(_WIN32)
std::string read_id() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&runtime_build_id), &mod) || !mod)
        return {};
    const auto* base = reinterpret_cast<const uint8_t*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return {};
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return {};
    // CodeView RSDS record: "RSDS", GUID (16), age (4), PDB path. The GUID is new at every link (with /Brepro: a hash of the image).
    const IMAGE_DATA_DIRECTORY& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (dd.VirtualAddress && dd.Size >= sizeof(IMAGE_DEBUG_DIRECTORY)) {
        const auto* dir = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + dd.VirtualAddress);
        for (size_t i = 0; i < dd.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i) {
            if (dir[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || dir[i].SizeOfData < 24 || !dir[i].AddressOfRawData) continue;
            const uint8_t* cv = base + dir[i].AddressOfRawData;
            if (std::memcmp(cv, "RSDS", 4) == 0) return "pe-" + hex(cv + 4, 20);
        }
    }
    uint8_t v[8];
    const uint32_t ts = nt->FileHeader.TimeDateStamp, size = nt->OptionalHeader.SizeOfImage;
    std::memcpy(v, &ts, 4);
    std::memcpy(v + 4, &size, 4);
    return "pe-" + hex(v, 8);
}
#elif defined(__linux__)
struct Find {
    uintptr_t base = 0;
    std::string id;
};

std::string read_id() {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&runtime_build_id), &info) || !info.dli_fbase) return {};
    Find f;
    f.base = reinterpret_cast<uintptr_t>(info.dli_fbase);
    dl_iterate_phdr(
        [](dl_phdr_info* pi, size_t, void* arg) -> int {
            Find* fd = static_cast<Find*>(arg);
            // dli_fbase is the lowest mapped address; dlpi_addr is the load bias. Match the object whose first PT_LOAD starts there.
            bool mine = false;
            for (int i = 0; i < pi->dlpi_phnum && !mine; ++i)
                if (pi->dlpi_phdr[i].p_type == PT_LOAD && pi->dlpi_addr + pi->dlpi_phdr[i].p_vaddr == fd->base) mine = true;
            if (!mine) return 0;
            for (int i = 0; i < pi->dlpi_phnum; ++i) {
                const ElfW(Phdr)& ph = pi->dlpi_phdr[i];
                if (ph.p_type != PT_NOTE) continue;
                const auto* p = reinterpret_cast<const uint8_t*>(pi->dlpi_addr + ph.p_vaddr);
                size_t off = 0;
                while (off + sizeof(ElfW(Nhdr)) <= ph.p_memsz) {
                    const auto* nh = reinterpret_cast<const ElfW(Nhdr)*>(p + off);
                    const size_t name_at = off + sizeof(ElfW(Nhdr));
                    const size_t desc_at = name_at + ((nh->n_namesz + 3) & ~size_t{3});
                    if (desc_at + nh->n_descsz > ph.p_memsz) break;
                    if (nh->n_type == NT_GNU_BUILD_ID && nh->n_namesz == 4 && std::memcmp(p + name_at, "GNU", 4) == 0) {
                        fd->id = "elf-" + hex(p + desc_at, nh->n_descsz);
                        return 1;
                    }
                    off = desc_at + ((nh->n_descsz + 3) & ~size_t{3});
                }
            }
            return 1;
        },
        &f);
    return f.id;
}
#else
std::string read_id() { return {}; }
#endif

}  // namespace

const std::string& runtime_build_id() {
    static const std::string id = [] {
        std::string s = read_id();
        if (s.empty()) {
            NXLOG_W("build", "build id: this binary carries none (no CodeView record / GNU build-id); peers compare \"unknown\"");
            s = "unknown";
        }
        return s;
    }();
    return id;
}

}  // namespace nxrt
