// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.Collections.Generic;

namespace SpirvHarness
{
    /// What became of one block.
    sealed class BlockResult
    {
        public string Stage = "?", Status = "", Error = "", Resources = "", DrawTimeQueries = "", Reflection = "";
        public double Milliseconds;
        public IReadOnlyCollection<string> Messages = [];
        public ShaderOutput Output;   // null without

        /// The block could not be read, or the tool itself is at fault. The launcher looks for this spelling.
        public static BlockResult Fault(Exception e) => new() { Status = "error", Error = $"{e.GetType().Name}: {e.Message}" };

        public static BlockResult TimedOut(int limitMs) => new()
        {
            Status = "timeout",
            Error = $"no result after {limitMs / 1000} s",
            Milliseconds = limitMs,
        };

        public void MarkInvalid(string complaint)
        {
            Status = "invalid";
            Error = $"{Error} {complaint}".Trim();
        }
    }
}
