# SPDX-License-Identifier: AGPL-3.0-only
# Opt-in pack step: copies the Elegoo printer web pages (elegoolink lan_service_web / cloud_service_web) of a
# locally installed official ElegooSlicer into an install tree, replacing the ones download_web_dep fetched
# from the public elegoo-fdm-web release. The official install can carry newer pages than the newest public
# release. These pages are Elegoo's: the elegoo-fdm-web repository publishes them without a license, so they
# are never committed here; only ship them if you are fine with that (see docs/guide/install.md).
# Usage: scripts\use_official_web_pages.ps1 [-From "C:\Program Files\ElegooSlicer"] [-To build\pkg]
param([string]$From = "$env:ProgramFiles\ElegooSlicer", [string]$To = "$PSScriptRoot\..\build\pkg")
$ErrorActionPreference = 'Stop'
$rel = 'resources\plugins\elegoolink\web'
foreach ($page in 'lan_service_web', 'cloud_service_web') {
    $src = Join-Path $From "$rel\$page"
    $dst = Join-Path $To "$rel\$page"
    if (-not (Test-Path "$src\index.html")) { throw "$src\index.html not found (is the official ElegooSlicer installed there?)" }
    if (-not (Test-Path $dst)) { throw "$dst not found (run cmake --install first)" }
    Remove-Item -Recurse -Force "$dst\*"
    Copy-Item -Recurse "$src\*" $dst
    Write-Host "$page <- $src ($((Get-Item "$src\index.html").LastWriteTime.ToString('yyyy-MM-dd')))"
}
