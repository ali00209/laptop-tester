param(
    [string]$ExePath = "stress_suite.exe",
    [string]$IcoPath = "assets\app.ico",
    [string]$Version = "0.1.0.0"
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

function New-LogoPngBytes {
    param([int]$Size)
    $bmp = New-Object System.Drawing.Bitmap($Size, $Size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::None
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::Half

    $cBg     = [System.Drawing.Color]::FromArgb(255, 13, 17, 23)
    $cSurf   = [System.Drawing.Color]::FromArgb(255, 22, 27, 34)
    $cCobalt = [System.Drawing.Color]::FromArgb(255, 37, 99, 235)
    $cSky    = [System.Drawing.Color]::FromArgb(255, 56, 189, 248)
    $cWhite  = [System.Drawing.Color]::FromArgb(255, 240, 246, 252)
    $cGreen  = [System.Drawing.Color]::FromArgb(255, 34, 197, 94)

    $bBg     = New-Object System.Drawing.SolidBrush($cBg)
    $bSurf   = New-Object System.Drawing.SolidBrush($cSurf)
    $bCobalt = New-Object System.Drawing.SolidBrush($cCobalt)
    $bSky    = New-Object System.Drawing.SolidBrush($cSky)
    $bGreen  = New-Object System.Drawing.SolidBrush($cGreen)

    $s = [float]$Size
    $g.FillRectangle($bBg, 0, 0, $Size, $Size)

    $b0 = [int][Math]::Round($s * 0.125)
    $b1 = $Size - $b0
    $fw = [Math]::Max(1, [int][Math]::Round($s * 0.08))
    $pw = [Math]::Max(2, [int][Math]::Round($s * 0.095))
    $p1 = [int][Math]::Round($s * 0.34) - [int]($pw / 2)
    $p2 = [int][Math]::Round($s * 0.66) - [int]($pw / 2)

    # Perimeter microchip contact pins (2 per side)
    $g.FillRectangle($bSky, $p1, 0, $pw, $b0)
    $g.FillRectangle($bSky, $p2, 0, $pw, $b0)
    $g.FillRectangle($bSky, $p1, $b1, $pw, $Size - $b1)
    $g.FillRectangle($bSky, $p2, $b1, $pw, $Size - $b1)
    $g.FillRectangle($bSky, 0, $p1, $b0, $pw)
    $g.FillRectangle($bSky, 0, $p2, $b0, $pw)
    $g.FillRectangle($bSky, $b1, $p1, $Size - $b1, $pw)
    $g.FillRectangle($bSky, $b1, $p2, $Size - $b1, $pw)

    # Cobalt chip frame + dark slate core
    $g.FillRectangle($bCobalt, $b0, $b0, $b1 - $b0, $b1 - $b0)
    $g.FillRectangle($bSurf, $b0 + $fw, $b0 + $fw, ($b1 - $b0) - 2 * $fw, ($b1 - $b0) - 2 * $fw)

    # Telemetry pulse waveform
    $g.SmoothingMode = if ($Size -ge 48) { [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias } else { [System.Drawing.Drawing2D.SmoothingMode]::None }
    $penW = [Math]::Max([float]1.4, $s * [float]0.075)
    $penSky = New-Object System.Drawing.Pen($cSky, $penW)
    $penWht = New-Object System.Drawing.Pen($cWhite, $penW)
    $penSky.StartCap = [System.Drawing.Drawing2D.LineCap]::Square
    $penSky.EndCap   = [System.Drawing.Drawing2D.LineCap]::Square
    $penWht.StartCap = [System.Drawing.Drawing2D.LineCap]::Square
    $penWht.EndCap   = [System.Drawing.Drawing2D.LineCap]::Square

    $pt0 = New-Object System.Drawing.PointF(($s * 0.21), ($s * 0.56))
    $pt1 = New-Object System.Drawing.PointF(($s * 0.34), ($s * 0.56))
    $pt2 = New-Object System.Drawing.PointF(($s * 0.44), ($s * 0.29))
    $pt3 = New-Object System.Drawing.PointF(($s * 0.56), ($s * 0.74))
    $pt4 = New-Object System.Drawing.PointF(($s * 0.67), ($s * 0.44))
    $pt5 = New-Object System.Drawing.PointF(($s * 0.79), ($s * 0.56))
    $g.DrawLine($penSky, $pt0, $pt1)
    $g.DrawLine($penWht, $pt1, $pt2)
    $g.DrawLine($penWht, $pt2, $pt3)
    $g.DrawLine($penSky, $pt3, $pt4)
    $g.DrawLine($penSky, $pt4, $pt5)

    # Top-right green health LED pixel
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::None
    $ls = [Math]::Max(2, [int][Math]::Round($s * 0.125))
    $lx = [int][Math]::Round($s * 0.66)
    $ly = [int][Math]::Round($s * 0.22)
    $g.FillRectangle($bGreen, $lx, $ly, $ls, $ls)

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()

    $ms.Dispose(); $penSky.Dispose(); $penWht.Dispose()
    $bBg.Dispose(); $bSurf.Dispose(); $bCobalt.Dispose(); $bSky.Dispose(); $bGreen.Dispose()
    $g.Dispose(); $bmp.Dispose()
    return ,$bytes
}

# 1. Build multi-size Windows ICO file (16, 32, 48, 256 PNG-in-ICO, Vista+/Win10/Win11 standard)
$sizes = @(16, 32, 48, 256)
$images = @()
foreach ($sz in $sizes) {
    $images += @{ Size = $sz; Data = (New-LogoPngBytes -Size $sz) }
}

$icoDir = Split-Path -Parent $IcoPath
if ($icoDir -and -not (Test-Path $icoDir)) {
    New-Item -ItemType Directory -Force -Path $icoDir | Out-Null
}

$icoMs = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($icoMs)
$bw.Write([uint16]0) # Reserved
$bw.Write([uint16]1) # Type = ICON
$bw.Write([uint16]$images.Count)

$offset = 6 + 16 * $images.Count
foreach ($img in $images) {
    $bDim = if ($img.Size -ge 256) { [byte]0 } else { [byte]$img.Size }
    $bw.Write($bDim) # Width
    $bw.Write($bDim) # Height
    $bw.Write([byte]0) # ColorCount
    $bw.Write([byte]0) # Reserved
    $bw.Write([uint16]1) # Planes
    $bw.Write([uint16]32) # BitCount
    $bw.Write([uint32]$img.Data.Length)
    $bw.Write([uint32]$offset)
    $offset += $img.Data.Length
}
foreach ($img in $images) {
    $bw.Write($img.Data)
}
$bw.Flush()
[System.IO.File]::WriteAllBytes($IcoPath, $icoMs.ToArray())
$bw.Dispose(); $icoMs.Dispose()
Write-Output ("Generated icon: " + $IcoPath + " (" + $images.Count + " sizes)")

# 2. Embed RT_ICON + RT_GROUP_ICON directly into target PE executable
if (-not (Test-Path $ExePath)) {
    Write-Output ("Target executable not found (skipping embed): " + $ExePath)
    exit 0
}

Add-Type @"
using System;
using System.Runtime.InteropServices;

public static class PeIconUpdater {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr BeginUpdateResource(string pFileName, bool bDeleteExistingResources);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool UpdateResource(IntPtr hUpdate, IntPtr lpType, IntPtr lpName, ushort wLanguage, byte[] lpData, uint cbData);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool EndUpdateResource(IntPtr hUpdate, bool fDiscard);
}
"@

$fullExe = (Resolve-Path $ExePath).Path
$hUpd = [PeIconUpdater]::BeginUpdateResource($fullExe, $false)
if ($hUpd -eq [IntPtr]::Zero) {
    throw "BeginUpdateResource failed for $fullExe (Win32 error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"
}

$RT_ICON       = [IntPtr]3
$RT_GROUP_ICON = [IntPtr]14
$LANG_NEUTRAL  = [uint16]0x0409

# Build GRPICONDIR + GRPICONDIRENTRY[N]
$grpMs = New-Object System.IO.MemoryStream
$gbw = New-Object System.IO.BinaryWriter($grpMs)
$gbw.Write([uint16]0) # Reserved
$gbw.Write([uint16]1) # Type = ICON
$gbw.Write([uint16]$images.Count)

for ($i = 0; $i -lt $images.Count; $i++) {
    $img = $images[$i]
    $iconId = $i + 1
    $ok = [PeIconUpdater]::UpdateResource($hUpd, $RT_ICON, [IntPtr]$iconId, $LANG_NEUTRAL, $img.Data, [uint32]$img.Data.Length)
    if (-not $ok) {
        [void][PeIconUpdater]::EndUpdateResource($hUpd, $true)
        throw "UpdateResource(RT_ICON, $iconId) failed"
    }
    $bDim = if ($img.Size -ge 256) { [byte]0 } else { [byte]$img.Size }
    $gbw.Write($bDim)
    $gbw.Write($bDim)
    $gbw.Write([byte]0)
    $gbw.Write([byte]0)
    $gbw.Write([uint16]1)
    $gbw.Write([uint16]32)
    $gbw.Write([uint32]$img.Data.Length)
    $gbw.Write([uint16]$iconId)
}
$gbw.Flush()
$grpBytes = $grpMs.ToArray()
$gbw.Dispose(); $grpMs.Dispose()

$okGrp = [PeIconUpdater]::UpdateResource($hUpd, $RT_GROUP_ICON, [IntPtr]1, $LANG_NEUTRAL, $grpBytes, [uint32]$grpBytes.Length)
if (-not $okGrp) {
    [void][PeIconUpdater]::EndUpdateResource($hUpd, $true)
    throw "UpdateResource(RT_GROUP_ICON, 1) failed"
}

# 3. Build and embed standard Win32 VS_VERSION_INFO (RT_VERSION, ID 1)
function Write-Pad4([System.IO.BinaryWriter]$w) {
    while (($w.BaseStream.Position % 4) -ne 0) { $w.Write([byte]0) }
}
function New-VerBlock {
    param(
        [string]$Key,
        [uint16]$Type,
        [byte[]]$ValBytes,
        [uint16]$ValLen,
        [System.Collections.ArrayList]$Children
    )
    $ms = New-Object System.IO.MemoryStream
    $w = New-Object System.IO.BinaryWriter($ms)
    $w.Write([uint16]0) # wLength placeholder
    $w.Write([uint16]$ValLen)
    $w.Write([uint16]$Type)
    $w.Write([System.Text.Encoding]::Unicode.GetBytes($Key + "`0"))
    if ($ValBytes -and $ValBytes.Length -gt 0) {
        Write-Pad4 $w
        $w.Write($ValBytes)
    }
    if ($Children -and $Children.Count -gt 0) {
        for ($ci = 0; $ci -lt $Children.Count; $ci++) {
            Write-Pad4 $w
            $cb = [byte[]]$Children[$ci]
            $w.Write($cb)
        }
    }
    $len = [uint16]$ms.Length
    $ms.Position = 0
    $w.Write($len)
    $w.Flush()
    $out = $ms.ToArray()
    $w.Dispose(); $ms.Dispose()
    return ,$out
}
function New-VerString([string]$Key, [string]$Val) {
    $vb = [System.Text.Encoding]::Unicode.GetBytes($Val + "`0")
    $charCount = [uint16]($Val.Length + 1)
    $empty = New-Object System.Collections.ArrayList
    return ,(New-VerBlock -Key $Key -Type 1 -ValBytes $vb -ValLen $charCount -Children $empty)
}

$vp = $Version.Split('.')
$v0 = if ($vp.Length -gt 0) { [uint16]$vp[0] } else { [uint16]0 }
$v1 = if ($vp.Length -gt 1) { [uint16]$vp[1] } else { [uint16]1 }
$v2 = if ($vp.Length -gt 2) { [uint16]$vp[2] } else { [uint16]0 }
$v3 = if ($vp.Length -gt 3) { [uint16]$vp[3] } else { [uint16]0 }
$verMS = ([uint32]$v0 -shl 16) -bor [uint32]$v1
$verLS = ([uint32]$v2 -shl 16) -bor [uint32]$v3

$ffiMs = New-Object System.IO.MemoryStream
$fw2 = New-Object System.IO.BinaryWriter($ffiMs)
$fw2.Write([byte[]]@(0xBD, 0x04, 0xEF, 0xFE)) # dwSignature = 0xFEEF04BD (LE)
$fw2.Write([uint32]0x00010000) # dwStrucVersion
$fw2.Write([uint32]$verMS)     # dwFileVersionMS
$fw2.Write([uint32]$verLS)     # dwFileVersionLS
$fw2.Write([uint32]$verMS)     # dwProductVersionMS
$fw2.Write([uint32]$verLS)     # dwProductVersionLS
$fw2.Write([uint32]0x3F)       # dwFileFlagsMask
$fw2.Write([uint32]0)          # dwFileFlags
$fw2.Write([uint32]0x00040004) # VOS_NT_WINDOWS32
$fw2.Write([uint32]0x00000001) # VFT_APP
$fw2.Write([uint32]0)          # dwFileSubtype
$fw2.Write([uint32]0)          # dwFileDateMS
$fw2.Write([uint32]0)          # dwFileDateLS
$fw2.Flush()
$ffiBytes = $ffiMs.ToArray()
$fw2.Dispose(); $ffiMs.Dispose()

$strList = New-Object System.Collections.ArrayList
[void]$strList.Add((New-VerString "CompanyName"      "Blood Stress Suite"))
[void]$strList.Add((New-VerString "FileDescription"  "Blood Hardware Stress, Battery & Diagnostic Suite"))
[void]$strList.Add((New-VerString "FileVersion"      $Version))
[void]$strList.Add((New-VerString "InternalName"     "stress_suite"))
[void]$strList.Add((New-VerString "OriginalFilename" "stress_suite.exe"))
[void]$strList.Add((New-VerString "ProductName"      "Blood Hardware Stress & Diagnostic Suite"))
[void]$strList.Add((New-VerString "ProductVersion"   $Version))
$strTable = New-VerBlock -Key "040904B0" -Type 1 -ValBytes @() -ValLen 0 -Children $strList

$sfiList = New-Object System.Collections.ArrayList
[void]$sfiList.Add($strTable)
$sfi = New-VerBlock -Key "StringFileInfo" -Type 1 -ValBytes @() -ValLen 0 -Children $sfiList

$transVal = [byte[]]@(0x09, 0x04, 0xB0, 0x04)
$emptyList = New-Object System.Collections.ArrayList
$varEntry = New-VerBlock -Key "Translation" -Type 0 -ValBytes $transVal -ValLen 4 -Children $emptyList
$vfiList = New-Object System.Collections.ArrayList
[void]$vfiList.Add($varEntry)
$vfi = New-VerBlock -Key "VarFileInfo" -Type 1 -ValBytes @() -ValLen 0 -Children $vfiList

$rootChildren = New-Object System.Collections.ArrayList
[void]$rootChildren.Add($sfi)
[void]$rootChildren.Add($vfi)
$verInfo = New-VerBlock -Key "VS_VERSION_INFO" -Type 0 -ValBytes $ffiBytes -ValLen ([uint16]$ffiBytes.Length) -Children $rootChildren

$RT_VERSION = [IntPtr]16
$okVer = [PeIconUpdater]::UpdateResource($hUpd, $RT_VERSION, [IntPtr]1, $LANG_NEUTRAL, $verInfo, [uint32]$verInfo.Length)
if (-not $okVer) {
    [void][PeIconUpdater]::EndUpdateResource($hUpd, $true)
    throw "UpdateResource(RT_VERSION, 1) failed"
}

# 4. Embed Windows UAC Application Manifest (RT_MANIFEST = 24, ID 1) requiring Administrator privileges
$manifestXml = @"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="$Version" processorArchitecture="amd64" name="BloodStressSuite.stress_suite" type="win32"/>
  <description>Blood Hardware Stress, Battery and Diagnostic Suite</description>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level="requireAdministrator" uiAccess="false"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application>
      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>
    </application>
  </compatibility>
</assembly>
"@
$manifestBytes = [System.Text.Encoding]::UTF8.GetBytes($manifestXml)
$RT_MANIFEST = [IntPtr]24
$okMan = [PeIconUpdater]::UpdateResource($hUpd, $RT_MANIFEST, [IntPtr]1, $LANG_NEUTRAL, $manifestBytes, [uint32]$manifestBytes.Length)
if (-not $okMan) {
    [void][PeIconUpdater]::EndUpdateResource($hUpd, $true)
    throw "UpdateResource(RT_MANIFEST, 1) failed"
}

if (-not [PeIconUpdater]::EndUpdateResource($hUpd, $false)) {
    throw "EndUpdateResource failed (Win32 error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"
}
Write-Output ("Embedded Windows icon + VERSIONINFO ($Version) + requireAdministrator manifest into: " + $fullExe)
