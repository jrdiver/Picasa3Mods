param(
    [ValidateSet('MT', 'MD')]
    [string]$Runtime = 'MT'
)

$ErrorActionPreference = 'Stop'

$projDir   = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot  = Split-Path -Parent $projDir
$buildDir  = Join-Path $projDir 'build'
$mhInc     = Join-Path $repoRoot 'Refernce Material and Tool\MinHook_134_lib\include'
$mhLib     = Join-Path $repoRoot 'Refernce Material and Tool\MinHook_134_lib\lib\libMinHook.x86.lib'
$lavInc    = Join-Path $repoRoot 'Refernce Material and Tool\LAVFilters-0.83-x86\include'
$librawInc = Join-Path $repoRoot 'Refernce Material and Tool\LibRaw-0.22.3-x86'
if (-not (Test-Path (Join-Path $librawInc 'libraw\libraw.h'))) {
    $librawInc = Join-Path $repoRoot 'Refernce Material and Tool\LibRaw-0.22.3-src'
}
$vcvars32  = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat'

if (-not (Test-Path $vcvars32)) {
    throw "vcvars32.bat not found at $vcvars32"
}
if (-not (Test-Path $mhLib)) {
    throw "libMinHook.x86.lib not found at $mhLib"
}

New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

$crtFlag = "/$Runtime"
$buildCmd = Join-Path $buildDir '_build.cmd'
$cmdLines = @(
    '@echo off',
    "call `"$vcvars32`"",
    'if errorlevel 1 exit /b %errorlevel%',
    "pushd `"$projDir`"",
    'if errorlevel 1 exit /b %errorlevel%',
    "cl.exe /nologo /std:c++17 /W3 /O2 $crtFlag /EHsc /LD /I`"$mhInc`" /I`"$lavInc`" /I`"$librawInc`" /Fo`"$buildDir\\`" /Fe`"$buildDir\winmm.dll`" src\dllmain.cpp src\winmm_proxy.cpp src\log.cpp src\picasa_video_hooks.cpp src\picasa_raw_hook.cpp src\lens_correction.cpp src\dshow_lav_hook.cpp src\ffmpeg_export.cpp /link /LTCG /DEF:src\winmm.def `"$mhLib`" ole32.lib uuid.lib strmiids.lib user32.lib kernel32.lib /IMPLIB:`"$buildDir\winmm_proxy_build.lib`"",
    'if errorlevel 1 (popd & exit /b %errorlevel%)',
    "cl.exe /nologo /std:c++17 /W3 /O2 $crtFlag /EHsc /Fo`"$buildDir\\`" /Fe`"$buildDir\smoke_test.exe`" test\smoke_test.cpp /link ole32.lib uuid.lib strmiids.lib winmm.lib",
    'if errorlevel 1 (popd & exit /b %errorlevel%)',
    'popd',
    'exit /b 0'
)
Set-Content -Path $buildCmd -Value ($cmdLines -join "`r`n") -Encoding ASCII

Write-Host "Building PicasaVideoMod (x86, $crtFlag)..."
& cmd.exe /c "`"$buildCmd`""
$rc = $LASTEXITCODE
Remove-Item -Force -ErrorAction SilentlyContinue $buildCmd
if ($rc -ne 0) {
    throw "Build failed with exit code $rc"
}
Write-Host "Build succeeded:"
Write-Host "  $buildDir\winmm.dll"
Write-Host "  $buildDir\smoke_test.exe"
