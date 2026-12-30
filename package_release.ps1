param(
    [string]$Version = '',
    [switch]$SkipBuild,
    [switch]$NoCoreZip,
    [string]$LavDir = '',
    [string]$FfmpegPath = '',
    [string]$LibRaw64Path = '',
    [string]$LibRawX86Path = '',
    [string]$LensfunDir = ''
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$projDir     = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot    = Split-Path -Parent $projDir
$toolsDir    = Join-Path $repoRoot 'Refernce Material and Tool'
$buildDir    = Join-Path $projDir 'build'
$distDir     = Join-Path $projDir 'dist'
$scriptsDir  = Join-Path $projDir 'release_scripts'

# --- Resolve version from src\mod_version.h if not overridden ---
if ($Version -eq '') {
    $verHeader = Join-Path $projDir 'src\mod_version.h'
    if (Test-Path -PathType Leaf $verHeader) {
        $text = Get-Content -Raw -Path $verHeader
        if ($text -match '#define\s+PICASAMOD_VERSION_A\s+"([^"]+)"') {
            $Version = $Matches[1]
        }
    }
    if ($Version -eq '') {
        $Version = '1.0'
    }
}

Write-Host "Packaging PicasaMod v$Version..." -ForegroundColor Cyan

# --- Build Release binaries unless skipped ---
if (-not $SkipBuild) {
    $buildScript = Join-Path $projDir 'build.ps1'
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $buildScript
    if ($LASTEXITCODE -ne 0) {
        throw "build.ps1 failed with exit code $LASTEXITCODE"
    }
}

$winmmDll    = Join-Path $buildDir 'winmm.dll'
$versionDll  = Join-Path $buildDir 'version.dll'
$helper64Exe = Join-Path $buildDir 'picasa_raw_helper64.exe'

foreach ($req in @($winmmDll, $versionDll, $helper64Exe)) {
    if (-not (Test-Path -PathType Leaf $req)) {
        throw "Required built binary missing: $req. Run .\build.ps1 or omit -SkipBuild."
    }
}

# --- Helper to extract MinHook BSD-2 license header ---
function Write-MinHookLicense {
    param([string]$HeaderPath, [string]$OutPath)
    $lines = Get-Content -Path $HeaderPath
    $out = New-Object System.Collections.Generic.List[string]
    foreach ($line in $lines) {
        $out.Add($line)
        if ($line.Trim() -eq '*/') {
            break
        }
    }
    Set-Content -Path $OutPath -Value $out -Encoding UTF8
}

# --- Locate third-party binaries & license files ---
$resolvedLavDir = ''
if ($LavDir -ne '') {
    if (-not (Test-Path -PathType Leaf (Join-Path $LavDir 'LAVSplitter.ax'))) {
        throw "LAVSplitter.ax not found in $LavDir"
    }
    $resolvedLavDir = $LavDir
} elseif (Test-Path $toolsDir) {
    $foundLav = Get-ChildItem -Path $toolsDir -Filter 'LAVSplitter.ax' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($foundLav) { $resolvedLavDir = $foundLav.Directory.FullName }
}

$resolvedFfmpeg = ''
if ($FfmpegPath -ne '') {
    if (Test-Path -PathType Leaf $FfmpegPath) {
        $resolvedFfmpeg = $FfmpegPath
    } elseif (Test-Path -PathType Container $FfmpegPath) {
        $found = Get-ChildItem -Path $FfmpegPath -Filter 'ffmpeg.exe' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $resolvedFfmpeg = $found.FullName }
    }
    if ($resolvedFfmpeg -eq '') { throw "ffmpeg.exe not found at or under $FfmpegPath" }
} elseif (Test-Path $toolsDir) {
    $foundFf = Get-ChildItem -Path $toolsDir -Filter 'ffmpeg.exe' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($foundFf) { $resolvedFfmpeg = $foundFf.FullName }
}

$resolvedLibRaw64 = ''
if ($LibRaw64Path -ne '') {
    if (Test-Path -PathType Leaf $LibRaw64Path) {
        $resolvedLibRaw64 = $LibRaw64Path
    } elseif (Test-Path -PathType Container $LibRaw64Path) {
        $found = Get-ChildItem -Path $LibRaw64Path -Filter 'libraw.dll' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $resolvedLibRaw64 = $found.FullName }
    }
    if ($resolvedLibRaw64 -eq '') { throw "64-bit libraw.dll not found at or under $LibRaw64Path" }
} else {
    $cand = Join-Path $toolsDir 'LibRaw-0.22.3\bin\libraw.dll'
    if (Test-Path -PathType Leaf $cand) { $resolvedLibRaw64 = $cand }
}

$resolvedLibRawX86 = ''
if ($LibRawX86Path -ne '') {
    if (Test-Path -PathType Leaf $LibRawX86Path) {
        $resolvedLibRawX86 = $LibRawX86Path
    } elseif (Test-Path -PathType Container $LibRawX86Path) {
        $found = Get-ChildItem -Path $LibRawX86Path -Filter 'libraw.dll' -File -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $resolvedLibRawX86 = $found.FullName }
    }
    if ($resolvedLibRawX86 -eq '') { throw "32-bit libraw.dll not found at or under $LibRawX86Path" }
} else {
    $cand = Join-Path $toolsDir 'LibRaw-0.22.3-x86\bin\libraw.dll'
    if (Test-Path -PathType Leaf $cand) { $resolvedLibRawX86 = $cand }
}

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

# Verify required all-in-one dependencies
if ($resolvedLavDir -eq '')   { throw 'LAV Filters directory (with LAVSplitter.ax) not found.' }
if ($resolvedFfmpeg -eq '')   { throw 'ffmpeg.exe not found.' }
if ($resolvedLibRaw64 -eq '') { throw '64-bit LibRaw libraw.dll not found.' }

$licMinHook = Join-Path $toolsDir 'MinHook_134_lib\include\MinHook.h'
$licLav     = Join-Path $resolvedLavDir 'COPYING'
$licFfmpeg  = Join-Path $toolsDir 'ffmpeg-n9.1-latest-win64-gpl-9.1\LICENSE.txt'
$licLrLgpl  = Join-Path $toolsDir 'LibRaw-0.22.3\LICENSE.LGPL'
$licLrCddl  = Join-Path $toolsDir 'LibRaw-0.22.3\LICENSE.CDDL'
$licLensfun = Join-Path $toolsDir 'lensfun-0.3.4\docs\cc-by-sa-3.0.txt'

foreach ($lic in @($licMinHook, $licLav, $licFfmpeg, $licLrLgpl, $licLrCddl, $licLensfun)) {
    if (-not (Test-Path -PathType Leaf $lic)) {
        throw "Required license source file missing: $lic"
    }
}

# --- Prepare staging directories ---
New-Item -ItemType Directory -Force -Path $distDir | Out-Null
$stageAllRoot  = Join-Path $distDir '_stage'
$stageCoreRoot = Join-Path $distDir '_stage_core'
foreach ($tmp in @($stageAllRoot, $stageCoreRoot)) {
    if (Test-Path $tmp) {
        Remove-Item -Recurse -Force $tmp
    }
}

$allFolderName  = "PicasaMod-v$Version"
$coreFolderName = "PicasaMod-v$Version-core"
$stageAll       = Join-Path $stageAllRoot $allFolderName
$stageCore      = Join-Path $stageCoreRoot $coreFolderName

function Populate-CommonReleaseFiles {
    param([string]$Root, [switch]$IncludeAllThirdPartyLicenses)

    $licDir = Join-Path $Root 'licenses'
    $payDir = Join-Path $Root 'payload'
    $h64Dir = Join-Path $payDir 'mods\raw\x64'
    New-Item -ItemType Directory -Force -Path $licDir, $payDir, $h64Dir | Out-Null

    Copy-Item -Force (Join-Path $scriptsDir 'install.bat')         (Join-Path $Root 'install.bat')
    Copy-Item -Force (Join-Path $scriptsDir 'uninstall.bat')       (Join-Path $Root 'uninstall.bat')
    Copy-Item -Force (Join-Path $scriptsDir 'install_release.ps1') (Join-Path $Root 'install.ps1')
    Copy-Item -Force (Join-Path $scriptsDir 'README_RELEASE.txt')  (Join-Path $Root 'README.txt')
    Copy-Item -Force (Join-Path $projDir 'LICENSE')                (Join-Path $Root 'LICENSE')
    Copy-Item -Force (Join-Path $projDir 'THIRD_PARTY_NOTICES.txt') (Join-Path $Root 'THIRD_PARTY_NOTICES.txt')

    Write-MinHookLicense -HeaderPath $licMinHook -OutPath (Join-Path $licDir 'MinHook-BSD2.txt')
    if ($IncludeAllThirdPartyLicenses) {
        Copy-Item -Force $licLav     (Join-Path $licDir 'LAVFilters-GPLv2.txt')
        Copy-Item -Force $licFfmpeg  (Join-Path $licDir 'FFmpeg-GPLv3.txt')
        Copy-Item -Force $licLrLgpl  (Join-Path $licDir 'LibRaw-LGPL2.1.txt')
        Copy-Item -Force $licLrCddl  (Join-Path $licDir 'LibRaw-CDDL1.0.txt')
        Copy-Item -Force $licLensfun (Join-Path $licDir 'Lensfun-CC-BY-SA-3.0.txt')
    }

    Copy-Item -Force $winmmDll    (Join-Path $payDir 'winmm.dll')
    Copy-Item -Force $versionDll  (Join-Path $payDir 'version.dll')
    Copy-Item -Force $helper64Exe (Join-Path $h64Dir 'picasa_raw_helper64.exe')
}

# --- Populate All-in-One stage ---
Populate-CommonReleaseFiles -Root $stageAll -IncludeAllThirdPartyLicenses

$allMods = Join-Path $stageAll 'payload\mods'
$dstLav  = Join-Path $allMods 'lav'
$dstFf   = Join-Path $allMods 'ffmpeg'
$dstRaw  = Join-Path $allMods 'raw'
$dstX64  = Join-Path $dstRaw 'x64'
$dstLf   = Join-Path $dstRaw 'lensfun'

New-Item -ItemType Directory -Force -Path $dstLav, $dstFf, $dstX64 | Out-Null
Copy-Item -Force -Path (Join-Path $resolvedLavDir '*.ax'), (Join-Path $resolvedLavDir '*.dll'), (Join-Path $resolvedLavDir '*.manifest') -Destination $dstLav
if (-not (Test-Path -PathType Leaf (Join-Path $dstLav 'LAVFilters.Dependencies.manifest'))) {
    Write-Warning 'LAVFilters.Dependencies.manifest not found; portable LAV loading may fail.'
}
Copy-Item -Force $resolvedFfmpeg   (Join-Path $dstFf 'ffmpeg.exe')
Copy-Item -Force $resolvedLibRaw64 (Join-Path $dstX64 'libraw.dll')

if ($resolvedLibRawX86 -ne '') {
    Copy-Item -Force $resolvedLibRawX86 (Join-Path $dstRaw 'libraw.dll')
}

if ($resolvedLensfunDir -ne '') {
    $xmls = Get-ChildItem -Path $resolvedLensfunDir -Filter '*.xml' -File -ErrorAction SilentlyContinue
    if ($xmls) {
        New-Item -ItemType Directory -Force -Path $dstLf | Out-Null
        Copy-Item -Force -Path $xmls.FullName -Destination $dstLf
    }
}

$allZip = Join-Path $distDir "$allFolderName.zip"
if (Test-Path $allZip) { Remove-Item -Force $allZip }
Write-Host "Creating $allZip..."
[System.IO.Compression.ZipFile]::CreateFromDirectory($stageAll, $allZip, [System.IO.Compression.CompressionLevel]::Optimal, $true)

$hashTargets = @($allZip)

# --- Populate Core-Only stage ---
$coreZip = ''
if (-not $NoCoreZip) {
    Populate-CommonReleaseFiles -Root $stageCore
    $coreZip = Join-Path $distDir "$coreFolderName.zip"
    if (Test-Path $coreZip) { Remove-Item -Force $coreZip }
    Write-Host "Creating $coreZip..."
    [System.IO.Compression.ZipFile]::CreateFromDirectory($stageCore, $coreZip, [System.IO.Compression.CompressionLevel]::Optimal, $true)
    $hashTargets += $coreZip
}

# --- Generate SHA256SUMS.txt ---
$hashTargets += @($winmmDll, $versionDll, $helper64Exe)
$sumsPath = Join-Path $distDir 'SHA256SUMS.txt'
$sumLines = New-Object System.Collections.Generic.List[string]
foreach ($item in $hashTargets) {
    $h = Get-FileHash -Path $item -Algorithm SHA256
    $leaf = Split-Path -Leaf $item
    $sumLines.Add("$($h.Hash.ToLower())  $leaf")
}
Set-Content -Path $sumsPath -Value $sumLines -Encoding ASCII

# --- Cleanup staging directories ---
foreach ($tmp in @($stageAllRoot, $stageCoreRoot)) {
    if (Test-Path $tmp) {
        Remove-Item -Recurse -Force $tmp
    }
}

Write-Host ''
Write-Host 'Release packaging complete:' -ForegroundColor Green
foreach ($f in @($allZip, $coreZip, $sumsPath)) {
    if ($f -ne '' -and (Test-Path -PathType Leaf $f)) {
        $mb = [math]::Round((Get-Item $f).Length / 1MB, 2)
        Write-Host ("  {0} ({1} MB)" -f $f, $mb)
    }
}
