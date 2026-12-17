#requires -Version 7.0
[CmdletBinding()]
param([string]$Ipa = 'build/counter.ipa', [string]$Publisher = 'CN=iUWP', [version]$Version = '0.1.0.1',
      [string[]]$GuestArguments = @())
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path $PSScriptRoot)
try {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'MSVC x64 Build Tools required' }
    & "$vs/Common7/Tools/Launch-VsDevShell.ps1" -SkipAutomaticLocation -Arch amd64 -HostArch amd64
    $sdk = Join-Path $env:WindowsSdkDir "bin/$env:WindowsSDKVersion/x64"
    $obj = 'build/uwp-obj'
    New-Item -ItemType Directory -Path $obj -Force | Out-Null
    & lib.exe /nologo /machine:x64 /def:src/unicorn.def "/out:$obj/unicorn.lib"
    if ($LASTEXITCODE) { throw 'Unicorn import library failed' }
    $flags = @('/nologo','/std:c++20','/bigobj','/utf-8','/EHsc','/permissive-','/MT','/O2','/MP',
               '/DUNICODE','/D_UNICODE','/Isrc','/Ithird_party/idroid','/I.venv/Lib/site-packages/unicorn/include')
    & cl.exe @flags "/Fo$obj/" "/Fe$obj/iUWP.exe" uwp/app.cpp uwp/guest.cpp src/unicorn.cpp /link /SUBSYSTEM:WINDOWS /APPCONTAINER windowsapp.lib bcrypt.lib "$obj/unicorn.lib"
    if ($LASTEXITCODE) { throw 'UWP build failed' }
    & .venv/Scripts/python.exe tools/package_uwp.py $Ipa $Publisher $Version.ToString(4) (Get-UICulture).Name @GuestArguments
    if ($LASTEXITCODE) { throw 'UWP staging failed' }
    $stage = Get-Content "$obj/stage.txt" -Raw
    Add-Type -AssemblyName System.Drawing
    foreach ($side in 44,50,150,300) {
        $width = if ($side -eq 300) { 620 } else { $side }
        $asset = if ($side -eq 300) { 'SplashScreen' } else { "Logo$side" }
        $bitmap = [System.Drawing.Bitmap]::new($width, $side)
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        $font = [System.Drawing.Font]::new('Segoe UI', ($side * 0.55), [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
        $format = [System.Drawing.StringFormat]::new()
        try {
            $graphics.Clear([System.Drawing.ColorTranslator]::FromHtml('#1550A0'))
            $graphics.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
            $format.Alignment = $format.LineAlignment = [System.Drawing.StringAlignment]::Center
            $rect = [System.Drawing.RectangleF]::new(0, 0, $width, $side)
            $graphics.DrawString('i', $font, [System.Drawing.Brushes]::White, $rect, $format)
            $bitmap.Save("$stage/$asset.png", [System.Drawing.Imaging.ImageFormat]::Png)
        } finally {
            $format.Dispose()
            $font.Dispose()
            $graphics.Dispose()
            $bitmap.Dispose()
        }
    }
    & "$sdk/makeappx.exe" pack /o /d $stage /p "$stage.appx"
    if ($LASTEXITCODE) { throw 'MakeAppx failed' }
    Write-Output "$stage/AppxManifest.xml"
} finally {
    Pop-Location
}
