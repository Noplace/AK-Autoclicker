# Draws the app icon (a white pointer clicking on a blue tile) and writes src\Common\app.ico.
# Every size is drawn from the same shapes rather than scaled from one bitmap, so 16 px stays sharp.
# Run from anywhere: powershell -ExecutionPolicy Bypass -File tools\make-icon.ps1

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

$out = Join-Path $PSScriptRoot "..\src\Common\app.ico"
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256

function Draw-Icon([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)
    $s = [single]$size
    function P([double]$x, [double]$y) { New-Object System.Drawing.PointF ([single]($x * $s)), ([single]($y * $s)) }

    # Rounded tile with a top-to-bottom blue gradient.
    $inset = [Math]::Max(0.5, $s / 32)
    $tile = New-Object System.Drawing.RectangleF $inset, $inset, ($s - 2 * $inset), ($s - 2 * $inset)
    $r = $tile.Width * 0.22
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc($tile.X, $tile.Y, 2 * $r, 2 * $r, 180, 90)
    $path.AddArc($tile.Right - 2 * $r, $tile.Y, 2 * $r, 2 * $r, 270, 90)
    $path.AddArc($tile.Right - 2 * $r, $tile.Bottom - 2 * $r, 2 * $r, 2 * $r, 0, 90)
    $path.AddArc($tile.X, $tile.Bottom - 2 * $r, 2 * $r, 2 * $r, 90, 90)
    $path.CloseFigure()
    $fill = New-Object System.Drawing.Drawing2D.LinearGradientBrush $tile, ([System.Drawing.Color]::FromArgb(255, 64, 140, 255)), ([System.Drawing.Color]::FromArgb(255, 26, 72, 214)), 90.0
    $g.FillPath($fill, $path)

    # Click burst: three short rays fanning out from the pointer tip.
    $white = [System.Drawing.Color]::White
    $rayPen = New-Object System.Drawing.Pen $white, ([single][Math]::Max(1.2, $s * 0.065))
    $rayPen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
    $rayPen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
    $tipX = 0.42; $tipY = 0.30
    foreach ($angle in 180, 225, 270) {
        $rad = $angle * [Math]::PI / 180
        $g.DrawLine($rayPen, (P ($tipX + 0.09 * [Math]::Cos($rad)) ($tipY + 0.09 * [Math]::Sin($rad))),
                             (P ($tipX + 0.20 * [Math]::Cos($rad)) ($tipY + 0.20 * [Math]::Sin($rad))))
    }

    # Pointer arrow with a thin dark outline so it reads on the blue.
    $arrow = [System.Drawing.PointF[]]@(
        (P $tipX $tipY), (P $tipX 0.86), (P 0.545 0.735), (P 0.635 0.925),
        (P 0.715 0.89), (P 0.625 0.70), (P 0.80 0.70))
    $outline = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 14, 40, 130)), ([single][Math]::Max(1.0, $s * 0.035))
    $outline.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
    $g.FillPolygon((New-Object System.Drawing.SolidBrush $white), $arrow)
    $g.DrawPolygon($outline, $arrow)

    $g.Dispose()
    $stream = New-Object System.IO.MemoryStream
    if ($size -ge 256) {
        $bmp.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
    } else {
        # Smaller sizes use the classic bitmap format, which every Windows API and tool can read.
        $w = New-Object System.IO.BinaryWriter $stream
        $w.Write([uint32]40); $w.Write([int32]$size); $w.Write([int32]($size * 2))  # height covers image + mask
        $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]0); $w.Write([uint32]0)
        $w.Write([int32]0); $w.Write([int32]0); $w.Write([uint32]0); $w.Write([uint32]0)
        for ($y = $size - 1; $y -ge 0; $y--) {  # bottom-up BGRA rows
            for ($x = 0; $x -lt $size; $x++) {
                $c = $bmp.GetPixel($x, $y)
                $w.Write([byte]$c.B); $w.Write([byte]$c.G); $w.Write([byte]$c.R); $w.Write([byte]$c.A)
            }
        }
        $maskRow = [int]([Math]::Ceiling($size / 32.0) * 4)  # 1-bit mask, unused because alpha is present
        $w.Write((New-Object byte[] ($maskRow * $size)))
        $w.Flush()
    }
    $bmp.Dispose()
    , $stream.ToArray()
}

# ICO file: header, one directory entry per size, then the PNG images.
$images = foreach ($size in $sizes) { , (Draw-Icon $size) }
$file = New-Object System.IO.MemoryStream
$w = New-Object System.IO.BinaryWriter $file
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $dim = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }
    $w.Write([byte]$dim); $w.Write([byte]$dim); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([uint16]1); $w.Write([uint16]32)
    $w.Write([uint32]$images[$i].Length); $w.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($image in $images) { $w.Write($image) }
$w.Flush()
[System.IO.File]::WriteAllBytes([System.IO.Path]::GetFullPath($out), $file.ToArray())
"Wrote $([System.IO.Path]::GetFullPath($out)) ($($sizes -join ', ') px)"
