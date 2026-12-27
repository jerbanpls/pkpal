// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using Microsoft.Win32.SafeHandles;
using Ryujinx.Graphics.Shader;
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace SpirvHarness
{
    /// A finished module: the translator's bytes, and the capabilities it leaves out. They are written into their place, never
    /// copied together: a module is about 260 KB and would land in the large-object heap twice.
    sealed class ShaderOutput
    {
        // numbers of the SPIR-V specification
        const int HeaderBytes = 5 * sizeof(uint);
        const uint OpCapability = 17, OpFunction = 54, OpDecorate = 71;
        const uint DecorationBuiltIn = 11, BuiltInViewportIndex = 10;
        const uint StorageImageReadWithoutFormat = 55, StorageImageWriteWithoutFormat = 56;
        const uint MultiViewport = 57, ShaderViewportIndex = 70, ShaderViewportIndexLayer = 5254;

        readonly byte[] _module, _capabilities;

        ShaderOutput(byte[] module, byte[] capabilities)
        {
            _module = module;
            _capabilities = capabilities;
        }

        public int Size => _module.Length + _capabilities.Length;

        public static ShaderOutput FromGlsl(string code) => new(Encoding.UTF8.GetBytes(code), []);

        public static ShaderOutput FromSpirv(ShaderProgram program)
        {
            List<uint> added = new();
            if (NeedsMultiViewport(MemoryMarshal.Cast<byte, uint>(program.BinaryCode))) Declare(MultiViewport);
            if (program.Info.Images.Count > 0)
            {
                Declare(StorageImageReadWithoutFormat);
                Declare(StorageImageWriteWithoutFormat);
            }
            return new ShaderOutput(program.BinaryCode, MemoryMarshal.AsBytes(CollectionsMarshal.AsSpan(added)).ToArray());

            void Declare(uint capability)
            {
                added.Add(2 << 16 | OpCapability);
                added.Add(capability);
            }
        }

        /// The module writes the viewport index and declares no capability for it.
        static bool NeedsMultiViewport(ReadOnlySpan<uint> words)
        {
            bool used = false;
            for (int i = HeaderBytes / sizeof(uint); i < words.Length;)
            {
                uint op = words[i] & 0xffff;
                int length = (int)(words[i] >> 16);
                if (op == OpFunction || length == 0 || i + length > words.Length) break;   // declarations end at the first function
                if (op == OpCapability && words[i + 1] is MultiViewport or ShaderViewportIndex or ShaderViewportIndexLayer) return false;
                used |= op == OpDecorate && length == 4 && words[i + 2] == DecorationBuiltIn && words[i + 3] == BuiltInViewportIndex;
                i += length;
            }
            return used;
        }

        public void WriteTo(string path)
        {
            using SafeFileHandle file = File.OpenHandle(path, FileMode.Create, FileAccess.Write, FileShare.Read);
            WriteTo(file, 0);
        }

        public void WriteTo(SafeFileHandle file, long at)
        {
            if (_capabilities.Length == 0)
            {
                RandomAccess.Write(file, _module, at);
                return;
            }
            RandomAccess.Write(file, [_module.AsMemory(0, HeaderBytes), _capabilities, _module.AsMemory(HeaderBytes)], at);
        }
    }
}
