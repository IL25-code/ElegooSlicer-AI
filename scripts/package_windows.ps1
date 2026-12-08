# SPDX-License-Identifier: AGPL-3.0-only
# Makes the ElegooSlicer AI installer from a finished build (scripts/build_windows.sh): .mo translations,
# release MCP adapter + Claude Desktop extension (.mcpb), a clean install tree build\pkg, then NSIS.
# Needs Rust (cargo) and Node.js (npx) on PATH. Usage (PowerShell): scripts\package_windows.ps1
$ErrorActionPreference = 'Stop'
Set-Location (Resolve-Path "$PSScriptRoot\..")
$repo = (Get-Location).Path
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -version '[17,18)' -property installationPath
$env:PATH = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;$env:PATH"

cmd /c scripts\run_gettext.bat
if ($LASTEXITCODE) { throw 'run_gettext.bat failed' }
# before cmake --install: it copies the adapter and the .mcpb made here
& tools\connector\pack.ps1
$pkg = "$repo\build\pkg"
if (Test-Path $pkg) { Remove-Item -Recurse -Force $pkg }
cmake --install build --config Release --prefix $pkg
if ($LASTEXITCODE) { throw 'cmake --install failed' }

$inc = Get-Content version.inc -Raw
$version = ([regex]'ELEGOOSLICER_SHORT_VERSION "([\d.]+)"').Match($inc).Groups[1].Value + '.' +
           ([regex]'set\(BUILD_NUMBER "(\d+)"\)').Match($inc).Groups[1].Value
# the repo's makensis 3.08: package.nsi needs its nsProcess plugin
& tools\NSIS\makensis.exe /V2 "/DPRODUCT_VERSION=$version" "/DINSTALL_PATH=$pkg" package.nsi
if ($LASTEXITCODE) { throw 'makensis failed' }

Get-FileHash -Algorithm SHA256 "$repo\build\ElegooSlicer_AI_Windows_Installer_V$version.exe",
    "$repo\build\connector\ElegooSlicer-AI.mcpb" |
    ForEach-Object { '{0}  {1} ({2:N0} bytes)' -f $_.Hash.ToLower(), $_.Path, (Get-Item $_.Path).Length }
