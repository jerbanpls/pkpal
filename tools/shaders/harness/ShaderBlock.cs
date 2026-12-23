// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using Ryujinx.Graphics.Shader;
using System;
using System.Buffers.Binary;
using System.IO;
using System.Runtime.InteropServices;

namespace SpirvHarness
{
    /// One block of shader machine code and what its control section says about it. Reading throws when the figures are not there.
    sealed class ShaderBlock
    {
        // the translator reads past the end of the program: it finds zeros there
        const int ReadAhead = 0x1000;
        const int InstructionBytes = 16, HeaderBytes = 0x80;

        readonly byte[] _code;   // with the zeros
        readonly int _length;
        readonly int _constantOffset, _constantLength;

        public readonly byte[] Control;
        public readonly bool IsSwitch2;
        public readonly ShaderStage Stage;
        public readonly int StageNumber;         // Switch 2: the compiler's own number, else unused
        public readonly int Start, End;          // End: Switch 2 only
        public readonly int LocalSizeX = 1, LocalSizeY = 1, LocalSizeZ = 1, SharedMemorySize;

        /// Why there is nothing to translate, else null.
        public readonly string Fault;

        public ShaderBlock(byte[] code, byte[] control)
        {
            _length = code.Length;
            _code = new byte[(code.Length + ReadAhead + 7) & ~7];
            code.CopyTo(_code, 0);
            Control = control;
            IsSwitch2 = control.Length >= 0xd8 && ControlWord(0) == unchecked((int)0x98761234) && ControlWord(4) == 201;
            if (IsSwitch2)
            {
                _constantLength = ControlWord(0x3c);
                _constantOffset = ControlWord(0x40);
                StageNumber = BinaryPrimitives.ReadUInt16LittleEndian(control.AsSpan(0x56));
                Stage = StageNumber switch
                {
                    0 => ShaderStage.Vertex,
                    1 => ShaderStage.Fragment,
                    2 => ShaderStage.Geometry,
                    3 => ShaderStage.TessellationControl,
                    4 => ShaderStage.TessellationEvaluation,
                    _ => ShaderStage.Compute,
                };
                Start = Stage == ShaderStage.Compute ? 0 : HeaderBytes;
                End = EndOfInstructions(ControlWord(0x38));
                if (StageNumber > 5 || End <= Start)
                {
                    Fault = $"NVN2 block without code (stage {StageNumber}, program end 0x{ControlWord(0x38):x}, code 0x{_length:x} bytes)";
                }
                if (Stage != ShaderStage.Compute) return;
                (LocalSizeX, LocalSizeY, LocalSizeZ) = LocalSize(0x58);
                SharedMemorySize = ControlWord(0x50);
            }
            else
            {
                _constantLength = ControlWord(0x6fc);
                _constantOffset = ControlWord(0x700);
                Start = ControlWord(0x708);
                if (Start < 0 || Start >= _length) throw new InvalidDataException($"the program starts at 0x{Start:x}, the block has 0x{_length:x} bytes");
                bool compute = CodeWord(0) == 0x12345679 || (control.Length >= 0x718 && ControlWord(0x714) == 5);
                Stage = compute ? ShaderStage.Compute : (CodeWord(Start) >> 10 & 15) switch
                {
                    2 => ShaderStage.TessellationControl,
                    3 => ShaderStage.TessellationEvaluation,
                    4 => ShaderStage.Geometry,
                    5 => ShaderStage.Fragment,
                    _ => ShaderStage.Vertex,
                };
                if (control.Length >= 0x754) (LocalSizeX, LocalSizeY, LocalSizeZ) = LocalSize(0x748);
                if (control.Length >= 0x758) SharedMemorySize = ControlWord(0x754);
            }
        }

        /// The block's own bytes, without the zeros.
        public ReadOnlySpan<byte> Code => _code.AsSpan(0, _length);

        public ReadOnlySpan<ulong> CodeFrom(ulong address) => MemoryMarshal.Cast<byte, ulong>(_code.AsSpan(checked((int)address)));

        /// The word of the constant data at `offset`, 0 outside of it.
        public uint ConstantWord(int offset)
        {
            long at = (long)_constantOffset + offset;
            if (offset < 0 || (long)offset + 4 > _constantLength || at < 0 || at + 4 > _length) return 0;
            return BinaryPrimitives.ReadUInt32LittleEndian(_code.AsSpan((int)at));
        }

        public int ControlWord(int offset) => BinaryPrimitives.ReadInt32LittleEndian(Control.AsSpan(offset));

        int CodeWord(int offset) => BinaryPrimitives.ReadInt32LittleEndian(Code[offset..]);

        (int X, int Y, int Z) LocalSize(int offset) =>
            (Math.Max(1, ControlWord(offset)), Math.Max(1, ControlWord(offset + 4)), Math.Max(1, ControlWord(offset + 8)));

        /// Without the padding: the instructions at the end that are all zero.
        int EndOfInstructions(int programEnd)
        {
            int end = Math.Clamp(programEnd, 0, _length) & -InstructionBytes;
            while (end > Start && !_code.AsSpan(end - InstructionBytes, InstructionBytes).ContainsAnyExcept((byte)0)) end -= InstructionBytes;
            return end;
        }
    }
}
