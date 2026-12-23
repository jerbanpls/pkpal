// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
using System;
using System.IO;
using System.Text;
using System.Threading;

namespace SpirvHarness
{
    static class Program
    {
        const int Done = 0, NoOutput = 1, WrongUse = 2, Failed = 3;

        /// The translator recurses deeply. Windows gives a thread 1.5 MB by default, Linux 8 MB: the same for all, so that a block
        /// ends the same way everywhere.
        public const int StackSize = 16 << 20;

        static int Main(string[] args)
        {
            // UTF-8 on every system; Windows would take the console's code page
            Console.SetOut(Utf8Writer(Console.OpenStandardOutput()));
            Console.SetError(Utf8Writer(Console.OpenStandardError()));

            int exit = Failed;
            Thread main = new(() => exit = Run(args), StackSize);
            main.Start();
            main.Join();
            return exit;
        }

        static StreamWriter Utf8Writer(Stream s) => new(s, new UTF8Encoding(false)) { AutoFlush = true };

        static int Run(string[] args)
        {
            CommandLine line = new(args);
            if (line.Help)
            {
                Console.WriteLine(CommandLine.Usage);
                return Done;
            }
            RunLog log = null;
            try
            {
                log = new RunLog(line.OutFolder, args);
                AppDomain.CurrentDomain.UnhandledException += (_, e) => log.Error($"crashed: {e.ExceptionObject}");
                switch (line.Mode)
                {
                    case "--batch" when line.Corpus != null && line.OutFolder != null:
                        new CorpusRun(line, log).Run(line.Corpus);
                        return Done;
                    case "--serve" when line.OutFolder != null:
                        return Serve(new CorpusRun(line, log), log);
                    case not ("--batch" or "--serve") when line.Block is var (code, control):
                        return SingleBlock.Run(line, code, control) ? Done : NoOutput;
                    default:
                        log.Error(CommandLine.Usage);
                        return WrongUse;
                }
            }
            catch (Exception e)
            {
                if (log != null) log.Error($"failed: {e}");
                else Console.Error.WriteLine($"failed: {e}");
                return Failed;
            }
        }

        static int Serve(CorpusRun run, RunLog log)
        {
            using StreamReader input = new(Console.OpenStandardInput(), Encoding.UTF8);
            while (input.ReadLine()?.Trim() is string corpus && corpus != "quit")
            {
                if (corpus.Length == 0) continue;
                try
                {
                    run.Run(corpus);
                }
                catch (Exception e)
                {
                    log.Error($"failed: {e}");
                    Console.WriteLine("chunk failed");
                    return Failed;
                }
                Console.WriteLine("chunk done");
            }
            return Done;
        }
    }
}
