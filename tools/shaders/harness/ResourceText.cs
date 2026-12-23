// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using Ryujinx.Graphics.Shader;
using System.Collections.Generic;

namespace SpirvHarness
{
    /// The `resources` text, which the runtime reads (runtime/src/gfx/nvn/nvn_shaders_meaning.cpp).
    static class ResourceText
    {
        public static string Of(ShaderProgramInfo info)
        {
            List<string> parts = new();
            foreach (BufferDescriptor b in info.CBuffers) parts.Add($"cb{b.Slot}=s{b.Set}b{b.Binding}");
            foreach (BufferDescriptor b in info.SBuffers) parts.Add($"sb[c{b.SbCbSlot}+0x{b.SbCbOffset:x}]=s{b.Set}b{b.Binding}");
            foreach (TextureDescriptor t in info.Textures) parts.Add(Texture("tex", t));
            foreach (TextureDescriptor t in info.Images) parts.Add(Texture("img", t));
            return string.Join(' ', parts);
        }

        static string Texture(string kind, TextureDescriptor t)
        {
            string type = t.Type.ToString().Replace(", ", "|"), length = t.ArrayLength > 1 ? $"x{t.ArrayLength}" : "";
            return $"{kind}{type}[c{t.CbufSlot}:{t.HandleIndex}{length}]=s{t.Set}b{t.Binding}";
        }
    }
}
