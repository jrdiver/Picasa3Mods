param(
    [string]$TargetDir = 'C:\Program Files (x86)\Google\Picasa3',
    [string]$LavDir = '',
    [string]$FfmpegPath = '',
    [switch]$Uninstall
)

$ErrorActionPreference = 'Stop'

$projDir    = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot   = Split-Path -Parent $projDir
$builtDll   = Join-Path $projDir 'build\winmm.dll'
$destDll    = Join-Path $TargetDir 'winmm.dll'
$destLav    = Join-Path $TargetDir 'lav'
$destFfmpeg = Join-Path $TargetDir 'ffmpeg\ffmpeg.exe'

if ($Uninstall) {
    if (Test-Path $destDll) {
        Remove-Item -Force $destDll
        Write-Host "Removed $destDll"
    } else {
        Write-Host "Not installed: $destDll does not exist."
    }
    if (Test-Path $destLav) {
        Write-Host "Note: portable LAV folder kept at $destLav (remove manually if desired)."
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

if ($LavDir -ne '') {
    if (-not (Test-Path (Join-Path $LavDir 'LAVSplitter.ax'))) {
        throw "LAVSplitter.ax not found in $LavDir (make sure you downloaded the 32-bit x86 LAV Filters zip)."
    }
    New-Item -ItemType Directory -Force -Path $destLav | Out-Null
    Copy-Item -Force -Path (Join-Path $LavDir '*.ax'), (Join-Path $LavDir '*.dll'), (Join-Path $LavDir '*.manifest') -Destination $destLav
    if (-not (Test-Path (Join-Path $destLav 'LAVFilters.Dependencies.manifest'))) {
        Write-Warning "LAVFilters.Dependencies.manifest was not found in $LavDir; portable LAV loading may fail with error 14001."
    }
    Write-Host "Copied portable LAV Filters (*.ax, *.dll, *.manifest) into $destLav"
} else {
    Write-Host "Tip: Either install 32-bit LAV Filters system-wide, or unzip LAVFilters-x86.zip into $destLav"
}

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
} else {
    $toolsDir = Join-Path $repoRoot 'Refernce Material and Tool'
    if (Test-Path $toolsDir) {
        $found = Get-ChildItem -Path $toolsDir -Filter 'ffmpeg.exe' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $resolvedFfmpeg = $found.FullName }
    }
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
Write-Host "Config file (auto-created on first Picasa launch): $env:LOCALAPPDATA\PicasaVideoMod\PicasaVideoMod.ini"
