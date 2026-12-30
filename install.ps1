param(
    [string]$TargetDir = 'C:\Program Files (x86)\Google\Picasa3',
    [string]$LavDir = '',
    [string]$FfmpegPath = '',
    [string]$LibRawPath = '',
    [string]$LibRaw64Path = '',
    [string]$LensfunDir = '',
    [switch]$Uninstall,
    [switch]$RemoveMods
)

$ErrorActionPreference = 'Stop'

$projDir      = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot     = Split-Path -Parent $projDir
$toolsDir     = Join-Path $repoRoot 'Refernce Material and Tool'
$builtDll     = Join-Path $projDir 'build\winmm.dll'
$destDll      = Join-Path $TargetDir 'winmm.dll'
$builtVerDll  = Join-Path $projDir 'build\version.dll'
$destVerDll   = Join-Path $TargetDir 'version.dll'
$destMods     = Join-Path $TargetDir 'mods'
$destLav      = Join-Path $destMods 'lav'
$destFfmpeg   = Join-Path $destMods 'ffmpeg\ffmpeg.exe'
$destLibRaw   = Join-Path $destMods 'raw\libraw.dll'
$destHelper64 = Join-Path $destMods 'raw\x64\picasa_raw_helper64.exe'
$destLibRaw64 = Join-Path $destMods 'raw\x64\libraw.dll'
$builtHelper64 = Join-Path $projDir 'build\picasa_raw_helper64.exe'
$destLensfun  = Join-Path $destMods 'raw\lensfun'
$legacyLav    = Join-Path $TargetDir 'lav'
$legacyFfmpeg = Join-Path $TargetDir 'ffmpeg'

if ($Uninstall) {
    foreach ($f in @($destDll, $destVerDll)) {
        if (Test-Path $f) {
            Remove-Item -Force $f
            Write-Host "Removed $f"
        } else {
            Write-Host "Not installed: $f does not exist."
        }
    }
    if ($RemoveMods) {
        foreach ($d in @($destMods, $legacyLav, $legacyFfmpeg)) {
            if (Test-Path $d) {
                Remove-Item -Recurse -Force $d
                Write-Host "Removed $d"
            }
        }
    } elseif ((Test-Path $destMods) -or (Test-Path $legacyLav) -or (Test-Path $legacyFfmpeg)) {
        Write-Host "Note: Companion folders kept under $destMods (delete manually or re-run with -Uninstall -RemoveMods)."
    }
    return
}

if (-not (Test-Path $builtDll)) {
    throw "Built DLL not found at $builtDll. Run .\build.ps1 first."
}
if (-not (Test-Path (Join-Path $TargetDir 'Picasa3.exe'))) {
    throw "Picasa3.exe not found in $TargetDir"
}

Copy-Item -Force $builtDll $destDll
Write-Host "Installed $destDll"
if (Test-Path -PathType Leaf $builtVerDll) {
    Copy-Item -Force $builtVerDll $destVerDll
    Write-Host "Installed $destVerDll (PicasaPhotoViewer.exe RAW shim)"
}

# --- LAV Filters -> <Picasa3>\mods\lav\ ---
$resolvedLavDir = ''
if ($LavDir -ne '') {
    if (-not (Test-Path (Join-Path $LavDir 'LAVSplitter.ax'))) {
        throw "LAVSplitter.ax not found in $LavDir (make sure you downloaded the 32-bit x86 LAV Filters zip)."
    }
    $resolvedLavDir = $LavDir
} elseif (Test-Path $toolsDir) {
    $foundLav = Get-ChildItem -Path $toolsDir -Filter 'LAVSplitter.ax' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($foundLav) { $resolvedLavDir = $foundLav.Directory.FullName }
}

if ($resolvedLavDir -ne '') {
    New-Item -ItemType Directory -Force -Path $destLav | Out-Null
    Copy-Item -Force -Path (Join-Path $resolvedLavDir '*.ax'), (Join-Path $resolvedLavDir '*.dll'), (Join-Path $resolvedLavDir '*.manifest') -Destination $destLav
    if (-not (Test-Path (Join-Path $destLav 'LAVFilters.Dependencies.manifest'))) {
        Write-Warning "LAVFilters.Dependencies.manifest was not found in $resolvedLavDir; portable LAV loading may fail with error 14001."
    }
    Write-Host "Installed portable LAV Filters into $destLav (from $resolvedLavDir)"
} elseif (Test-Path (Join-Path $destLav 'LAVSplitter.ax')) {
    Write-Host "Existing portable LAV Filters kept at $destLav"
} else {
    Write-Host "Tip: Either install 32-bit LAV Filters system-wide, or unzip LAVFilters-x86.zip into $destLav"
}

if ((Test-Path (Join-Path $destLav 'LAVSplitter.ax')) -and (Test-Path $legacyLav)) {
    Remove-Item -Recurse -Force $legacyLav
    Write-Host "Cleaned up legacy folder: $legacyLav"
}

# --- FFmpeg -> <Picasa3>\mods\ffmpeg\ffmpeg.exe ---
$resolvedFfmpeg = ''
if ($FfmpegPath -ne '') {
    if (Test-Path -PathType Leaf $FfmpegPath) {
        $resolvedFfmpeg = $FfmpegPath
    } elseif (Test-Path -PathType Container $FfmpegPath) {
        $cand = Join-Path $FfmpegPath 'ffmpeg.exe'
        if (Test-Path -PathType Leaf $cand) {
            $resolvedFfmpeg = $cand
        } else {
            $found = Get-ChildItem -Path $FfmpegPath -Filter 'ffmpeg.exe' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($found) { $resolvedFfmpeg = $found.FullName }
        }
    }
    if ($resolvedFfmpeg -eq '') {
        throw "ffmpeg.exe not found at or under $FfmpegPath"
    }
} elseif (Test-Path $toolsDir) {
    $found = Get-ChildItem -Path $toolsDir -Filter 'ffmpeg.exe' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { $resolvedFfmpeg = $found.FullName }
}

if ($resolvedFfmpeg -ne '') {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destFfmpeg) | Out-Null
    Copy-Item -Force $resolvedFfmpeg $destFfmpeg
    Write-Host "Installed FFmpeg exporter: $destFfmpeg (from $resolvedFfmpeg)"
} elseif (Test-Path -PathType Leaf $destFfmpeg) {
    Write-Host "Existing FFmpeg exporter kept at $destFfmpeg"
} else {
    Write-Host "Tip: For modern MP4 movie export, place ffmpeg.exe at $destFfmpeg (or put ffmpeg.exe in PATH), or re-run with -FfmpegPath."
    Write-Host "     Without ffmpeg.exe, PicasaVideoMod falls back cleanly to Picasa's legacy WMV exporter."
}

if ((Test-Path -PathType Leaf $destFfmpeg) -and (Test-Path $legacyFfmpeg)) {
    Remove-Item -Recurse -Force $legacyFfmpeg
    Write-Host "Cleaned up legacy folder: $legacyFfmpeg"
}

# --- 64-bit LibRaw helper -> <Picasa3>\mods\raw\x64\ ---
$resolvedLibRaw64 = ''
if ($LibRaw64Path -ne '') {
    if (Test-Path -PathType Leaf $LibRaw64Path) {
        $resolvedLibRaw64 = $LibRaw64Path
    } elseif (Test-Path -PathType Container $LibRaw64Path) {
        $found = Get-ChildItem -Path $LibRaw64Path -Filter 'libraw.dll' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $resolvedLibRaw64 = $found.FullName }
    }
    if ($resolvedLibRaw64 -eq '') {
        throw "64-bit libraw.dll not found at or under $LibRaw64Path"
    }
} else {
    $preferredLibRaw64 = Join-Path $toolsDir 'LibRaw-0.22.3\bin\libraw.dll'
    if (Test-Path -PathType Leaf $preferredLibRaw64) {
        $resolvedLibRaw64 = $preferredLibRaw64
    }
}

$helper64Installed = $false
if ((Test-Path -PathType Leaf $builtHelper64) -and ($resolvedLibRaw64 -ne '')) {
    $destX64Dir = Split-Path -Parent $destHelper64
    New-Item -ItemType Directory -Force -Path $destX64Dir | Out-Null
    Copy-Item -Force $builtHelper64 $destHelper64
    Copy-Item -Force $resolvedLibRaw64 $destLibRaw64
    Write-Host "Installed 64-bit LibRaw helper: $destHelper64"
    Write-Host "Installed 64-bit LibRaw DLL:    $destLibRaw64 (from $resolvedLibRaw64)"
    $helper64Installed = $true
} elseif ((Test-Path -PathType Leaf $destHelper64) -and (Test-Path -PathType Leaf $destLibRaw64)) {
    Write-Host "Existing 64-bit LibRaw helper kept at $(Split-Path -Parent $destHelper64)"
    $helper64Installed = $true
} else {
    Write-Host "Tip: Build picasa_raw_helper64.exe and place 64-bit libraw.dll in $toolsDir\LibRaw-0.22.3\bin\ for fast out-of-process RAW decoding."
}

# --- LibRaw x86 (optional fallback) -> <Picasa3>\mods\raw\libraw.dll ---
$resolvedLibRaw = ''
if ($LibRawPath -ne '') {
    if (Test-Path -PathType Leaf $LibRawPath) {
        $resolvedLibRaw = $LibRawPath
    } elseif (Test-Path -PathType Container $LibRawPath) {
        $found = Get-ChildItem -Path $LibRawPath -Filter 'libraw.dll' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $resolvedLibRaw = $found.FullName }
    }
    if ($resolvedLibRaw -eq '') {
        throw "libraw.dll not found at or under $LibRawPath"
    }
} else {
    $preferredLibRaw = Join-Path $toolsDir 'LibRaw-0.22.3-x86\bin\libraw.dll'
    if (Test-Path -PathType Leaf $preferredLibRaw) {
        $resolvedLibRaw = $preferredLibRaw
    }
}

if ($resolvedLibRaw -ne '') {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destLibRaw) | Out-Null
    Copy-Item -Force $resolvedLibRaw $destLibRaw
    Write-Host "Installed LibRaw x86 decoder (fallback): $destLibRaw (from $resolvedLibRaw)"
} elseif (Test-Path -PathType Leaf $destLibRaw) {
    Write-Host "Existing LibRaw x86 fallback kept at $destLibRaw"
} elseif (-not $helper64Installed) {
    Write-Host "Tip: Run .\build_libraw.ps1 (for 32-bit fallback) or install the 64-bit helper, then re-run .\install.ps1 to enable modern RAW support."
}

# --- Lensfun XML profiles -> <Picasa3>\mods\raw\lensfun\ ---
$resolvedLensfunDir = ''
if ($LensfunDir -ne '') {
    if (-not (Test-Path -PathType Container $LensfunDir)) {
        throw "Lensfun directory not found: $LensfunDir"
    }
    $resolvedLensfunDir = $LensfunDir
} elseif (Test-Path $toolsDir) {
    $foundLf = Get-ChildItem -Path $toolsDir -Include 'mil-olympus.xml','slr-sony.xml' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($foundLf) { $resolvedLensfunDir = $foundLf.Directory.FullName }
}

if ($resolvedLensfunDir -ne '') {
    New-Item -ItemType Directory -Force -Path $destLensfun | Out-Null
    $xmls = Get-ChildItem -Path $resolvedLensfunDir -Filter '*.xml' -File -ErrorAction SilentlyContinue
    if ($xmls) {
        Copy-Item -Force -Path $xmls.FullName -Destination $destLensfun
        Write-Host "Installed $($xmls.Count) Lensfun XML profile(s) into $destLensfun (from $resolvedLensfunDir)"
    }
} elseif ((Test-Path -PathType Container $destLensfun) -and (Get-ChildItem -Path $destLensfun -Filter '*.xml' -File -ErrorAction SilentlyContinue)) {
    Write-Host "Existing Lensfun XML profiles kept at $destLensfun"
} else {
    Write-Host "Tip: DNG OpcodeList3 lens correction works out of the box. For .ORF/.ARW/.NEF/.CR3 lens profiles,"
    Write-Host "     drop Lensfun XML files (e.g. mil-olympus.xml, mil-sony.xml) into $toolsDir\lensfun-db\ and re-run .\install.ps1."
}

Write-Host "Config file (auto-created on first Picasa launch): $env:LOCALAPPDATA\PicasaVideoMod\PicasaVideoMod.ini"
