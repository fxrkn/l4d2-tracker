# Builds the tracker and packs the release zips:
#   release\l4d2-tracker-<version>.zip    the tracker: exe, themes, locales (no feature packages)
#   release\<feature>-<version>.zip       one per package in features\, to add if you want it:
#                                         its folder goes into the tracker's features folder
#   powershell -ExecutionPolicy Bypass -File tools\make-release.ps1
# Never config.ini (your API key), tracker.db or anything else from bin\. The version comes from src\version.h.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$header = [IO.File]::ReadAllText((Join-Path $root 'src\version.h'))
if ($header -notmatch '#define TRACKER_VERSION "([^"]+)"') { throw 'TRACKER_VERSION not found in src\version.h' }
$version = $Matches[1]

& cmd /c "`"$root\build.bat`""
if ($LASTEXITCODE -ne 0) { throw 'build.bat failed' }

$out = Join-Path $root 'release'
$bin = Join-Path $root 'bin'
New-Item -ItemType Directory -Force $out | Out-Null

function New-Zip([string]$stage, [string]$zip) {
    if (Test-Path $zip) { Remove-Item $zip -Force }
    Compress-Archive -Path $stage -DestinationPath $zip
    Get-ChildItem $stage -Recurse -File | ForEach-Object { '  ' + $_.FullName.Substring((Split-Path $stage).Length + 1) }
    "-> $zip"
}

# The tracker
$name = "l4d2-tracker-$version"
$stage = Join-Path $out $name
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item (Join-Path $bin 'l4d2-tracker.exe') $stage
# Themes and languages from the repo (bin\ may hold extra files of yours)
foreach ($dir in 'themes', 'locales') { Copy-Item (Join-Path $root $dir) $stage -Recurse }
Copy-Item (Join-Path $root 'LICENSE') $stage
Copy-Item (Join-Path $root 'THIRD-PARTY-NOTICES.txt') $stage   # Dear ImGui, nlohmann/json and Lua are built into the exe
New-Zip $stage (Join-Path $out "$name.zip")

# Each package: the repo's folder plus what build.bat built into bin\features\<id> (its programs)
New-Item -ItemType Directory -Force (Join-Path $out 'packages') | Out-Null
foreach ($pkg in Get-ChildItem (Join-Path $root 'features') -Directory) {
    $stage = Join-Path $out "packages\$($pkg.Name)"
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    Copy-Item (Join-Path $bin "features\$($pkg.Name)") $stage -Recurse
    New-Zip $stage (Join-Path $out "$($pkg.Name)-$version.zip")
}
