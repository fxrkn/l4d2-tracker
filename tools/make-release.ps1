# Builds the tracker and packs a release zip: release\l4d2-tracker-<version>.zip
#   powershell -ExecutionPolicy Bypass -File tools\make-release.ps1
# The zip holds only the program: the exe, themes, locales and features. Never config.ini (your API key),
# tracker.db or anything else from bin\. The version comes from src\version.h.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$header = [IO.File]::ReadAllText((Join-Path $root 'src\version.h'))
if ($header -notmatch '#define TRACKER_VERSION "([^"]+)"') { throw 'TRACKER_VERSION not found in src\version.h' }
$version = $Matches[1]

& cmd /c "`"$root\build.bat`""
if ($LASTEXITCODE -ne 0) { throw 'build.bat failed' }

$name = "l4d2-tracker-$version"
$out = Join-Path $root 'release'
$stage = Join-Path $out $name
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

$bin = Join-Path $root 'bin'
Copy-Item (Join-Path $bin 'l4d2-tracker.exe') $stage
# Themes and languages from the repo (bin\ may hold extra files of yours); features from bin\ (built helpers)
foreach ($dir in 'themes', 'locales') { Copy-Item (Join-Path $root $dir) $stage -Recurse }
Copy-Item (Join-Path $bin 'features') $stage -Recurse
Copy-Item (Join-Path $root 'LICENSE') $stage
Copy-Item (Join-Path $root 'THIRD-PARTY-NOTICES.txt') $stage   # Dear ImGui and nlohmann/json are built into the exe

$zip = Join-Path $out "$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip
Get-ChildItem $stage -Recurse -File | ForEach-Object { $_.FullName.Substring($stage.Length + 1) }
"-> $zip"
