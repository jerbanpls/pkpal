// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.Collections.Generic;
using System.IO;

namespace SpirvHarness
{
    /// The arguments. Numbers are read when they are asked for, so that the output folder exists before a bad one can fail the run.
    sealed class CommandLine
    {
        public const string Usage = """
            usage:
              spirv_harness CODE CTRL [-o OUT] [--glsl] [--glslc FILE] [--host H] [--no-retry] [--debug-mode]
                  one shader block; OUT defaults to CODE with the extension .spv (.glsl with --glsl)
              spirv_harness --batch CORPUS --out DIR [options]
                  every distinct block of a corpus folder (unique.tsv or manifest.tsv)
              spirv_harness --serve --out DIR [options]
                  the same for each corpus folder named on standard input, one per line; "quit" ends it
              spirv_harness --help
            options of --batch and --serve:
              --jobs N            blocks at the same time (2)
              --limit N           only the first N distinct blocks (0: all)
              --no-val            do not run spirv-val
              --one-file          all modules in OUT/blocks.spv, their places in blocks.tsv; needs --no-val
              --spirv-val PATH    the validator (that of VULKAN_SDK, else spirv-val from the PATH)
              --target-env E      handed to the validator (vulkan1.3)
              --host H            desktop or moltenvk: the graphics card the translator is told about (desktop)
              --no-retry          first attempt only
              --debug-mode        the translator's debug mode from the first attempt
              --reflect CORPUS    compiler output for the blocks of a manifest.tsv, by hash
            """;

        static readonly HashSet<string> WithValue = new()
        {
            "-o", "--glslc", "--batch", "--out", "--jobs", "--limit", "--spirv-val", "--target-env", "--host", "--reflect",
        };

        readonly Dictionary<string, string> _options = new();
        readonly List<string> _files = new();

        public CommandLine(string[] args)
        {
            Mode = args.Length > 0 ? args[0] : "";
            for (int i = 0; i < args.Length; i++)
            {
                string name = args[i];
                // the first of two options with the same name counts
                if (!WithValue.Contains(name))
                {
                    _options.TryAdd(name, "");
                    _files.Add(name);
                }
                else if (i + 1 < args.Length)
                {
                    _options.TryAdd(name, args[++i]);
                }
            }
        }

        public string Mode { get; }
        public bool Help => Has("--help") || Has("-h");
        public string OutFolder => Value("--out");
        public string Corpus => Value("--batch");
        public string ReflectCorpus => Value("--reflect");
        public int Jobs => Math.Max(1, Number("--jobs", 2));
        public bool OneFile => Has("--one-file");
        public int Limit => Number("--limit", 0);

        /// The validator's program, null when it is off.
        public string Validator => Has("--no-val") ? null : Value("--spirv-val") ?? DefaultValidator();
        public string TargetEnv => Value("--target-env") ?? "vulkan1.3";

        /// One block: its two files, or null when they are not both there.
        public (string Code, string Control)? Block => _files.Count >= 2 && !_files[0].StartsWith('-') ? (_files[0], _files[1]) : null;
        public string CompilerOutput => Value("--glslc");
        public string OutFile(string code) => Value("-o") ?? Path.ChangeExtension(code, Has("--glsl") ? ".glsl" : ".spv");

        public TranslatorSettings Translator => new(
            Glsl: Mode is not ("--batch" or "--serve") && Has("--glsl"),
            DebugMode: Has("--debug-mode"),
            Retry: !Has("--no-retry"),
            MoltenVk: Value("--host") == "moltenvk");

        bool Has(string name) => _options.ContainsKey(name);
        string Value(string name) => _options.GetValueOrDefault(name);

        int Number(string name, int otherwise)
        {
            if (Value(name) is not string text) return otherwise;
            return int.TryParse(text, out int n) ? n : throw new FormatException($"{name} {text}: not a number");
        }

        static string DefaultValidator()
        {
            string name = OperatingSystem.IsWindows() ? "spirv-val.exe" : "spirv-val";
            if (Environment.GetEnvironmentVariable("VULKAN_SDK") is { Length: > 0 } sdk)
            {
                string path = Path.Combine(sdk, "Bin", name);
                if (File.Exists(path)) return path;
            }
            return "spirv-val";
        }
    }
}
