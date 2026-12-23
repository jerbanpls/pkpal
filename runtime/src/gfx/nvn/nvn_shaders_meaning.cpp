// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// What the bindings of a translated shader stand for in the game's graphics interface: from the variables' names, from the translator's
// record (the resources column of results.tsv) and from the Switch 2 compute table.
#include "nvn_shaders_parse.h"

#include <algorithm>
#include <charconv>
#include <climits>

#include "nvn_driver_bank.h"

namespace nxrt::nvn::be {

namespace {
constexpr int kTextureBank = 2;    // the default texture bank
constexpr int kFirstUniform = 3;   // uniform block n is constant bank 3 + n

bool take(std::string_view& s, std::string_view head) {
    if (!s.starts_with(head)) return false;
    s.remove_prefix(head.size());
    return true;
}

// Digits only, 0 to 0x7FFFFFFF.
bool take_number(std::string_view& s, int& v, int base = 10) {
    uint32_t n = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n, base);
    if (ec != std::errc() || n > INT_MAX) return false;
    s.remove_prefix(static_cast<size_t>(end - s.data()));
    v = static_cast<int>(n);
    return true;
}

// The translator numbers its bindings per stage in this order.
uint32_t stage_slot(StageKind stage) {
    switch (stage) {
        case StageKind::Fragment: return 1;
        case StageKind::Geometry: return 2;
        case StageKind::TessControl: return 3;
        case StageKind::TessEval: return 4;
        default: return 0;
    }
}

void set_uniform_bank(ResourceOrigin& m, int bank) {
    m.bank = bank;
    if (bank == 0) m.kind = OriginKind::DriverBank;
    else if (bank == 1) m.kind = OriginKind::OwnConstants;
    else if (bank >= kFirstUniform) m.kind = OriginKind::UniformBlock, m.index = bank - kFirstUniform;
}

// The handle of a texture or image is word `word` of constant bank `bank`; -1: of the default texture bank.
void set_handle(ResourceOrigin& m, bool image, int bank, int word) {
    m.default_bank = bank < 0;
    m.bank = m.default_bank ? kTextureBank : bank;
    m.word = word;
    if (m.bank == kTextureBank) {
        const int at = word - (image ? 72 : 8);
        if (at < 0 || at >= 64 || at % 2) return;
        m.kind = image ? OriginKind::ImageSlot : OriginKind::TextureSlot;
        m.index = at / 2;
    } else if (m.bank >= kFirstUniform && !image) {
        m.kind = OriginKind::HandleInBlock;
        m.index = m.bank - kFirstUniform;
    }
}

// "<t|i|s><type>_tcb_<hex word>[_<format>]" or "..._cb<bank>_<hex word>[_<format>]"
bool parse_handle_name(std::string_view s, int& bank, int& word) {
    const size_t type_end = s.find('_');
    if (type_end == std::string_view::npos || (s[0] != 't' && s[0] != 'i' && s[0] != 's')) return false;
    s.remove_prefix(type_end);
    bank = -1;
    if (!take(s, "_tcb_") && !(take(s, "_cb") && take_number(s, bank) && take(s, "_"))) return false;
    return take_number(s, word, 16) && (s.empty() || s[0] == '_');
}

// Byte `off` of bank 0 holds the address of a storage buffer: whose slot is it?
void set_storage_place(ResourceOrigin& m, StageKind stage, int64_t off) {
    m.kind = OriginKind::Unknown;
    m.index = -1;
    m.address_at = static_cast<int>(off);
    const auto slot = [&](int64_t base, OriginKind kind) {
        const int64_t at = off - base;
        if (at < 0 || at >= 0x100 || at % 0x10) return;
        m.kind = kind;
        m.index = static_cast<int>(at / 0x10);
    };
    switch (stage) {
        case StageKind::Vertex: return slot(0x110, OriginKind::StorageBlock);
        case StageKind::TessControl: return slot(0x210, OriginKind::StorageBlock);
        case StageKind::TessEval: return slot(0x310, OriginKind::StorageBlock);
        case StageKind::Geometry: return slot(0x410, OriginKind::StorageBlock);
        case StageKind::Fragment: return slot(0x510, OriginKind::StorageBlock);
        case StageKind::Compute:
            slot(0x210, OriginKind::UniformAsStorage);
            slot(0x310, OriginKind::StorageBlock);
            return;
        case StageKind::None: return;
    }
}

// The entry at the front of `s`, up to its end.
bool take_entry(std::string_view& s, RecordEntry& r) {
    using Kind = RecordEntry::Kind;
    if (take(s, "cb")) {
        r.kind = Kind::Uniform;
        if (!take_number(s, r.bank)) return false;
    } else if (take(s, "sb[c")) {
        r.kind = Kind::Storage;
        if (!take_number(s, r.bank) || !take(s, "+0x") || !take_number(s, r.word, 16) || !take(s, "]")) return false;
    } else {
        r.kind = Kind::Handle;
        if (!take(s, "tex") && !take(s, "img")) return false;
        s.remove_prefix(std::min(s.find('['), s.size()));   // the type: nobody asks for it
        if (!take(s, "[c") || !(take(s, "-1") || take_number(s, r.bank)) || !take(s, ":") || !take_number(s, r.word)) return false;
        if (int length; take(s, "x") && !take_number(s, length)) return false;
        if (!take(s, "]")) return false;
    }
    return take(s, "=s") && take_number(s, r.set) && take(s, "b") && take_number(s, r.binding) && (s.empty() || s[0] == ' ');
}
}  // namespace

void name_origin(ShaderResource& b, StageKind stage) {
    ResourceOrigin& m = b.origin;
    std::string_view name = b.name;
    if (name == "support_buffer") {
        m.kind = OriginKind::SupportBlock;
        return;
    }
    for (std::string_view mark : {"vp_", "tcp_", "tep_", "gp_", "fp_", "cp_"})
        if (take(name, mark)) break;
    int number = -1;
    if (b.kind == ResourceKind::UniformBlock) {
        if (take(name, "c") && take_number(name, number) && name.empty()) set_uniform_bank(m, number);
        else if (b.set == 0 && b.binding >= 1) set_uniform_bank(m, static_cast<int>(b.binding - 1 - 18 * stage_slot(stage)));
    } else if (b.kind == ResourceKind::StorageBlock) {
        if (take(name, "s") && take_number(name, number) && name.empty()) m.number = number;
        else if (b.set == 1) m.number = static_cast<int>(b.binding - 16 * stage_slot(stage));
    } else if (int bank; parse_handle_name(name, bank, number)) {
        set_handle(m, is_image(b.kind), bank, number);
    }
}

bool parse_record(std::string_view text, std::vector<RecordEntry>& out) {
    out.clear();
    for (;;) {
        while (take(text, " ")) {}
        if (text.empty()) return true;
        if (!take_entry(text, out.emplace_back())) return false;
    }
}

bool apply_record(StageLayout& layout, const std::vector<RecordEntry>& list) {
    using Kind = RecordEntry::Kind;
    bool fits = true;
    for (const RecordEntry& r : list) {
        // the layout is ours to change; only the look-up is const
        auto* b = const_cast<ShaderResource*>(layout.find(static_cast<uint32_t>(r.set), static_cast<uint32_t>(r.binding)));
        if (!b || (r.kind == Kind::Storage && (b->kind != ResourceKind::StorageBlock || r.bank != 0))) {
            fits = false;
        } else if (r.kind == Kind::Storage) {
            set_storage_place(b->origin, layout.stage, int64_t{r.word} * 4);
        } else if (r.kind != Kind::Uniform && !is_block(b->kind) && b->origin.word < 0) {
            set_handle(b->origin, is_image(b->kind), r.bank, r.word);
        }
    }
    return fits;
}

// NVN2 compute shaders read their resources from a per-program table in c[0] (Switch 1 used 0x210/0x310 and c[2]):
// 0x10 header bytes, then 0x10 per uniform block descriptor, 0x10 per storage buffer descriptor, 8 per texture handle,
// 8 per image handle, slot n = NVN binding n. The counts are control bytes +0xb1/+0xb2/+0xb3/+0xb6, and the table size at
// u16 +0xba equals 0x10 + 0x10 * (ubos + ssbos) + 8 * (textures + images) in all 3,142 compute blocks of the corpus.
// Checked on e764a3f2 (sb at 0x10), 62619a57 (3 ubos: sb at 0x40, texture at 0x50), 7dbc445a (texture 0x40, image 0x48)
// and 0034791c (2 ubos, 30 textures from 0x30 by GLSLC binding, image at 0x120).
// A texture binding whose handle word is in the image range is a size query (TXQ) on image n: the translator declares the
// image's own handle as a texture next to the storage image (0034791c: texTexture2D[c0:72] and imgTexture3D[c0:72], the
// froxel volume's textureSize). It is image binding n, read as a texture (nvn_replay.cpp image_as_texture); before, it stayed
// Unknown and the query saw the 1x1 dummy. 255 compute blocks of the cache (volumetric fog, light injection) do this.
void apply_nvn2_compute_table(StageLayout& layout, const ControlSection& c) {
    if (!c.switch2 || c.stage != 5) return;
    const Nvn2ComputeTable t = nvn2_compute_table(c);   // the same layout the replay fills (nvn_driver_bank.h)
    const int ub0 = t.ubo0, sb0 = t.ssbo0, tex0 = t.tex0, img0 = t.img0, end = t.end;
    for (ShaderResource& b : layout.resources) {
        ResourceOrigin& m = b.origin;
        if (b.kind == ResourceKind::StorageBlock) {
            const int off = m.address_at;
            if (off < ub0 || off >= tex0 || off % 0x10) continue;
            if (off < sb0) m.kind = OriginKind::UniformAsStorage, m.index = (off - ub0) / 0x10;
            else m.kind = OriginKind::StorageBlock, m.index = (off - sb0) / 0x10;
        } else if (b.kind != ResourceKind::UniformBlock && m.bank == 0 && m.word >= 0) {
            const int off = m.word * 4;
            const bool image = b.kind == ResourceKind::Image || b.kind == ResourceKind::ImageBuffer;
            if (off % 8 || off < tex0 || off >= end || (image && off < img0)) continue;
            const bool in_images = off >= img0;   // a texture here: the image's size query (above)
            m.kind = in_images ? OriginKind::ImageSlot : OriginKind::TextureSlot;
            m.index = (off - (in_images ? img0 : tex0)) / 8;
        }
    }
}

}  // namespace nxrt::nvn::be
