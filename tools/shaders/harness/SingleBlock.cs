// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.IO;

namespace SpirvHarness
{
    /// One block from two files, for the running game and for developers.
    static class SingleBlock
    {
        /// False when there is no output. The game reads the line "resources: ", so it is there once whatever happened.
        public static bool Run(CommandLine line, string code, string control)
        {
            BlockResult r = BlockTranslator.Translate(File.ReadAllBytes(code), File.ReadAllBytes(control), line.CompilerOutput, line.Translator);
            string file = line.OutFile(code);
            r.Output?.WriteTo(file);

            Console.WriteLine($"{r.Stage} {r.Status} {r.Output?.Size ?? 0} bytes {r.Milliseconds:F1} ms {(r.Output != null ? file : "no output")}");
            Console.WriteLine($"resources: {r.Resources}");
            foreach (string message in r.Messages) Console.WriteLine($"message: {OneLine(message)}");
            if (r.Error.Length > 0) Console.WriteLine($"error: {OneLine(r.Error)}");
            if (r.DrawTimeQueries.Length > 0) Console.WriteLine($"asked at draw time: {r.DrawTimeQueries}");
            if (r.Reflection.Length > 0) Console.WriteLine($"reflection: {r.Reflection}");
            return r.Output != null;
        }

        static string OneLine(string text) => text.ReplaceLineEndings(" ");
    }
}
