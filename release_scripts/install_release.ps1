param(
    [string]$TargetDir = '',
    [switch]$Uninstall,
    [switch]$RemoveMods,
    [switch]$NonInteractive
)

$ErrorActionPreference = 'Stop'

function Test-IsAdmin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-PicasaDir {
    param([string]$Hint)

    if ($Hint -ne '') {
        $trimmed = $Hint.Trim().Trim('"')
        if (Test-Path -PathType Leaf (Join-Path $trimmed 'Picasa3.exe')) {
            return $trimmed
        }
        throw "Picasa3.exe was not found in: $trimmed"
    }

    $candidates = @(
        'C:\Program Files (x86)\Google\Picasa3',
        'C:\Program Files\Google\Picasa3'
    )

    $regRoots = @(
        'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*',
        'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*'
    )
    foreach ($root in $regRoots) {
        try {
            $entries = Get-ItemProperty -Path $root -ErrorAction SilentlyContinue
            foreach ($entry in $entries) {
                if ($entry.DisplayName -and ($entry.DisplayName -like '*Picasa 3*')) {
                    if ($entry.InstallLocation) {
                        $candidates += $entry.InstallLocation.Trim().Trim('"')
                    }
                    if ($entry.DisplayIcon) {
                        $iconPath = ($entry.DisplayIcon -split ',')[0].Trim().Trim('"')
                        if ($iconPath -ne '') {
                            $candidates += (Split-Path -Parent $iconPath)
                        }
                    }
                }
            }
        } catch {
            # Ignore unreadable registry keys
        }
    }

    foreach ($cand in $candidates) {
        if ($cand -and (Test-Path -PathType Leaf (Join-Path $cand 'Picasa3.exe'))) {
            return $cand
        }
    }

    if ($NonInteractive) {
        throw 'Could not auto-detect Picasa 3 installation folder. Pass -TargetDir "C:\path\to\Picasa3".'
    }

    while ($true) {
        Write-Host 'Could not auto-detect Google Picasa 3.' -ForegroundColor Yellow
        $entered = Read-Host 'Enter the folder containing Picasa3.exe (or leave blank to cancel)'
        if ([string]::IsNullOrWhiteSpace($entered)) {
            throw 'Cancelled by user.'
        }
        $entered = $entered.Trim().Trim('"')
        if (Test-Path -PathType Leaf (Join-Path $entered 'Picasa3.exe')) {
            return $entered
        }
        Write-Host "Picasa3.exe not found in: $entered" -ForegroundColor Red
    }
}

function Wait-ForPicasaClosed {
    $names = @('Picasa3', 'PicasaPhotoViewer', 'MovieThumb', 'picasa_raw_helper64')
    while ($true) {
        $running = @()
        foreach ($n in $names) {
            $procs = Get-Process -Name $n -ErrorAction SilentlyContinue
            if ($procs) {
                $running += $n
            }
        }
        if ($running.Count -eq 0) {
            return
        }
        $list = ($running | Select-Object -Unique) -join ', '
        if ($NonInteractive) {
            throw "Please close these running processes before continuing: $list"
        }
        Write-Host "The following Picasa processes are currently running: $list" -ForegroundColor Yellow
        Read-Host 'Close them completely, then press Enter to re-check'
    }
}

if (-not (Test-IsAdmin)) {
    throw 'Administrator privileges are required to modify the Picasa 3 folder. Right-click install.bat / uninstall.bat and select Run as administrator.'
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$payloadDir = Join-Path $scriptDir 'payload'
$installRoot = Find-PicasaDir -Hint $TargetDir
Write-Host "Target Picasa 3 folder: $installRoot"

Wait-ForPicasaClosed

$destWinmm   = Join-Path $installRoot 'winmm.dll'
$destVersion = Join-Path $installRoot 'version.dll'
$destMods    = Join-Path $installRoot 'mods'

if ($Uninstall) {
    foreach ($file in @($destWinmm, $destVersion)) {
        if (Test-Path -PathType Leaf $file) {
            Remove-Item -Force $file
            Write-Host "Removed $file"
        } else {
            Write-Host "Not present: $file"
        }
    }

    $shouldRemoveMods = $false
    if ($RemoveMods) {
        $shouldRemoveMods = $true
    } elseif ((Test-Path -PathType Container $destMods) -and (-not $NonInteractive)) {
        $ans = Read-Host 'Also remove the mods\ folder (LAV, FFmpeg, LibRaw, Lensfun)? [Y/n]'
        if ([string]::IsNullOrWhiteSpace($ans) -or $ans.Trim().ToUpper().StartsWith('Y')) {
            $shouldRemoveMods = $true
        }
    }

    if ($shouldRemoveMods -and (Test-Path -PathType Container $destMods)) {
        Remove-Item -Recurse -Force $destMods
        Write-Host "Removed $destMods"
    } elseif (Test-Path -PathType Container $destMods) {
        Write-Host "Kept $destMods"
    }

    Write-Host ''
    Write-Host 'PicasaMod uninstall complete. Stock Picasa 3 is restored.' -ForegroundColor Green
    Write-Host "Note: Your settings file (if any) remains at: $env:LOCALAPPDATA\PicasaMod\PicasaMod.ini"
    return
}

# --- Install mode ---
$srcWinmm   = Join-Path $payloadDir 'winmm.dll'
$srcVersion = Join-Path $payloadDir 'version.dll'
$srcMods    = Join-Path $payloadDir 'mods'

if (-not (Test-Path -PathType Leaf $srcWinmm)) {
    throw "Missing payload\winmm.dll next to this script ($srcWinmm). Make sure you extracted the entire ZIP before running install.bat."
}

Copy-Item -Force $srcWinmm $destWinmm
Write-Host "Installed: $destWinmm"

if (Test-Path -PathType Leaf $srcVersion) {
    Copy-Item -Force $srcVersion $destVersion
    Write-Host "Installed: $destVersion (Photo Viewer RAW shim)"
}

if (Test-Path -PathType Container $srcMods) {
    New-Item -ItemType Directory -Force -Path $destMods | Out-Null
    $srcModsResolved = (Resolve-Path $srcMods).Path.TrimEnd('\')
    $files = Get-ChildItem -Path $srcModsResolved -Recurse -File
    foreach ($f in $files) {
        $rel = $f.FullName.Substring($srcModsResolved.Length).TrimStart('\')
        $dst = Join-Path $destMods $rel
        $dstParent = Split-Path -Parent $dst
        if (-not (Test-Path -PathType Container $dstParent)) {
            New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
        }
        Copy-Item -Force $f.FullName $dst
    }
    Write-Host "Installed mods\ payload ($($files.Count) file(s))."
}

Write-Host ''
Write-Host 'Component Summary:' -ForegroundColor Cyan
$hasLav = Test-Path -PathType Leaf (Join-Path $destMods 'lav\LAVSplitter.ax')
$hasFf  = Test-Path -PathType Leaf (Join-Path $destMods 'ffmpeg\ffmpeg.exe')
$hasH64 = (Test-Path -PathType Leaf (Join-Path $destMods 'raw\x64\picasa_raw_helper64.exe')) -and (Test-Path -PathType Leaf (Join-Path $destMods 'raw\x64\libraw.dll'))
$hasX86 = Test-Path -PathType Leaf (Join-Path $destMods 'raw\libraw.dll')
$lfXmlCount = 0
$lfDir = Join-Path $destMods 'raw\lensfun'
if (Test-Path -PathType Container $lfDir) {
    $lfXmlCount = @(Get-ChildItem -Path $lfDir -Filter '*.xml' -File -ErrorAction SilentlyContinue).Count
}

Write-Host ("  Video Playback (LAV x86) : {0}" -f ($(if ($hasLav) { 'Ready' } else { 'Not installed (system DirectShow fallback)' })))
Write-Host ("  MP4 Export (FFmpeg)      : {0}" -f ($(if ($hasFf)  { 'Ready' } else { 'Not installed (legacy WMV fallback)' })))
Write-Host ("  64-bit RAW Helper        : {0}" -f ($(if ($hasH64) { 'Ready' } else { 'Not installed' })))
Write-Host ("  32-bit RAW Fallback      : {0}" -f ($(if ($hasX86) { 'Ready' } else { 'Not installed (optional)' })))
Write-Host ("  Lensfun XML Profiles     : {0}" -f ($(if ($lfXmlCount -gt 0) { "$lfXmlCount file(s) ready" } else { 'None (DNG & Sony ARW built-in corrections still active)' })))

Write-Host ''
Write-Host 'PicasaMod installation complete!' -ForegroundColor Green
Write-Host '  - Open settings inside Picasa via Tools -> PicasaMod Options... (or Ctrl+Shift+M)'
Write-Host "  - Config file (auto-created on launch): $env:LOCALAPPDATA\PicasaMod\PicasaMod.ini"
Write-Host '  - For existing RAW folders, right-click the folder -> Refresh Thumbnails.'
