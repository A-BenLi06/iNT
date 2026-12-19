#requires -Version 7.0
$ErrorActionPreference = 'Stop'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'MSVC x64 build tools are required' }
Push-Location "$PSScriptRoot/../../.."
try {
    & "$vs/Common7/Tools/Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
    New-Item -ItemType Directory -Force build/arch-pan | Out-Null
    cl.exe /nologo /O2 /std:c++20 /EHsc /W4 /utf-8 /Fo:build/arch-pan/capture.obj /Fe:build/arch-pan/capture.exe tools/experiments/capture/capture.cpp user32.lib dwmapi.lib d3d11.lib windowsapp.lib
    if ($LASTEXITCODE) { throw "MSVC exited with $LASTEXITCODE" }
} finally {
    Pop-Location
}
