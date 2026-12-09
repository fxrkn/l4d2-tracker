# Makes the app icon from a picture (PNG with a transparent background):
#   assets\icon.ico   16, 24, 32, 48 and 256 px (exe, window, taskbar, tray)
#   assets\logo.png   512 px (README)
#   powershell -ExecutionPolicy Bypass -File tools\make-icon.ps1 <picture.png> [small.png]
# The picture is cropped to what's visible and centered in a square. An optional second picture, a
# simpler drawing, is used for 16 and 24 px instead. build.bat embeds assets\icon.ico when it exists.

param([Parameter(Mandatory = $true)][string]$Picture, [string]$Small)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$assets = Join-Path $root 'assets'
New-Item -ItemType Directory -Force $assets | Out-Null

# The visible part of a picture (alpha > 16), centered in a transparent square.
function Get-Square([string]$path) {
    $img = [System.Drawing.Bitmap]::FromFile((Resolve-Path $path).Path)
    $rect = New-Object System.Drawing.Rectangle 0, 0, $img.Width, $img.Height
    $data = $img.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $bytes = New-Object byte[] ($data.Stride * $img.Height)
    [Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
    $img.UnlockBits($data)
    $minX = $img.Width; $minY = $img.Height; $maxX = -1; $maxY = -1
    for ($y = 0; $y -lt $img.Height; $y++) {
        $row = $y * $data.Stride
        for ($x = 0; $x -lt $img.Width; $x++) {
            if ($bytes[$row + $x * 4 + 3] -gt 16) {
                if ($x -lt $minX) { $minX = $x }; if ($x -gt $maxX) { $maxX = $x }
                if ($y -lt $minY) { $minY = $y }; if ($y -gt $maxY) { $maxY = $y }
            }
        }
    }
    if ($maxX -lt 0) { throw "$path has no visible pixels" }
    $w = $maxX - $minX + 1; $h = $maxY - $minY + 1; $side = [Math]::Max($w, $h)
    $square = New-Object System.Drawing.Bitmap $side, $side
    $g = [System.Drawing.Graphics]::FromImage($square)
    $g.DrawImage($img, (New-Object System.Drawing.Rectangle ([int](($side - $w) / 2)), ([int](($side - $h) / 2)), $w, $h),
        (New-Object System.Drawing.Rectangle $minX, $minY, $w, $h), [System.Drawing.GraphicsUnit]::Pixel)
    $g.Dispose(); $img.Dispose()
    return $square
}

function Get-PngBytes($bmp, [int]$size) {
    $s = New-Object System.Drawing.Bitmap $size, $size
    $g = [System.Drawing.Graphics]::FromImage($s)
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.DrawImage($bmp, 0, 0, $size, $size)
    $g.Dispose()
    $ms = New-Object IO.MemoryStream
    $s.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $s.Dispose()
    return , $ms.ToArray()
}

$big = Get-Square $Picture
$little = if ($Small) { Get-Square $Small } else { $big }

# .ico: header, one directory entry per size, then the images (PNG inside, Windows Vista and later)
$sizes = 16, 24, 32, 48, 256
$images = foreach ($s in $sizes) { , (Get-PngBytes ($(if ($s -le 24) { $little } else { $big })) $s) }
$ms = New-Object IO.MemoryStream
$bw = New-Object IO.BinaryWriter $ms
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $dim = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }   # 0 means 256
    $bw.Write([byte]$dim); $bw.Write([byte]$dim); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32)
    $bw.Write([uint32]$images[$i].Length); $bw.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($img in $images) { $bw.Write($img) }
$bw.Flush()
[IO.File]::WriteAllBytes((Join-Path $assets 'icon.ico'), $ms.ToArray())
[IO.File]::WriteAllBytes((Join-Path $assets 'logo.png'), (Get-PngBytes $big 512))
"assets\icon.ico ($($sizes -join ', ') px), assets\logo.png (512 px)"
