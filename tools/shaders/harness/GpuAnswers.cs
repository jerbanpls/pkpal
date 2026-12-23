// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using Ryujinx.Graphics.Shader;
using System;
using System.Collections.Generic;

namespace SpirvHarness
{
    /// Answers what the translator asks about the block, the graphics card and the game's state. One object per attempt, one thread.
    /// Every answer here fixes bytes of the output: a changed one makes the players' finished shader caches wrong.
    sealed class GpuAnswers : IGpuAccessor
    {
        // sets, and binding numbers per stage: the scheme of the translator's own Vulkan side, which the runtime relies on
        const int ConstantBufferSet = 0, StorageBufferSet = 1, TextureSet = 2, ImageSet = 3;
        const int ConstantBuffersPerStage = 18, StorageBuffersPerStage = 16;
        const int TexturesPerStage = 128, FirstBufferTexture = 64, FirstTextureArray = 640;
        const int ImagesPerStage = 32, FirstBufferImage = 16, FirstImageArray = 160;

        readonly ShaderBlock _block;
        readonly IReadOnlySet<(int Slot, int Handle)> _bufferTextures;
        readonly bool _moltenVk;
        readonly int _stagePlace;
        int _textures, _textureArrays, _images, _imageArrays;

        // each once: messages in the order they came, questions in byte order
        readonly OrderedDictionary<string, bool> _messages = new();
        readonly SortedSet<string> _drawTimeQueries = new(StringComparer.Ordinal);

        public GpuAnswers(ShaderBlock block, IReadOnlySet<(int Slot, int Handle)> bufferTextures, bool moltenVk)
        {
            _block = block;
            _bufferTextures = bufferTextures;
            _moltenVk = moltenVk;
            _stagePlace = block.Stage switch
            {
                ShaderStage.Fragment => 1,
                ShaderStage.Geometry => 2,
                ShaderStage.TessellationControl => 3,
                ShaderStage.TessellationEvaluation => 4,
                _ => 0,
            };
        }

        public IReadOnlyCollection<string> Messages => _messages.Keys;
        public string DrawTimeQueries => string.Join(',', _drawTimeQueries);

        public void Log(string message) => _messages.TryAdd(message.Replace('\t', ' '), true);

        // the block

        public ReadOnlySpan<ulong> GetCode(ulong address, int minimumSize) => _block.CodeFrom(address);
        public uint ConstantBuffer1Read(int offset) => _block.ConstantWord(offset);
        public int QueryComputeLocalSizeX() => _block.LocalSizeX;
        public int QueryComputeLocalSizeY() => _block.LocalSizeY;
        public int QueryComputeLocalSizeZ() => _block.LocalSizeZ;
        public int QueryComputeSharedMemorySize() => _block.SharedMemorySize;

        // binding numbers

        public SetBindingPair CreateConstantBufferBinding(int index) =>
            new(ConstantBufferSet, _stagePlace * ConstantBuffersPerStage + index + 1);   // 0 is the translator's support buffer

        public SetBindingPair CreateStorageBufferBinding(int index) => new(StorageBufferSet, _stagePlace * StorageBuffersPerStage + index);

        public SetBindingPair CreateTextureBinding(int count, bool isBuffer) => new(TextureSet, count == 1
            ? _stagePlace * TexturesPerStage + _textures++ + (isBuffer ? FirstBufferTexture : 0)
            : FirstTextureArray + _textureArrays++);

        public SetBindingPair CreateImageBinding(int count, bool isBuffer) => new(ImageSet, count == 1
            ? _stagePlace * ImagesPerStage + _images++ + (isBuffer ? FirstBufferImage : 0)
            : FirstImageArray + _imageArrays++);

        // state that exists only when the game draws: a fixed answer, and a note that it was asked

        T Noted<T>(string question, T answer)
        {
            _drawTimeQueries.Add(question);
            return answer;
        }

        public SamplerType QuerySamplerType(int handle, int cbufSlot = -1) =>
            Noted("samplerType", _bufferTextures.Contains((cbufSlot, handle)) ? SamplerType.TextureBuffer : SamplerType.Texture2D);

        public bool QueryTextureCoordNormalized(int handle, int cbufSlot = -1) => Noted("coordNormalized", true);
        public TextureFormat QueryTextureFormat(int handle, int cbufSlot = -1) => Noted("textureFormat", TextureFormat.R8G8B8A8Unorm);
        public bool QueryHasUnalignedStorageBuffer() => Noted("unalignedStorage", false);
        public bool QueryHasConstantBufferDrawParameters() => Noted("drawParameters", false);
        public int QuerySamplerArrayLengthFromPool() => Noted("poolSize", 4096);
        public int QueryTextureArrayLengthFromPool() => Noted("poolSize", 4096);
        public int QueryTextureArrayLengthFromBuffer(int slot) => Noted("cbufSize", 32);

        public GpuGraphicsState QueryGraphicsState()
        {
            var (patch, spacing, clockwise) = _block.IsSwitch2 && _block.Stage == ShaderStage.TessellationEvaluation
                ? TessellationLayout()
                : (TessPatchType.Triangles, TessSpacing.EqualSpacing, false);
            return new GpuGraphicsState(
                earlyZForce: false,
                topology: InputTopology.Triangles,
                tessCw: clockwise,
                tessPatchType: patch,
                tessSpacing: spacing,
                alphaToCoverageEnable: false,
                alphaToCoverageDitherEnable: false,
                viewportTransformDisable: false,
                depthMode: false,
                programPointSizeEnable: false,
                pointSize: 1f,
                alphaTestCompare: AlphaTestOp.Always,
                alphaTestReference: 0f,
                attributeTypes: default,
                hasConstantBufferDrawParameters: false,
                fragmentOutputTypes: default,
                dualSourceBlendEnable: false,
                yNegateEnabled: false,
                originUpperLeft: true,
                halvePrimitiveId: false);
        }

        /// The control section holds OpenGL's own constants (Khronos registry).
        (TessPatchType, TessSpacing, bool Clockwise) TessellationLayout()
        {
            const int GlTriangles = 4, GlQuads = 7, GlIsolines = 0x8e7a;
            const int GlEqual = 0x202, GlFractionalOdd = 0x8e7b, GlFractionalEven = 0x8e7c;
            const int GlCw = 0x900, GlCcw = 0x901;

            int domain = _block.ControlWord(0x58), spacing = _block.ControlWord(0x5c), winding = _block.ControlWord(0x64);
            if (domain is not (GlTriangles or GlQuads or GlIsolines) || spacing is not (GlEqual or GlFractionalOdd or GlFractionalEven)
                || winding is not (GlCw or GlCcw))
            {
                Log($"tessellation layout not recognised: control +0x58 0x{domain:x} +0x5c 0x{spacing:x} +0x64 0x{winding:x}");
            }
            return (
                domain switch { GlQuads => TessPatchType.Quads, GlIsolines => TessPatchType.Isolines, _ => TessPatchType.Triangles },
                spacing switch
                {
                    GlFractionalOdd => TessSpacing.FractionalOddSpacing,
                    GlFractionalEven => TessSpacing.FractionalEventSpacing,
                    _ => TessSpacing.EqualSpacing,
                },
                winding == GlCw);
        }

        // the graphics card; what is not here keeps the interface's own default

        public bool QueryHostReducedPrecision() => _moltenVk;
        public bool QueryHostSupportsGeometryShader() => !_moltenVk;
        public bool QueryHostSupportsShaderFloat64() => !_moltenVk;
        public bool QueryHostSupportsShaderNonUniformIndexing() => true;
        public bool QueryHostSupportsGeometryShaderPassthrough() => false;
        public bool QueryHostSupportsTransformFeedback() => false;
        public bool QueryHostSupportsShaderBallot() => false;
        public bool QueryHostSupportsViewportMask() => false;
        public bool QueryHostSupportsNonConstantTextureOffset() => false;
        public bool QueryHostSupportsTextureShadowLod() => false;
        public bool QueryHostSupportsFragmentShaderInterlock() => false;
        public int QueryHostSubgroupSize() => 32;
    }
}
