// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;

namespace SpirvHarness
{
    /// results.tsv, one row a block, and the counts for the summary.
    sealed class ResultsTable : IDisposable
    {
        const string Header = "hash\tgroup\tstage\tstages_using\tstatus\tms\tspv_bytes\tresources\ttranslator_messages\terror\tdraw_time_queries\tglslc_reflection\n";
        const int MostFrequent = 20;

        // unbuffered: each row is handed to the system at once and survives a kill
        readonly FileStream _file;
        readonly Lock _lock = new();
        readonly Dictionary<string, int> _statuses = new(), _errors = new(), _messages = new();
        int _rows;

        public ResultsTable(string path)
        {
            _file = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete, bufferSize: 0);
            _file.Write(Encoding.UTF8.GetBytes(Header));
        }

        /// Returns how many rows there are now.
        public int Add(Block block, BlockResult r)
        {
            string error = Cell(r.Error);
            string row = string.Join('\t', block.Hash, Cell(block.Group), r.Stage, block.Uses, r.Status, r.Milliseconds.ToString("F1"),
                (r.Output?.Size ?? 0).ToString(), r.Resources, Cell(string.Join(" | ", r.Messages)), error, r.DrawTimeQueries, Cell(r.Reflection)) + "\n";
            byte[] bytes = Encoding.UTF8.GetBytes(row);
            lock (_lock)
            {
                _file.Write(bytes);
                Count(_statuses, r.Status);
                if (error.Length > 0) Count(_errors, error);
                foreach (string message in r.Messages) Count(_messages, message);
                return ++_rows;
            }
        }

        public string Summary(TimeSpan time)
        {
            lock (_lock)
            {
                StringBuilder s = new();
                s.Append($"{_rows} blocks in {time.TotalSeconds:F1} s\n");
                foreach (var (status, count) in Sorted(_statuses)) s.Append($"  {status}: {count}\n");
                Section(s, "errors", _errors);
                Section(s, "translator messages", _messages);
                return s.ToString();
            }
        }

        public void Dispose() => _file.Dispose();

        static void Count(Dictionary<string, int> counts, string key) => counts[key] = counts.GetValueOrDefault(key) + 1;

        static IEnumerable<KeyValuePair<string, int>> Sorted(Dictionary<string, int> counts) =>
            counts.OrderByDescending(c => c.Value).ThenBy(c => c.Key, StringComparer.Ordinal);

        static void Section(StringBuilder s, string title, Dictionary<string, int> counts)
        {
            if (counts.Count == 0) return;
            s.Append($"most frequent {title} ({counts.Count} different):\n");
            foreach (var (text, count) in Sorted(counts).Take(MostFrequent)) s.Append($"  {count} x {Cell(text)}\n");
        }

        static string Cell(string text) => text.Replace('\t', ' ').Replace("\r\n", " ").Replace('\n', ' ').Trim();
    }
}
