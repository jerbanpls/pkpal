// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: the join snapshot's body (pkp_world_proto.h). zlib through miniz (third_party/miniz), level 1: the save files
// are packed by the game already, so a higher level buys little and costs time on the server.
#include "world/proto/pkp_world_proto.h"

#include <chrono>

#include "miniz.h"

namespace nxrt::games::pkp::world::proto {
namespace {

constexpr uint8_t kStored = 0, kZlib = 1;
constexpr size_t kMaxFiles = 32;
constexpr uint32_t kMaxFile = 256u << 20;

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

std::vector<uint8_t> encode(const Snapshot& s, SnapshotSizes* sz) {
    const auto t0 = std::chrono::steady_clock::now();
    Writer w;
    w.u32(s.id).u32(s.tick).u8(static_cast<uint8_t>(s.files.size()));
    size_t raw = 0;
    for (const SnapshotFile& f : s.files) {
        raw += f.bytes.size();
        std::vector<uint8_t> z(mz_compressBound(static_cast<mz_ulong>(f.bytes.size())));
        mz_ulong zn = static_cast<mz_ulong>(z.size());
        const bool packed = !f.bytes.empty() &&
                            mz_compress2(z.data(), &zn, f.bytes.data(), static_cast<mz_ulong>(f.bytes.size()), 1) == MZ_OK && zn < f.bytes.size();
        const uint8_t* body = packed ? z.data() : f.bytes.data();
        const size_t n = packed ? static_cast<size_t>(zn) : f.bytes.size();
        w.str(f.path).u8(packed ? kZlib : kStored).u32(static_cast<uint32_t>(f.bytes.size())).u32(static_cast<uint32_t>(n));
        w.b.insert(w.b.end(), body, body + n);
    }
    if (sz) {
        sz->raw = raw;
        sz->packed = w.b.size();
        sz->ms = ms_since(t0);
    }
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Snapshot* s, SnapshotSizes* sz, std::string* why) {
    const auto t0 = std::chrono::steady_clock::now();
    Reader r(body, n);
    s->id = r.u32();
    s->tick = r.u32();
    const size_t count = r.u8();
    if (!r.ok || count > kMaxFiles) {
        *why = "a snapshot head that does not parse";
        return false;
    }
    s->files.clear();
    size_t raw = 0;
    for (size_t i = 0; i < count; ++i) {
        SnapshotFile f;
        f.path = r.str();
        const uint8_t method = r.u8();
        const uint32_t size = r.u32(), stored = r.u32();
        if (!r.ok || size > kMaxFile || !r.need(stored)) {
            *why = "file " + std::to_string(i) + " of the snapshot is cut short";
            return false;
        }
        const uint8_t* p = body + r.o;
        r.o += stored;
        if (method == kStored) {
            if (stored != size) {
                *why = f.path + ": stored size " + std::to_string(stored) + " is not its size " + std::to_string(size);
                return false;
            }
            f.bytes.assign(p, p + stored);
        } else if (method == kZlib) {
            f.bytes.resize(size);
            mz_ulong out = size;
            const int rc = mz_uncompress(f.bytes.data(), &out, p, stored);
            if (rc != MZ_OK || out != size) {
                *why = f.path + ": inflate failed (" + std::to_string(rc) + ", " + std::to_string(out) + " of " + std::to_string(size) + " bytes)";
                return false;
            }
        } else {
            *why = f.path + ": unknown packing " + std::to_string(method);
            return false;
        }
        raw += f.bytes.size();
        s->files.push_back(std::move(f));
    }
    if (!r.done()) {
        *why = std::to_string(n - r.o) + " bytes after the last file";
        return false;
    }
    if (sz) {
        sz->raw = raw;
        sz->packed = n;
        sz->ms = ms_since(t0);
    }
    return true;
}

}  // namespace nxrt::games::pkp::world::proto
