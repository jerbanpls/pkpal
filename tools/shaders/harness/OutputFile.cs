// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using Microsoft.Win32.SafeHandles;
using System;
using System.IO;
using System.Text;
using System.Threading;

namespace SpirvHarness
{
    /// Every module of a run in one file, blocks.spv, and where each lies in blocks.tsv (hash, offset, bytes). A virus scanner reads
    /// each new file: with a file per block that was a quarter of the work on a small Windows PC.
    sealed class OutputFile : IDisposable
    {
        readonly SafeFileHandle _modules;
        readonly FileStream _places;   // unbuffered, as ResultsTable
        readonly Lock _lock = new();
        long _end;

        public OutputFile(string folder)
        {
            _modules = File.OpenHandle(Path.Combine(folder, "blocks.spv"), FileMode.Create, FileAccess.Write, FileShare.Read);
            _places = new FileStream(Path.Combine(folder, "blocks.tsv"), FileMode.Create, FileAccess.Write, FileShare.ReadWrite, bufferSize: 0);
            _places.Write("hash\toffset\tbytes\n"u8);
        }

        /// First the whole module, then its row.
        public void Add(string hash, ShaderOutput module)
        {
            long at = Interlocked.Add(ref _end, module.Size) - module.Size;
            module.WriteTo(_modules, at);
            byte[] row = Encoding.UTF8.GetBytes($"{hash}\t{at}\t{module.Size}\n");
            lock (_lock) _places.Write(row);
        }

        public void Dispose()
        {
            _modules.Dispose();
            _places.Dispose();
        }
    }
}
