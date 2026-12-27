// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading;

namespace SpirvHarness
{
    /// Translates corpora: N workers take block after block, the calling thread watches the time limit.
    sealed class CorpusRun
    {
        const int TimeLimitMs = 60_000, WatchMs = 500, ReportEvery = 500;

        readonly string _out, _reflectCorpus;
        readonly int _jobs, _limit;
        readonly bool _oneFile;
        readonly TranslatorSettings _settings;
        readonly Validator _validator;
        readonly RunLog _log;

        // the state of the corpus at work
        List<Block> _blocks;
        ResultsTable _table;
        OutputFile _modules;   // null: a file per block
        Work[] _lanes;
        int _next, _busyLanes;
        long _clock;
        Exception _failure;
        readonly ManualResetEventSlim _over = new();

        /// A block a lane is busy with. Worker and watcher both may want to end it: the one that claims it writes the row.
        sealed class Work(Block block, long startedAt)
        {
            int _claimed;
            public readonly Block Block = block;
            public readonly long StartedAt = startedAt;
            public bool Claim() => Interlocked.Exchange(ref _claimed, 1) == 0;
        }

        public CorpusRun(CommandLine line, RunLog log)
        {
            _out = line.OutFolder;
            _reflectCorpus = line.ReflectCorpus;
            _jobs = line.Jobs;
            _limit = line.Limit;
            _oneFile = line.OneFile;
            _settings = line.Translator;
            _validator = line.Validator is string tool ? new Validator(tool, line.TargetEnv, _jobs) : null;
            if (_oneFile && _validator != null) throw new ArgumentException("--one-file needs --no-val: the validator reads files");
            _log = log;
        }

        /// Throws when the run as a whole fails.
        public void Run(string corpus)
        {
            Directory.CreateDirectory(_out);   // the caller may have removed it since the last corpus
            _blocks = Corpus.Load(corpus, _reflectCorpus);
            if (_limit > 0 && _blocks.Count > _limit) _blocks.RemoveRange(_limit, _blocks.Count - _limit);
            _log.Step($"{_blocks.Count} blocks loaded, {_jobs} jobs");

            long start = Stopwatch.GetTimestamp();
            using (_modules = _oneFile ? new OutputFile(_out) : null)
            using (_table = new ResultsTable(Path.Combine(_out, "results.tsv")))
            {
                TranslateAll();
                string summary = _table.Summary(Stopwatch.GetElapsedTime(start));
                File.WriteAllText(Path.Combine(_out, "summary.txt"), summary);
                Console.Write(summary);
            }
            _log.Step($"finished, {_blocks.Count} blocks");
        }

        void TranslateAll()
        {
            _next = -1;
            _busyLanes = Math.Min(_jobs, _blocks.Count);
            if (_busyLanes == 0) return;
            _lanes = new Work[_busyLanes];
            _over.Reset();
            for (int i = 0; i < _lanes.Length; i++) StartWorker(i);

            long before = Environment.TickCount64;
            while (!_over.Wait(WatchMs))
            {
                // A phone freezes the app now and then: a long gap was sleep, not work, and must not use up the limit.
                long now = Environment.TickCount64;
                long clock = _clock + Math.Min(now - before, 2 * WatchMs);
                Volatile.Write(ref _clock, clock);
                before = now;
                for (int i = 0; i < _lanes.Length; i++)
                {
                    Work work = Volatile.Read(ref _lanes[i]);
                    if (work == null || clock - work.StartedAt < TimeLimitMs || !work.Claim()) continue;
                    // the stuck thread cannot be stopped: it keeps its block, another one takes over the lane
                    Finish(work.Block, BlockResult.TimedOut(TimeLimitMs));
                    StartWorker(i);
                }
            }
            if (_failure != null) throw new IOException($"the run cannot go on: {_failure.Message}", _failure);
        }

        /// A background thread: a stuck one does not keep the program from ending.
        void StartWorker(int lane) => new Thread(() => WorkOn(lane), Program.StackSize) { IsBackground = true }.Start();

        void WorkOn(int lane)
        {
            try
            {
                while (Volatile.Read(ref _failure) == null)
                {
                    int i = Interlocked.Increment(ref _next);
                    if (i >= _blocks.Count) break;
                    Work work = new(_blocks[i], Volatile.Read(ref _clock));
                    Volatile.Write(ref _lanes[lane], work);
                    BlockResult result = Translate(work.Block);
                    if (!work.Claim()) return;   // too late: the row is written and the lane has another worker
                    Finish(work.Block, result);
                }
            }
            catch (Exception e)
            {
                Fail(e);
            }
            Volatile.Write(ref _lanes[lane], null);
            if (Interlocked.Decrement(ref _busyLanes) == 0) _over.Set();
        }

        BlockResult Translate(Block block)
        {
            try
            {
                string compilerOutput = block.CompilerOutput != null && Blobs.Exists(block.CompilerOutput) ? block.CompilerOutput : null;
                return BlockTranslator.Translate(Blobs.Read(block.Code), Blobs.Read(block.Control), compilerOutput, _settings);
            }
            catch (Exception e)
            {
                return BlockResult.Fault(e);
            }
        }

        /// First the complete module, then the row: a row is what makes a block count as done.
        void Finish(Block block, BlockResult result)
        {
            if (result.Output != null && _modules != null)
            {
                _modules.Add(block.Hash, result.Output);
            }
            else if (result.Output != null)
            {
                string file = Path.Combine(_out, block.Hash + ".spv");
                result.Output.WriteTo(file);
                if (_validator?.Check(file) is string complaint) result.MarkInvalid(complaint);
            }
            int done = _table.Add(block, result);
            if (done == 1) _log.Step($"first block done ({result.Status})");
            if (done % ReportEvery == 0)
            {
                _log.Step($"{done}/{_blocks.Count}");
                Console.WriteLine($"  {done}/{_blocks.Count}");
            }
        }

        void Fail(Exception e)
        {
            Interlocked.CompareExchange(ref _failure, e, null);
            _over.Set();
        }
    }
}
