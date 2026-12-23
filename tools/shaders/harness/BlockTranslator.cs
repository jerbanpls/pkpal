// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using Nx.Shaders.Ampere;
using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;

namespace SpirvHarness
{
    sealed record TranslatorSettings(bool Glsl, bool DebugMode, bool Retry, bool MoltenVk);

    /// Takes one block through the translator, with a second attempt in debug mode if the first one throws.
    sealed class BlockTranslator
    {
        const string TranslatorNamespace = "Ryujinx.Graphics.Shader";
        const int UnsupportedShown = 8;

        readonly ShaderBlock _block;
        readonly Nvn2Reflection _reflection;   // Switch 2 with compiler output only, else null
        readonly TranslatorSettings _settings;
        IReadOnlyList<SassInst> _instructions;
        HashSet<(int Slot, int Handle)> _bufferTextures = [];

        sealed record Attempt(GpuAnswers Gpu, ShaderProgram Program, IReadOnlyList<string> Unsupported, string Error);

        BlockTranslator(ShaderBlock block, Nvn2Reflection reflection, TranslatorSettings settings)
        {
            _block = block;
            _reflection = reflection;
            _settings = settings;
        }

        /// `compilerOutput`: a name for Blobs, or null. Throws when the block's own figures cannot be read, and when memory runs out:
        /// the launcher repeats such a run with less at once, which it would not for a block the translator refuses.
        public static BlockResult Translate(byte[] code, byte[] control, string compilerOutput, TranslatorSettings settings)
        {
            ShaderBlock block = new(code, control);
            BlockResult result = new() { Stage = block.Stage.ToString().ToLowerInvariant() };
            if (block.Fault != null)
            {
                result.Status = "exception";
                result.Error = block.Fault;
                return result;
            }
            Nvn2Reflection reflection = block.IsSwitch2 && compilerOutput != null ? Nvn2Reflection.Read(compilerOutput) : null;
            new BlockTranslator(block, reflection, settings).Fill(result);
            return result;
        }

        void Fill(BlockResult result)
        {
            long start = Stopwatch.GetTimestamp();
            Attempt attempt = Try(_settings.DebugMode);
            string firstError = attempt.Error;
            bool again = firstError != null && attempt.Unsupported.Count == 0 && _settings.Retry && !_settings.Glsl;
            if (again) attempt = Try(debugMode: true);
            result.Milliseconds = Stopwatch.GetElapsedTime(start).TotalMilliseconds;

            result.DrawTimeQueries = attempt.Gpu.DrawTimeQueries;
            result.Reflection = _reflection?.Describe(_block.StageNumber) ?? "";
            result.Messages = attempt.Gpu.Messages;
            if (attempt.Unsupported.Count > 0)
            {
                result.Status = "unsupported";
                result.Error = "unsupported: " + string.Join("; ", attempt.Unsupported.Take(UnsupportedShown))
                    + (attempt.Unsupported.Count > UnsupportedShown ? $"; ... {attempt.Unsupported.Count - UnsupportedShown} more" : "");
                return;
            }
            result.Error = attempt.Error ?? firstError ?? "";
            if (attempt.Error != null)
            {
                result.Status = "exception";
                return;
            }
            if (attempt.Program is not { } program || (_settings.Glsl ? string.IsNullOrEmpty(program.Code) : program.BinaryCode is not { Length: > 0 }))
            {
                result.Status = "no-output";
                return;
            }
            result.Status = again ? "ok-retry" : "ok";
            result.Output = _settings.Glsl ? ShaderOutput.FromGlsl(program.Code) : ShaderOutput.FromSpirv(program);
            result.Resources = ResourceText.Of(program.Info);
            if (_reflection != null) result.Messages = [.. result.Messages.Union(_reflection.Check(_block.StageNumber, program.Info))];
        }

        Attempt Try(bool debugMode)
        {
            TranslationFlags flags = (_block.Stage == ShaderStage.Compute ? TranslationFlags.Compute : TranslationFlags.None)
                | (debugMode ? TranslationFlags.DebugMode : TranslationFlags.None);
            TranslationOptions options = new(_settings.Glsl ? TargetLanguage.Glsl : TargetLanguage.Spirv, TargetApi.Vulkan, flags);
            GpuAnswers gpu = null;
            AmpereProgram ampere = null;
            ShaderProgram program = null;
            string error = null;
            try
            {
                if (_block.IsSwitch2 && _instructions == null) Decode();
                gpu = new GpuAnswers(_block, _bufferTextures, _settings.MoltenVk);
                TranslatorContext context = _block.IsSwitch2
                    ? AmpereTranslator.CreateContext(gpu, options, _instructions, out ampere)
                    : Translator.CreateContext((ulong)_block.Start, gpu, options);
                program = context.Translate();
            }
            catch (Exception e) when (e is not OutOfMemoryException)
            {
                error = Describe(e);
            }
            // the front end's list is complete only now
            return new Attempt(gpu ?? new GpuAnswers(_block, _bufferTextures, _settings.MoltenVk), program, ampere?.Unsupported ?? [], error);
        }

        void Decode()
        {
            IReadOnlyList<SassInst> instructions = SassDecoder.DecodeBlock(_block.Code, _block.Start, _block.End);
            _bufferTextures = (_reflection?.BufferTextureHandles(_block.StageNumber, _block.Control) ?? BufferFetches(instructions)).ToHashSet();
            _instructions = instructions;
        }

        /// The instruction does not say whether a one-dimensional fetch reads a texture or a buffer. In the 99,012 blocks whose
        /// reflection tells, all fetches of this form read buffers.
        static IEnumerable<(int Slot, int Handle)> BufferFetches(IReadOnlyList<SassInst> instructions)
        {
            foreach (SassInst inst in instructions)
            {
                if (inst.Opcode != "TLD" || inst.Mods.Any(m => m is "LL" or "AOFFI" or "MS")) continue;
                if (!inst.Operands.Any(o => o.Kind == OperandKind.Other && o.Text == "1D")) continue;
                int[] numbers = inst.Operands.Where(o => o.Kind == OperandKind.Imm).Select(o => (int)o.ImmBits).Take(2).ToArray();
                if (numbers.Length < 2) continue;
                var (bank, word) = (numbers[0], numbers[1]);
                yield return (bank, word);
                if (bank == 2) yield return (-1, word);   // the translator's name for the default texture bank
            }
        }

        /// The type, the message and where in the translator it was, without a path of the machine that built it.
        static string Describe(Exception e)
        {
            string text = $"{e.GetType().Name}: {e.Message}";
            string place = e.StackTrace?.Split('\n').FirstOrDefault(l => l.Contains(TranslatorNamespace))?.Trim();
            if (place == null) return text;
            int end = place.IndexOf(") ");   // " in FILE:line" follows, or " + 0xOFFSET" when compiled ahead of time
            return $"{text} @ {(end < 0 ? place : place[..(end + 1)])}";
        }
    }
}
