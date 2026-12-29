param(
    [string]$LibRawSrc = '',
    [string]$OutDir = '',
    [ValidateSet('MT', 'MD')]
    [string]$Runtime = 'MT',
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

$projDir  = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent $projDir

if ($LibRawSrc -eq '') {
    $LibRawSrc = Join-Path $repoRoot 'Refernce Material and Tool\LibRaw-0.22.3-src'
}
if ($OutDir -eq '') {
    $OutDir = Join-Path $repoRoot 'Refernce Material and Tool\LibRaw-0.22.3-x86'
}

$vcvars32 = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat'
if (-not (Test-Path $vcvars32)) {
    throw "vcvars32.bat not found at $vcvars32"
}
$makefile = Join-Path $LibRawSrc 'Makefile.msvc'
if (-not (Test-Path $makefile)) {
    throw "Makefile.msvc not found at $makefile"
}

New-Item -ItemType Directory -Force -Path (Join-Path $LibRawSrc 'object'), (Join-Path $LibRawSrc 'bin'), (Join-Path $LibRawSrc 'lib') | Out-Null

$cleanLine = ''
if ($Clean) {
    $cleanLine = 'nmake /nologo -f Makefile.msvc clean'
}

$buildCmd = Join-Path $env:TEMP '_build_libraw_x86.cmd'
$cmdLines = @(
    '@echo off',
    "call `"$vcvars32`"",
    'if errorlevel 1 exit /b %errorlevel%',
    "pushd `"$LibRawSrc`"",
    'if errorlevel 1 exit /b %errorlevel%'
)
if ($cleanLine -ne '') {
    $cmdLines += $cleanLine
}
$cmdLines += @(
    "nmake /nologo -f Makefile.msvc `"COPT=/EHsc /MP /$Runtime /I. /DWIN32 /O2 /W0 /nologo`" bin\libraw.dll bin\raw-identify.exe",
    'if errorlevel 1 (popd & exit /b %errorlevel%)',
    'popd',
    'exit /b 0'
)
Set-Content -Path $buildCmd -Value ($cmdLines -join "`r`n") -Encoding ASCII

Write-Host "Building LibRaw 0.22.3 (x86, /$Runtime) from $LibRawSrc ..."
& cmd.exe /c "`"$buildCmd`""
$rc = $LASTEXITCODE
Remove-Item -Force -ErrorAction SilentlyContinue $buildCmd
if ($rc -ne 0) {
    throw "LibRaw build failed with exit code $rc"
}

# Stage self-contained x86 SDK into OutDir
$outBin = Join-Path $OutDir 'bin'
$outLib = Join-Path $OutDir 'lib'
$outInc = Join-Path $OutDir 'libraw'
New-Item -ItemType Directory -Force -Path $outBin, $outLib, $outInc | Out-Null

Copy-Item -Force (Join-Path $LibRawSrc 'bin\libraw.dll')       (Join-Path $outBin 'libraw.dll')
Copy-Item -Force (Join-Path $LibRawSrc 'bin\raw-identify.exe') (Join-Path $outBin 'raw-identify.exe')
Copy-Item -Force (Join-Path $LibRawSrc 'lib\libraw.lib')       (Join-Path $outLib 'libraw.lib')
Copy-Item -Force (Join-Path $LibRawSrc 'libraw\*.h')           $outInc

Write-Host "LibRaw x86 staged at $OutDir :"
Get-Item (Join-Path $outBin 'libraw.dll'), (Join-Path $outBin 'raw-identify.exe'), (Join-Path $outLib 'libraw.lib') |
    Select-Object FullName, Length | Format-Table -AutoSize
