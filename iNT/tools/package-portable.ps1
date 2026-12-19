#requires -Version 7.0
# SPDX-License-Identifier: GPL-3.0-or-later
using namespace System.Reflection.PortableExecutable

[CmdletBinding()]
param(
    [string]$RuntimeBuild = "$PSScriptRoot/../build",
    [string]$Output,
    [ValidateSet('x64', 'arm64')]
    [string]$Architecture = 'x64',
    [switch]$IncludeFirmware,
    [string]$FirmwareBuild,
    [switch]$IncludeIsolatedPasteboard,
    [string]$IsolatedPasteboardBuild
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
$runtime = (Resolve-Path -LiteralPath $RuntimeBuild).Path
$Architecture = $Architecture.ToLowerInvariant()
$platform = "win-$Architecture"
$arm64 = $Architecture -eq 'arm64'
if ($arm64 -and $IncludeIsolatedPasteboard) { throw 'The independent pasteboard package requires Windows x64' }
$nativeHost = $arm64 ? 'iuwp-arm64.exe' : 'iuwp.exe'
$libraryDirectory = $arm64 ? 'Library-arm64' : 'Library'
$machine = $arm64 ? [Machine]::Arm64 : [Machine]::Amd64
$suffix = ($IncludeFirmware ? '-firmware' : '') + ($IncludeIsolatedPasteboard ? '-pasteboard' : '')
$archiveName = "iNT-portable-$platform$suffix.zip"
if (!$Output) { $Output = "$root/build/$archiveName" }
if (!$FirmwareBuild) { $FirmwareBuild = $arm64 ? "$runtime/arm64" : $runtime }
if (!$IsolatedPasteboardBuild) { $IsolatedPasteboardBuild = "$runtime/isolated-pasteboard" }
$outputFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$build = (New-Item -ItemType Directory -Force -Path "$root/build").FullName
$downloads = (New-Item -ItemType Directory -Force -Path "$build/portable-input").FullName
$stage = (New-Item -ItemType Directory -Path "$build/portable-$([guid]::NewGuid().ToString('N'))").FullName
$payload = "$stage/package"
$desktopRuntime = '10.0.16'
$pythonArchitecture = $arm64 ? 'arm64' : 'amd64'
$pythonName = "python-3.14.11-embeddable-$pythonArchitecture.zip"
$python = @{
    name = $pythonName
    url = "https://www.python.org/ftp/python/3.14.11/$pythonName"
    sha256 = $arm64 ? '1ee103a939207ca6a08889709bdb9b671cad97e15b41a67100794fcdac8cf915' : '516a66eb4ac3e0ae7d3ec16ae637f7857b4e7e50bfd7655a66a3c483cfbc8c47'
}
$pillowName = "pillow-13.0.0-cp314-cp314-win_$pythonArchitecture.whl"
$pillowPath = $arm64 ? '41/9f/e5b51f2ce8ef4563215334035403ce61a244f93a2e65c24a940131618f87' : '50/e2/7ad17747517e4c813dca78257d6bb593466f8231baf1384bc98d92745edb'
$pillow = @{
    name = $pillowName
    url = "https://files.pythonhosted.org/packages/$pillowPath/$pillowName"
    sha256 = $arm64 ? 'a6aaa7871aebca081eb5c45f83e845bbd9712ae99fa9286dbfdcee835e63f4b4' : 'f7cbb7a64e7ec664775195e4f81923bc8a93d9451b963f844e59118f63147a7a'
}

function Get-VerifiedArchive($artifact) {
    $cached = "$downloads/$($artifact.name)"
    $file = $cached
    if (!(Test-Path -LiteralPath $cached -PathType Leaf)) {
        $file = "$stage/$($artifact.name)"
        Invoke-WebRequest -Uri $artifact.url -OutFile $file
    }
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $artifact.sha256) {
        throw "SHA-256 mismatch for $file"
    }
    if ($file -ne $cached) {
        [IO.File]::Move($file, $cached, $true)
    }
    return $cached
}

function Copy-PayloadFile([string]$source, [string]$relative) {
    $destination = "$payload/$relative"
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
    Copy-Item -LiteralPath $source -Destination $destination
}

function Assert-PayloadMachine([string]$relative) {
    $reader = [PEReader]::new([IO.File]::OpenRead("$payload/$relative"))
    try {
        $actual = $reader.PEHeaders.CoffHeader.Machine
        if ($actual -ne $machine) { throw "Expected $machine for $relative, found $actual" }
    } finally { $reader.Dispose() }
}

function Assert-GuestWorker {
    $body = [IO.File]::ReadAllBytes("$payload/build/Runtime/iUWPPasted")
    if ($body.Length -lt 32 -or [BitConverter]::ToUInt32($body, 0) -ne [uint32]4277009103 -or
        [BitConverter]::ToUInt32($body, 4) -ne 0x100000C -or [BitConverter]::ToUInt32($body, 12) -ne 2) {
        throw 'Expected a thin ARM64 Mach-O worker executable'
    }
}

try {
    if ($IncludeIsolatedPasteboard) {
        $clipboard = (Resolve-Path -LiteralPath $IsolatedPasteboardBuild).Path
        $metadata = "$clipboard/pasteboard-distribution.json"
        if (!(Test-Path -LiteralPath $metadata -PathType Leaf)) {
            throw 'Run tools/build-isolated-pasteboard.ps1 before packaging the independent pasteboard'
        }
        $pasteboardInfo = Get-Content -LiteralPath $metadata -Raw | ConvertFrom-Json -AsHashtable
        $components = @('phase3-sessiond.exe', 'iuwp_phase3.dll', 'Runtime/iUWPPasted')
        if ($pasteboardInfo.schema -ne 1 -or $pasteboardInfo.platform -ne $platform -or
            $pasteboardInfo.binaries.Count -ne $components.Count) {
            throw 'Unsupported independent pasteboard distribution manifest'
        }
        foreach ($name in $components) {
            Copy-PayloadFile "$clipboard/$name" "build/$name"
            if ((Get-FileHash -LiteralPath "$payload/build/$name").Hash -ne $pasteboardInfo.binaries[$name]) {
                throw "Independent pasteboard binary digest mismatch for $name"
            }
        }
        Copy-PayloadFile "$clipboard/pasteboard-source.zip" 'source/pasteboard-source.zip'
        Copy-PayloadFile "$clipboard/pasteboard-NOTICE.txt" 'licenses/isolated-pasteboard-NOTICE.txt'
        if ((Get-FileHash -LiteralPath "$payload/source/pasteboard-source.zip").Hash -ne $pasteboardInfo.sourceSha256 -or
            (Get-FileHash -LiteralPath "$payload/licenses/isolated-pasteboard-NOTICE.txt").Hash -ne $pasteboardInfo.noticeSha256) {
            throw 'Independent pasteboard source or notice does not match the distribution manifest'
        }
        Assert-PayloadMachine 'build/phase3-sessiond.exe'
        Assert-PayloadMachine 'build/iuwp_phase3.dll'
        Assert-GuestWorker
    }
    if ($IncludeFirmware) {
        $firmware = (Resolve-Path -LiteralPath $FirmwareBuild).Path
        $metadata = "$firmware/firmware-distribution.json"
        if (!(Test-Path -LiteralPath $metadata -PathType Leaf)) {
            throw 'Build a matching extractor with tools/build-firmware.ps1 -PrepareDistribution first'
        }
        $firmwareInfo = Get-Content -LiteralPath $metadata -Raw | ConvertFrom-Json -AsHashtable
        if ($firmwareInfo.schema -ne 1 -or $firmwareInfo.platform -ne $platform) {
            throw 'Unsupported firmware distribution manifest'
        }
        Copy-PayloadFile "$firmware/iuwp-firmware.exe" 'build/iuwp-firmware.exe'
        Copy-PayloadFile "$firmware/firmware-source.zip" 'source/firmware-source.zip'
        if ((Get-FileHash -LiteralPath "$payload/build/iuwp-firmware.exe").Hash -ne $firmwareInfo.binarySha256 -or
            (Get-FileHash -LiteralPath "$payload/source/firmware-source.zip").Hash -ne $firmwareInfo.sourceSha256) {
            throw 'Firmware binary or source SHA-256 does not match the distribution manifest'
        }
        Assert-PayloadMachine 'build/iuwp-firmware.exe'
    }
    foreach ($relative in $nativeHost, 'Runtime/iUWPUIKit.dylib', 'Runtime/iUWPPasteboard.dylib') {
        Copy-PayloadFile "$runtime/$relative" "build/$relative"
    }
    foreach ($relative in 'tools/ipa.py', 'tools/ipa_icons.py', 'third_party/idroid/scripts/ipa_preflight.py') {
        Copy-PayloadFile "$root/$relative" $relative
    }
    foreach ($name in 'COPYING', 'COPYING_GLIB', 'COPYING.LGPL2') {
        Copy-PayloadFile "$runtime/$Architecture/$name" "licenses/Unicorn-$name"
    }
    Copy-PayloadFile "$root/third_party/idroid/LICENSE" 'licenses/iDroid-GPL-3.0.txt'
    Copy-PayloadFile "$root/third_party/ioswine/LICENSE" 'licenses/ioswine-MIT.txt'

    [IO.Compression.ZipFile]::ExtractToDirectory((Get-VerifiedArchive $python), "$payload/python")
    [IO.Compression.ZipFile]::ExtractToDirectory((Get-VerifiedArchive $pillow), "$payload/python/packages")
    # Keep embeddable Python isolated and add only bundled module paths.
    Set-Content -LiteralPath "$payload/python/python314._pth" -Encoding ascii -Value @(
        'python314.zip', '.', 'packages', '../tools'
    )

    $packages = "$downloads/nuget"
    $sdk = & dotnet --version
    if ($LASTEXITCODE -ne 0) { throw "Cannot determine .NET SDK version" }
    $manager = "$payload/build/$libraryDirectory"
    $publish = @(
        'publish', "$root/src/library/iUWP.Library.csproj", '-c', 'Release', '-r', $platform,
        '--self-contained', 'true', "-p:RuntimeFrameworkVersion=$desktopRuntime", "-p:RestorePackagesPath=$packages",
        '--artifacts-path', "$stage/dotnet", '--output', $manager
    )
    & dotnet @publish
    if ($LASTEXITCODE -ne 0) { throw "Self-contained WPF publish failed with exit code $LASTEXITCODE" }
    Remove-Item -LiteralPath "$manager/iUWP.Library.pdb" -ErrorAction SilentlyContinue
    foreach ($relative in "build/$nativeHost", "build/$libraryDirectory/iUWP.Library.exe",
                          "build/$libraryDirectory/coreclr.dll", "build/$libraryDirectory/wpfgfx_cor3.dll",
                          'python/python.exe', 'python/python314.dll') {
        Assert-PayloadMachine $relative
    }
    foreach ($module in Get-ChildItem -LiteralPath "$payload/python/packages" -Recurse -File -Filter '*.pyd') {
        Assert-PayloadMachine ([IO.Path]::GetRelativePath($payload, $module.FullName))
    }

    $managerDeps = Get-Content -LiteralPath "$manager/iUWP.Library.deps.json" -Raw | ConvertFrom-Json -AsHashtable
    $frameworks = [ordered]@{}
    foreach ($framework in 'Microsoft.NETCore.App', 'Microsoft.WindowsDesktop.App') {
        $key = "runtimepack.$framework.Runtime.$platform/$desktopRuntime"
        if (!$managerDeps.libraries.ContainsKey($key)) { throw "Missing pinned self-contained framework $key" }
        $frameworks[$framework] = $desktopRuntime
    }
    $coreNotices = "$packages/microsoft.netcore.app.runtime.$platform/$desktopRuntime"
    $wpfNotices = "$packages/microsoft.windowsdesktop.app.runtime.$platform/$desktopRuntime"
    Copy-PayloadFile "$coreNotices/LICENSE.TXT" 'licenses/dotnet-runtime-LICENSE.txt'
    Copy-PayloadFile "$coreNotices/THIRD-PARTY-NOTICES.TXT" 'licenses/dotnet-runtime-THIRD-PARTY-NOTICES.txt'
    Copy-PayloadFile "$wpfNotices/LICENSE" 'licenses/dotnet-wpf-LICENSE.txt'
    Copy-PayloadFile "$root/docs/PORTABLE.md" 'README.md'

    $paths = [ordered]@{}
    foreach ($file in Get-ChildItem -LiteralPath $payload -File -Recurse | Sort-Object FullName) {
        $relative = [IO.Path]::GetRelativePath($payload, $file.FullName).Replace('\', '/')
        $paths[$relative] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    $revision = & git -C $root rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw "Cannot determine packaging source revision" }
    $workingChanges = & git -C $root status --porcelain --untracked-files=normal
    if ($LASTEXITCODE -ne 0) { throw "Cannot determine packaging source status" }
    $manifest = [ordered]@{
        platform = $platform
        packagingRevision = $revision
        packagingWorkingChanges = [bool]$workingChanges
        dotnetSdk = $sdk
        dotnetRuntime = $frameworks
        python = $python
        pillow = $pillow
        sha256 = $paths
    }
    if ($IncludeFirmware) { $manifest.firmware = $firmwareInfo }
    if ($IncludeIsolatedPasteboard) { $manifest.isolatedPasteboard = $pasteboardInfo }
    $manifest | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath "$payload/package.json" -Encoding utf8

    $archive = "$stage/$archiveName"
    [IO.Compression.ZipFile]::CreateFromDirectory($payload, $archive)
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $outputFile) | Out-Null
    [IO.File]::Move($archive, $outputFile, $true)
    Get-Item -LiteralPath $outputFile
} finally {
    $resolvedStage = (Resolve-Path -LiteralPath $stage).Path
    if ([IO.Path]::GetDirectoryName($resolvedStage) -eq $build -and
        [IO.Path]::GetFileName($resolvedStage) -match '^portable-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $resolvedStage -Recurse -Force
    }
}
