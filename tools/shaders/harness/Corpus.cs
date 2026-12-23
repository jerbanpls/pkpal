// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace SpirvHarness
{
    /// A distinct block of a corpus. Code, Control and CompilerOutput are names for Blobs.Read; CompilerOutput may be null.
    sealed record Block(string Hash, string Group, string Uses, string Code, string Control, string CompilerOutput);

    /// Reads which blocks a corpus folder holds.
    static class Corpus
    {
        const string UniqueTable = "unique.tsv", ManifestTable = "manifest.tsv";

        // manifest.tsv has fixed columns
        const int ManifestHash = 10, ManifestCode = 11, ManifestControl = 12;

        public static List<Block> Load(string folder, string reflectFolder)
        {
            if (!Directory.Exists(folder)) throw new DirectoryNotFoundException($"no corpus folder {folder}");
            // the extractor's folder can also hold a manifest.tsv, with other columns
            bool extracted = File.Exists(Path.Combine(folder, UniqueTable))
                && (Directory.Exists(Path.Combine(folder, "pack")) || Directory.Exists(Path.Combine(folder, "code")));
            return extracted ? ReadUnique(folder) : ReadManifests(folder, reflectFolder);
        }

        static List<Block> ReadUnique(string folder)
        {
            string table = Path.Combine(folder, UniqueTable);
            List<Block> blocks = new();
            HashSet<string> seen = new();
            Dictionary<string, int> columns = null;
            foreach (string line in File.ReadLines(table))
            {
                string[] row = line.Split('\t');
                if (columns == null)
                {
                    columns = row.Select((name, i) => (name, i)).ToDictionary(c => c.name, c => c.i);
                    continue;
                }
                if (line.Length == 0) continue;

                string Cell(string name) => columns.TryGetValue(name, out int i) && i < row.Length ? row[i] : "";
                string Piece(string kind, string file)
                {
                    string reference = Cell(kind + "_ref");
                    if (reference.Length > 0) return PackPiece(folder, reference, kind);
                    return file.Length > 0 ? Path.Combine(folder, kind, file + ".bin") : null;
                }

                string hash = Cell("code_sha1_16");
                if (hash.Length == 0) throw new InvalidDataException($"{table}: a row without code_sha1_16: {line}");
                if (!seen.Add(hash)) continue;
                blocks.Add(new Block(hash, Cell("stage"), Cell("occurrences"),
                    Piece("code", hash), Piece("ctrl", Cell("first_ctrl")), Piece("glslc", Cell("first_glslc"))));
            }
            return blocks;
        }

        /// NAME:OFFSET:LENGTH as Blobs reads it.
        static string PackPiece(string folder, string reference, string kind)
        {
            string[] parts = reference.Split(':');
            if (parts.Length != 3) throw new InvalidDataException($"{folder}: {reference} is no NAME:OFFSET:LENGTH");
            return $"{Path.Combine(folder, "pack", parts[0] + "." + kind)}|{parts[1]}|{parts[2]}";
        }

        static List<Block> ReadManifests(string folder, string reflectFolder)
        {
            Dictionary<string, string> compilerOutput = reflectFolder == null
                ? new()
                : ReadUnique(reflectFolder).ToDictionary(b => b.Hash, b => b.CompilerOutput);
            List<Block> blocks = new();
            Dictionary<string, int> uses = new();
            foreach (string manifest in Manifests(folder))
            {
                string home = Path.GetDirectoryName(manifest), group = Path.GetRelativePath(folder, home);
                foreach (string line in File.ReadLines(manifest).Skip(1))
                {
                    if (line.Length == 0) continue;
                    string[] row = line.Split('\t');
                    if (row.Length <= ManifestControl) throw new InvalidDataException($"{manifest}: a row with {row.Length} columns: {line}");
                    string hash = row[ManifestHash];
                    if (!uses.TryAdd(hash, 1))
                    {
                        uses[hash]++;
                        continue;
                    }
                    blocks.Add(new Block(hash, group, "", Path.Combine(home, row[ManifestCode]), Path.Combine(home, row[ManifestControl]),
                        compilerOutput.GetValueOrDefault(hash)));
                }
            }
            return blocks.ConvertAll(b => b with { Uses = uses[b.Hash].ToString() });
        }

        /// In the byte order of the relative path with '/', the same on every system.
        static IEnumerable<string> Manifests(string folder)
        {
            EnumerationOptions all = new()
            {
                RecurseSubdirectories = true,
                IgnoreInaccessible = false,
                AttributesToSkip = 0,
                MatchCasing = MatchCasing.CaseSensitive,
            };
            return Directory.GetFiles(folder, ManifestTable, all)
                .OrderBy(f => Encoding.UTF8.GetBytes(Path.GetRelativePath(folder, f).Replace(Path.DirectorySeparatorChar, '/')),
                    Comparer<byte[]>.Create((a, b) => a.AsSpan().SequenceCompareTo(b)));
        }
    }
}
