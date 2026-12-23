// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.Diagnostics;
using System.IO;
using System.Runtime;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace SpirvHarness
{
    /// The two files that tell a caller about a run whose console it may not see: harness_progress.txt (each step) and
    /// harness_error.txt (only when a run fails: its existence means "it reported"). Without a folder only the console is used.
    sealed class RunLog
    {
        static readonly UTF8Encoding Utf8 = new(false);

        readonly string _folder;
        readonly long _start = Stopwatch.GetTimestamp();
        readonly Lock _lock = new();

        public RunLog(string folder, string[] args)
        {
            _folder = folder;
            if (folder == null) return;
            Directory.CreateDirectory(folder);
            // the arguments do not go last: a path there could end like the phone's DONE/TOTAL
            Step($"started: {RuntimeInformation.FrameworkDescription}, {(GCSettings.IsServerGC ? "server" : "workstation")} garbage collection, " +
                $"{Environment.ProcessorCount} processors, arguments {string.Join(' ', args).ReplaceLineEndings(" ")}, " +
                $"{GC.GetGCMemoryInfo().TotalAvailableMemoryBytes >> 20} MiB of memory");
        }

        public void Step(string text)
        {
            if (_folder == null) return;
            lock (_lock)
            {
                try
                {
                    File.AppendAllText(Path.Combine(_folder, "harness_progress.txt"), $"{Stopwatch.GetElapsedTime(_start).TotalSeconds:F1} s  {text}\n", Utf8);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                    // the run matters more than its diary
                }
            }
        }

        public void Error(string text)
        {
            Console.Error.WriteLine(text);
            if (_folder == null) return;
            lock (_lock)
            {
                try
                {
                    Directory.CreateDirectory(_folder);
                    File.AppendAllText(Path.Combine(_folder, "harness_error.txt"), text + "\n", Utf8);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                    Console.Error.WriteLine($"harness_error.txt cannot be written: {e.Message}");
                }
            }
        }
    }
}
