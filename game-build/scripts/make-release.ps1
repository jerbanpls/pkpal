# SPDX-License-Identifier: GPL-3.0-or-later
# Packs the player zip (release model b: no game code or data in it; the player's PC lifts and links pkp.exe from their own dump).
# Everything built from this repository is taken from the given build outputs and the checkout; the unchanged third-party files (Zig,
# embedded Python, FSR 3 / Streamline DLLs and their licences) come from fetch_parts.py, pinned by address, size and sha256.
# One zip: PKPal-<v>-windows-x64.zip, folder PKPal-<v>/ with PKPal.exe.
#   python3 tools\kbm_icons.py; python3 -I game-build\scripts\fetch_parts.py windows-x64 work\parts
#   pwsh game-build\scripts\make-release.ps1 -Version 1.0.0 -Parts work\parts -RtDir game-build\build\rtdll `
#        -Launcher launcher\target\release\pkpal.exe -Harness work\rel\harness -Crates work\licenses\THIRD_PARTY_CRATES.txt -Out work\rel
param(
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$Parts,      # fetch_parts.py's folder (the third-party files)
    [Parameter(Mandatory)][string]$RtDir,      # folder with pkp_rt.dll, pkp_rt.lib, libusb-1.0.dll and the astcdec DLLs (game-build, PKP_RT_DLL=ON PKP_RELEASE=ON)
    [Parameter(Mandatory)][string]$Launcher,   # pkpal.exe (launcher, cargo build --release -p pkpal)
    [Parameter(Mandatory)][string]$Harness,    # self-contained spirv_harness publish folder
    [Parameter(Mandatory)][string]$Crates,     # THIRD_PARTY_CRATES.txt (the release workflow's licenses job: cargo about, launcher/about.hbs)
    [string]$PgoTools,                         # the optimized build's profile tools (build-pgo-tools.sh <out>, its windows-x64 folder)
    [Parameter(Mandatory)][string]$Out
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$name = "PKPal-$Version"
$Out = (New-Item -ItemType Directory -Force $Out).FullName   # recomp.files is cut from full paths
$stage = Join-Path $Out 'stage'
$pkg = Join-Path $stage $name
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null

# the third-party files, already in the package's layout
Copy-Item -Recurse (Resolve-Path $Parts).Path $pkg

function Put([string]$from, [string]$to) {
    $dst = Join-Path $pkg $to
    New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
    Copy-Item -Force $from $dst
}
function Mirror([string]$from, [string]$to, [string[]]$exclude = @()) {
    $dst = Join-Path $pkg $to
    if (Test-Path $dst) { Remove-Item -Recurse -Force $dst }
    New-Item -ItemType Directory -Force $dst | Out-Null
    $src = (Resolve-Path $from).Path
    Get-ChildItem $src -Recurse -File | Where-Object {
        $rel = $_.FullName.Substring($src.Length + 1)
        -not ($exclude | Where-Object { $rel -like $_ })
    } | ForEach-Object {
        $t = Join-Path $dst $_.FullName.Substring($src.Length + 1)
        New-Item -ItemType Directory -Force (Split-Path -Parent $t) | Out-Null
        Copy-Item $_.FullName $t
    }
}

# built here
Put (Join-Path $RtDir 'pkp_rt.dll') 'pkp_rt.dll'
Put (Join-Path $RtDir 'pkp_rt.lib') 'tools\build\sdk\pkp_rt.lib'
# libusb 1.0.30, unchanged official build (runtime/cmake/gfx_deps.cmake copies it next to pkp_rt.dll): SDL loads it by name for
# controllers it reaches over USB, so it sits next to pkp.exe, ahead of any other libusb-1.0.dll on PATH.
Put (Join-Path $RtDir 'libusb-1.0.dll') 'libusb-1.0.dll'
Put "$root\runtime\third_party\libusb\COPYING" 'licenses\LICENSE.libusb.LGPL-2.1.txt'
# the ASTC decoder the runtime loads, one per instruction set (tools/textures, astc-encoder 5.7.0)
$dec = @(Get-ChildItem $RtDir -Filter 'astcdec-*-shared.dll')
if ($dec.Count -ne 3) { throw "expected three astcdec DLLs in $RtDir, found $($dec.Count)" }
$dec | ForEach-Object { Put $_.FullName $_.Name }
Put $Launcher 'PKPal.exe'
Mirror $Harness 'tools\harness' @('*.pdb')
# from the checkout
Put "$root\game-build\src\pkp_rt_api.h" 'tools\build\sdk\pkp_rt_api.h'
Put "$root\game-build\src\pkp_stub.cpp" 'tools\build\sdk\pkp_stub.cpp'
Put "$root\game-build\res\pkp.manifest" 'tools\build\sdk\pkp.manifest'
Put "$root\game-build\res\pkp.rc" 'tools\build\sdk\pkp.rc'
Put "$root\runtime\assets\fonts\DejaVuSans.ttf" 'fonts\DejaVuSans.ttf'
Mirror "$root\work\assets\kenney_input_prompts\Keyboard & Mouse\Default" 'assets\kbm_icons'   # tools/kbm_icons.py
foreach ($f in 'pkp_build.py', 'pkp_guard.py', 'zig_libs.py', 'dump_hashes.json', 'fetch_dlss.py') { Put "$root\game-build\release_b\$f" "tools\build\$f" }
# the optimized build (pkp_build.py --optimize); the launcher offers it only with pgo\tools (llvm-profdata, the profile runtime; gamebuild.rs can_optimize)
foreach ($f in 'pkp_pgo.py', 'profile_writer.cpp', 'session.nxs') { Put "$root\game-build\release_b\pgo\$f" "tools\build\pgo\$f" }
if ($PgoTools) {
    foreach ($f in 'llvm-profdata.exe', 'libclang_rt.profile.a') {
        if (-not (Test-Path (Join-Path $PgoTools $f))) { throw "no $f in $PgoTools" }
        Put (Join-Path $PgoTools $f) "tools\build\pgo\tools\$f"
    }
}
function Readme([string]$launcherName) {
    (Get-Content -Raw "$root\game-build\release_b\README.txt").Replace('@VERSION@', $Version).Replace('@LAUNCHER@', $launcherName) | Set-Content -NoNewline (Join-Path $pkg 'README.txt')
}
Readme 'PKPal.exe'
Put "$root\game-build\release_b\BUNDLED_TOOLS.txt" 'licenses\BUNDLED_TOOLS.txt'
# licence texts and notices (those of Zig, Python, FSR 3 and Streamline came with $Parts)
foreach ($d in 'tools\release\licenses', 'tools\shaders\licenses') {
    Get-ChildItem "$root\$d" -File | ForEach-Object { Put $_.FullName "licenses\$($_.Name)" }
}
Put "$root\runtime\THIRD_PARTY_NOTICES.md" 'licenses\THIRD_PARTY_NOTICES.md'
Put "$root\recomp\THIRD_PARTY.md" 'licenses\THIRD_PARTY_RECOMP.md'
Put "$root\CREDITS.md" 'licenses\CREDITS.md'
Put $Crates 'licenses\THIRD_PARTY_CRATES.txt'
Put "$root\LICENSE" 'LICENSE.txt'
# what RecompLauncher reads at the top of a release (its docs/DEVELOPERS.md): which launcher file to start, the saves to back up
Put "$root\game-build\release_b\recomplauncher.json" 'recomplauncher.json'
Put "$root\CHANGELOG.md" 'CHANGELOG.txt'
Put "$root\tools\shaders\ampere\extract_corpus.py" 'tools\shaders\extract_corpus.py'
Mirror "$root\runtime\assets\prompts" 'assets\prompts'   # button prompt icon pack prompt_icons.pak (Kenney CC0, licence in the folder)
Put "$root\recomp\LICENSE" 'tools\build\recomp\LICENSE'
Mirror "$root\recomp\nxrecomp" 'tools\build\recomp\nxrecomp' @('*__pycache__*', '*.pyc')
Mirror "$root\recomp\include\nxrecomp" 'tools\build\recomp\include\nxrecomp'
foreach ($f in 'CMakeLists.txt', 'config.py', 'main.sites') { Put "$root\recomp\games\pkp\$f" "tools\build\recomp\games\pkp\$f" }
# what the package ships under tools\build\recomp: pkp_build.py stamps a build by these files only, so a file an older release
# left in an updated install (an update never removes one) does not change the stamp
$recompDir = Join-Path $pkg 'tools\build\recomp'
$shipped = Get-ChildItem $recompDir -Recurse -File | ForEach-Object { $_.FullName.Substring($recompDir.Length + 1).Replace('\', '/') } | Sort-Object
[IO.File]::WriteAllText((Join-Path $pkg 'tools\build\recomp.files'), (($shipped -join "`n") + "`n"))

# never ship anything from a game dump, a shader cache built from the game, saves or keys
$bad = Get-ChildItem $pkg -Recurse -Force | Where-Object {
    $_.Name -match '\.(nso|nro|nca|nsp|xci|nup|spv|keys|bin)$' -or $_.Name -in 'exefs', 'romfs', 'shader_cache', 'save', 'saves', 'main', 'pkp.exe', 'pkp.ini' -or
    $_.FullName -match '\\updates\\'
}
if ($bad) { $bad | ForEach-Object { Write-Error "game-derived or private file in the package: $($_.FullName)" -ErrorAction Continue }; throw 'package check failed' }

function Zip([string]$zipName) {
    $zip = Join-Path $Out $zipName
    if (Test-Path $zip) { Remove-Item -Force $zip }
    [IO.Compression.ZipFile]::CreateFromDirectory($pkg, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)
    Write-Host "wrote $zip ($([math]::Round((Get-Item $zip).Length / 1MB)) MiB)"
}

Zip "$name-windows-x64.zip"
