# SPDX-License-Identifier: GPL-3.0-or-later
# Captures live SteamOS gamescope screenshots from Legolas and Decky via PipeWire
# and saves them to the output directory (default: work\shots\<timestamp>).
param(
    [string]$OutDir = "",
    [string[]]$Hosts = @("legolas", "steamdeck")
)

$ErrorActionPreference = "Stop"
if (-not $OutDir) {
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $OutDir = Join-Path (Split-Path $PSScriptRoot -Parent) "work\shots\$stamp"
}
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null

$remoteSh = @'
#!/bin/sh
export XDG_RUNTIME_DIR=/run/user/1000
NID=$(pw-cli ls Node 2>/dev/null | awk '/id /{id=$2} /gamescope/{gsub(/,/,"",id); print id; exit}')
rm -f /tmp/pw_shot.png
if [ -n "$NID" ]; then
  timeout 6 gst-launch-1.0 -q pipewiresrc path="$NID" num-buffers=1 ! videoconvert ! pngenc ! filesink location=/tmp/pw_shot.png 2>/tmp/pw.err || true
fi
if [ -s /tmp/pw_shot.png ]; then
  ls -lh /tmp/pw_shot.png
  exit 0
fi
cat /tmp/pw.err 2>/dev/null
exit 1
'@ -replace "`r`n", "`n"
$b64 = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($remoteSh))

foreach ($h in $Hosts) {
    $dst = Join-Path $OutDir "$h.png"
    Write-Host "Capturing $h..."
    ssh $h "echo '$b64' | base64 -d | sh"
    if ($LASTEXITCODE -eq 0) {
        scp "${h}:/tmp/pw_shot.png" $dst | Out-Null
        Write-Host "Saved $dst"
    } else {
        Write-Warning "Failed to capture screenshot on $h"
    }
}
