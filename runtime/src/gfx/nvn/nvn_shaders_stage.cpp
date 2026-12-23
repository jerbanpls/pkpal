// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// One shader stage: its key, its control section and the TranslatedShader made of all its parts.
#include "nvn_shaders_parse.h"

#include <algorithm>
#include <utility>

namespace nxrt::nvn::be {

namespace {
constexpr uint32_t kControlMagic = 0x98761234;
constexpr uint32_t kControlNvn2 = 201;   // the word at 4 of the Switch 2 form
constexpr int kNvn2Compute = 5;
constexpr uint32_t kMaxCodeSize = 16u << 20;
}  // namespace

const char* stage_text(StageKind stage) {
    switch (stage) {
        case StageKind::Vertex: return "vertex";
        case StageKind::Fragment: return "fragment";
        case StageKind::Compute: return "compute";
        case StageKind::Geometry: return "geometry";
        case StageKind::TessControl: return "tessellationcontrol";
        case StageKind::TessEval: return "tessellationevaluation";
        case StageKind::None: break;
    }
    return "unknown";
}

std::string block_key(const uint8_t* code, uint32_t size) {
    uint8_t digest[20];
    Sha1 sha;
    sha.update(code, size);
    sha.finish(digest);
    std::string text(16, '\0');
    for (size_t i = 0; i < text.size(); i++) text[i] = "0123456789abcdef"[digest[i / 2] >> (i % 2 ? 0 : 4) & 15];
    return text;
}

ControlSection read_control_section(const uint8_t* control) {
    ControlSection c;
    c.valid = rd32(control) == kControlMagic;
    if (!c.valid) return c;
    const auto workgroup = [&](uint32_t at) {
        for (uint32_t i = 0; i < 3; i++) c.workgroup[i] = rd32(control + at + 4 * i);
    };
    c.switch2 = rd32(control + 4) == kControlNvn2;
    if (c.switch2) {
        c.program_size = rd32(control + 0x38);
        c.constants_size = rd32(control + 0x3C);
        c.constants_at = rd32(control + 0x40);
        c.block_size = rd32(control + 0x44);
        c.shared_bytes = rd32(control + 0x50);
        c.stage = control[0x56] | control[0x57] << 8;
        if (c.stage == kNvn2Compute) {
            workgroup(0x58);
            c.table.uniform_blocks = control[0xB1];
            c.table.storage_blocks = control[0xB2];
            c.table.textures = control[0xB3];
            c.table.images = control[0xB6];
        }
    } else {
        c.stage = -1;
        c.program_size = rd32(control + 0x6F8);
        c.constants_size = rd32(control + 0x6FC);
        c.constants_at = rd32(control + 0x700);
        c.block_size = rd32(control + 0x704);
        c.program_start = rd32(control + 0x708);
        workgroup(0x748);
        c.shared_bytes = rd32(control + 0x754);
    }
    return c;
}

SupportBlock default_support_block() {
    SupportBlock b = {};
    for (float* scale : b.scales) scale[0] = 1.0f;
    return b;
}

bool make_translated_shader(const uint8_t* code, const uint8_t* control, std::vector<uint32_t> words, const std::string* record,
                            TranslatedShader& out, std::string* error, const StageLayout* ready) {
    const auto refuse = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    const ControlSection c = read_control_section(control);
    if (!c.valid) return refuse("the control section has no magic number");
    if (c.block_size == 0 || c.block_size > kMaxCodeSize) return refuse("the control section's code size is out of range");
    if (ready) out.layout = *ready;
    else if (!reflect_module(words.data(), words.size(), out.layout, error)) return false;
    if (c.constants_size && uint64_t{c.constants_at} + c.constants_size > c.block_size) return refuse("the constant data reaches outside the block");
    if (!ready && record) {
        std::vector<RecordEntry> list;
        if (!parse_record(*record, list)) return refuse("the resources record cannot be read");
        if (!apply_record(out.layout, list)) return refuse("the resources record does not fit the shader");
    }
    out.hash = block_key(code, c.block_size);
    out.stage = out.layout.stage;
    out.control = c;
    out.spirv_words = static_cast<uint32_t>(words.size());
    out.spirv = std::move(words);
    out.constants.clear();
    if (c.constants_size) out.constants.assign(code + c.constants_at, code + c.constants_at + c.constants_size);
    for (size_t i = 0; i < 3; i++) out.workgroup[i] = out.stage == StageKind::Compute ? std::max(c.workgroup[i], 1u) : 1;
    apply_nvn2_compute_table(out.layout, c);
    return true;
}

}  // namespace nxrt::nvn::be
