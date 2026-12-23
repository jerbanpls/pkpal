// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.Diagnostics;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;

namespace SpirvHarness
{
    /// Runs spirv-val on a written file.
    sealed class Validator
    {
        const int TimeLimitMs = 60_000;

        readonly string _tool, _targetEnv;

        public Validator(string tool, string targetEnv, int jobs)
        {
            _tool = tool;
            _targetEnv = targetEnv;
            // reading a child's two pipes takes pool threads, and the pool adds only about one a second by itself
            ThreadPool.GetMinThreads(out int workers, out int ports);
            ThreadPool.SetMinThreads(Math.Max(workers, 2 * jobs), ports);
        }

        /// Null when the module is good, else what the validator says. Throws when it cannot be started: that fails the run.
        public string Check(string file)
        {
            ProcessStartInfo start = new(_tool, ["--target-env", _targetEnv, file])
            {
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
            };
            using Process process = Process.Start(start);
            Task<string> output = process.StandardOutput.ReadToEndAsync(), errors = process.StandardError.ReadToEndAsync();
            if (!process.WaitForExit(TimeLimitMs))
            {
                process.Kill();
                return $"the validator gave no answer in {TimeLimitMs / 1000} s";
            }
            Task.WaitAll(output, errors);
            if (process.ExitCode == 0) return null;
            string[] lines = $"{errors.Result}\n{output.Result}".Split('\n', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
            return lines.FirstOrDefault(l => l.StartsWith("error", StringComparison.Ordinal)) ?? lines.FirstOrDefault()
                ?? $"the validator ended with {process.ExitCode}";
        }
    }
}
