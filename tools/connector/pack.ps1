# SPDX-License-Identifier: AGPL-3.0-only
# Builds ElegooSlicer-AI.mcpb, the Claude Desktop extension: the release adapter plus manifest.json and
# the app icon, packed with the official mcpb CLI. Usage: tools\connector\pack.ps1 [-OutDir build\connector]
param([string]$OutDir = "$PSScriptRoot\..\..\build\connector")
$ErrorActionPreference = 'Stop'
$repo    = Resolve-Path "$PSScriptRoot\..\.."
$adapter = "$repo\tools\aislicer-mcp"

cargo build --release --manifest-path "$adapter\Cargo.toml"
if ($LASTEXITCODE -ne 0) { throw "cargo build failed" }

$stage = Join-Path $OutDir 'stage'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force "$stage\server" | Out-Null
Copy-Item "$PSScriptRoot\manifest.json" $stage
# icon.png: resources\images\ElegooSlicer_gradient.svg (the ElegooSlicer_128px.png logo) drawn at 512 x 512.
Copy-Item "$PSScriptRoot\icon.png" "$stage\icon.png"
Copy-Item "$adapter\target\release\aislicer-mcp.exe" "$stage\server\"
Copy-Item "$repo\LICENSE.txt" "$stage\LICENSE.txt"

$out = Join-Path (Resolve-Path $OutDir) 'ElegooSlicer-AI.mcpb'
npx --yes @anthropic-ai/mcpb@2.1.2 validate "$stage\manifest.json"
if ($LASTEXITCODE -ne 0) { throw "mcpb validate failed" }
npx --yes @anthropic-ai/mcpb@2.1.2 pack $stage $out
if ($LASTEXITCODE -ne 0) { throw "mcpb pack failed" }
Write-Host "Packed $out"
