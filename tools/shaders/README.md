# tools/shaders: Maxwell to SPIR-V translation harness

Offline harness that turns Maxwell (SM 5.3) shader machine code into SPIR-V with two independent translators, validates
every output with `spirv-val`, and compares them. Written to run on the game's shader blobs once the dump exists; until
then it is tested on a stand-in corpus of real Maxwell binaries.

| Translator | Source | Output | Role |
|---|---|---|---|
| Ryujinx `Ryujinx.Graphics.Shader` (C#) | harness ported from SuperMarioWonderRecomp, built against `refs\ryubing` | SPIR-V directly | primary candidate; also writes `results.tsv`, the binding contract |
| smo-recomp `mx_translate.c` | copied from smo-recomp | GLSL, compiled to SPIR-V by the Vulkan SDK's `glslang` | second candidate, same inputs |

## Layout

| Path | What |
|---|---|
| `harness/` | C# console `spirv_harness` (single stage or `--batch`), `GpuAnswers.cs` (answers the translator's questions about the GPU), `translator/` (csproj that builds Ryujinx's translator from staged sources plus the `.patch` files) |
| `smo/` | `mx_translate.c/.h`, `mx_ops.h` (unmodified), `mx_batch.c` (parallel batch driver), `build.ps1` |
| `scripts/` | `setup_ryujinx.ps1` (stage Ryujinx sources), `apply_patch.py`, `dksh_to_corpus.py`, `corpus_to_mxs.py`, `build_corpus.py` |
| `oracle/` | `run_oracle.py` and `expected_sascha.json` |
| `corpus/sascha_dksh/` | 289 stand-in Maxwell binaries (`.dksh`) plus the build report |
| `licenses/` | licence texts of the borrowed code |
| `third_party/`, `build/` | git-ignored: staged Ryujinx sources, build output |

## Build

```powershell
powershell -File tools\shaders\scripts\setup_ryujinx.ps1          # copies 3 projects from refs\ryubing (never builds in refs\)
dotnet build tools\shaders\harness\SpirvHarness.csproj -c Release   # first restore ~2 min (an unreachable NuGet feed times out), then seconds
pwsh -File tools\shaders\smo\build.ps1                              # clang-cl + vcvars64, builds build\smo\mx_batch.exe
```

Needs .NET SDK 10, the Vulkan SDK (`spirv-val`, `glslang`; the oracle defaults to `C:\VulkanSDK\1.4.363.0\Bin`) and the
project venv (`tools\.venv`) for the scripts.

## Use

Input is a folder of extracted blocks in Wonder's layout: `manifest.tsv` (columns `id stage code_off code_size ctrl_off
ctrl_size program_start program_bytes const_off const_size code_sha1_16 code_file ctrl_file`), `code_<hash>.bin` (the code
block, SPH at `program_start`) and `ctrl_<hash>.bin` (the NVN control section; the harness reads +0x6f8/+0x6fc/+0x700
program length and constant data, +0x708 start, +0x714 stage, +0x748 work group, +0x754 shared memory).

```powershell
dotnet tools\shaders\build\bin\Release\net10.0\spirv_harness.dll --batch <corpus> --out <out> --jobs 8 [--host desktop|moltenvk] [--target-env vulkan1.3] [--no-retry]
dotnet tools\shaders\build\bin\Release\net10.0\spirv_harness.dll --serve --out <out> --jobs 8 [same options]   # one corpus folder per line on stdin
dotnet tools\shaders\build\bin\Release\net10.0\spirv_harness.dll <code.bin> <ctrl.bin> -o x.spv [--glsl]
```

`--serve` is `--batch` for each corpus folder named on its input, one per line (`quit` ends it), and prints `chunk done`
after each. It exists so a caller that translates a corpus in pieces pays the .NET start, the JIT and the thread pool ramp
once: the launcher's Set up runs it for a whole game's shaders, 7,000 blocks at a time.

`--one-file` writes every module of a corpus into one `blocks.spv`, with their places in `blocks.tsv` (hash, offset, bytes), in place of
a file each: tens of thousands of small files cost a small PC more time than their translation. It needs `--no-val`.

Output: `<hash>.spv`, `results.tsv` (hash, group, stage, status, spirv-val result, bound resources in Maxwell and Vulkan
terms, translator messages, draw-time queries) and `summary.txt`. The binding scheme is Ryujinx's Vulkan one (set 0
uniform buffers with binding 0 reserved for the support buffer, set 1 storage buffers, set 2 textures, set 3 images; see
`refs\SuperMarioWonderRecomp\docs\nvn\TRANSLATOR.md`, which also explains the `ok-retry` status).

Stand-in corpus to translator input: `scripts\dksh_to_corpus.py <dksh dir> --out <dir>` (DKSH to the layout above);
`scripts\corpus_to_mxs.py <corpus> --out <mxs dir>` (layout above to smo's stage files). The oracle does both itself.

### What it answers

- Host profile `--host desktop` (default): full precision, geometry shaders, float64. `--host moltenvk` is for a Mac (reduced precision, neither geometry shaders nor float64).
- Stage comes from the SPH (vertex, tessellation, geometry, pixel); compute also from control +0x714 = 5, so DKSH-derived blocks work.
- `spirv-val` target defaults to `vulkan1.3`; the executable is found through `VULKAN_SDK` or `PATH`.
- Extra post-pass: `OpCapability MultiViewport` when a module decorates `ViewportIndex` without a capability (`docs/debug/001.md`).
- Sources are staged into `third_party\` so `refs\` stays read-only.

## Stand-in corpus

Real Maxwell binaries, made from freely licensed sources: Sascha Willems' Vulkan GLSL samples (MIT, commit `1cbc8d87`) rewritten by
`scripts\build_corpus.py` into the GLSL dialect of devkitPro's `uam` (set numbers removed, push constants to a uniform
block, `gl_VertexIndex` to `gl_VertexID`, and so on) and compiled by `uam` 1.0.0 (built from the official release
tarball in WSL) to `.dksh` modules. 289 of 300 shaders compile (138 vertex, 138 fragment, 10 compute, 3 geometry); the
222 distinct code blocks are what the oracle counts. Caveat: deko3d's driver constant buffer layout differs from NVN's
(`uam` README: "Internal deko3d constbuf layout"), so texture handles sit at different words than in an NVN shader. That
is why smo's translator, which hard-codes NVN's `c[2]` handle table, fails 72 of 222 blocks on this corpus
("texture handle"); Ryujinx resolves them. The corpus shows that the plumbing and instruction coverage work; the pass-rate
comparison that decides the translator must be redone on the real game shaders.

## Oracle

```powershell
$env:VULKAN_SDK='C:\VulkanSDK\1.4.363.0'
tools\.venv\Scripts\python.exe tools\shaders\oracle\run_oracle.py --dksh tools\shaders\corpus\sascha_dksh --out work\corpus\shaders_oracle_dksh --expect tools\shaders\oracle\expected_sascha.json
```

Runs both translators, re-validates every `.spv` itself with `spirv-val --target-env vulkan1.3`, prints per-stage counts
and an agreement table, and exits 0 only when the totals equal the locked baseline and the independent validation
count equals what each translator claimed. Current result: 222 blocks; Ryujinx 222 valid (206 first try, 16 after the
DebugMode retry); smo 135 valid (87 not translated, 72 of them texture handles, see the corpus caveat). About 8 s.

## Provenance and licences

| Files | From | Licence |
|---|---|---|
| `harness/translator/Ryujinx.Graphics.Shader.csproj`, `spirv-else-if.patch`, `spirv-fmz.patch` | SuperMarioWonderRecomp `tools/maxwell/` | MIT, Copyright (c) 2026 BelmanteGu (`licenses/LICENSE.SuperMarioWonderRecomp.MIT`); the project file extended here |
| `harness/*.cs`, `harness/*.csproj`, the other patches of `harness/translator/`, `scripts/apply_patch.py` | this project (the patches hold lines of Ryujinx as context) | GPL-3.0-or-later; Ryujinx lines MIT (`licenses/LICENSE.Ryubing.MIT`) |
| staged `third_party/ryubing` (not committed) | Ryubing, Codeberg archive `a82350bb77`, via `refs\ryubing` | MIT (`licenses/LICENSE.Ryubing.MIT`) |
| `smo/mx_translate.c`, `mx_translate.h`, `mx_ops.h` | smo-recomp `runtime/gfx/` | GPL-3.0 (`licenses/LICENSE.smo-recomp.GPL-3.0`), unmodified |
| `smo/mx_batch.c`, `scripts/corpus_to_mxs.py` | derived from smo-recomp `tests/mx_all.c`, `tests/check_all_shaders.py` | GPL-3.0 |
| `corpus/sascha_dksh/*.dksh` | compiled from SaschaWillems/Vulkan GLSL by `uam` 1.0.0 | sources MIT (Sascha Willems); `uam` is zlib-style plus Mesa MIT; output carries the source licence |
| `ampere/decoder/*.cs` (decode rules) | inverted from Mesa NAK `src/nouveau/compiler/nak/sm70_encode.rs` (no code copied); gaps filled by nvdisasm bit probing (`ampere/probe`) | MIT, Copyright © 2022 Collabora, Ltd. (`licenses/LICENSE.mesa-nak.MIT`) |

## Changes for the NVN back end (S4d)

- `harness/translator/spirv-pixld-*.patch` (five files): PIXLD.MY_INDEX reads `gl_SampleID` (new `IoVariable.SampleId`), `gl_PerVertex` declares `ClipDistance[7]`. Before the patch 33,361 of 33,744 pixel blocks hit "Shader instruction Pixld is not implemented"; after it none do.
- `GpuAnswers.cs`: the host profile reports no fragment shader interlock, so no module needs `SPV_EXT_fragment_shader_interlock`.
- `scripts/make_code_corpus.py <corpus> --out <dir> [--verify <results dir>]`: collapses the 67,506-block survey corpus to the 13,016 distinct code blocks, keyed by the first 16 hex digits of sha1(code). `--verify` checks that blocks sharing code gave identical SPIR-V (9,750 groups, 0 differ).

## Cache completeness (S40)

- `scripts/gap_corpus.py <romfs> --cache <spirv dir> --out <dir> [--programs programs.bin] [--all]`: scans the game files the way the
  setup tool does (MaterialArchive.arc and every pak MTRL asset, read from the paks, not from retrotool output) and writes the blocks
  the cache lacks as a `--batch` corpus plus `gap_report.json`. The survey corpus had missed 85 gun fragment blocks (328 programs)
  because retrotool stopped part way through one of the paks.
