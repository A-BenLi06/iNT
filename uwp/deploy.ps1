#requires -Version 7.0
[CmdletBinding()]
param([string]$Stage, [string]$Sysroot)
$ErrorActionPreference = 'Stop'
if (!$Stage) { $Stage = Get-Content "$PSScriptRoot/../build/uwp-obj/stage.txt" -Raw }
$Stage = (Resolve-Path -LiteralPath $Stage).Path
$manifest = Join-Path $Stage 'AppxManifest.xml'
$id = ([xml](Get-Content -LiteralPath $manifest -Raw)).Package.Identity
if ($id.Name -notmatch '^iUWP\.[0-9a-f]{32}$') { throw 'Expected an iUWP development package' }

# Validate the extracted tree before registering a new version.
if ($Sysroot) {
    $source = (Resolve-Path -LiteralPath $Sysroot).Path
    $files = [System.Collections.Generic.List[System.IO.FileInfo]]::new()
    $dirs = [System.Collections.Generic.Stack[string]]::new()
    $dirs.Push($source)
    while ($dirs.Count) {
        $dir = $dirs.Pop()
        if ((Get-Item -LiteralPath $dir -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Unexpected reparse point in system directory: $dir"
        }
        foreach ($item in Get-ChildItem -LiteralPath $dir -Force) {
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Unexpected reparse point: $item" }
            if ($item.PSIsContainer) { $dirs.Push($item.FullName) }
            else { $files.Add($item) }
        }
    }
    if (!(Test-Path -LiteralPath (Join-Path $source 'usr/lib/dyld') -PathType Leaf) -or
        !($files.Name -match '^dyld_shared_cache_arm64e?$')) { throw 'Missing dyld or ARM64 shared cache' }
}
Import-Module Appx -UseWindowsPowerShell
$installed = Get-AppxPackage -Name $id.Name
if (!$installed -or $installed.InstallLocation -ne $Stage) {
    if ($installed -and [version]$installed.Version -ge [version]$id.Version) {
        throw 'A different development directory is registered. Build with a higher -Version.'
    }
    Add-AppxPackage -Register $manifest
    $installed = Get-AppxPackage -Name $id.Name
}
if (!$installed -or $installed.InstallLocation -ne $Stage) { throw 'Development package was not registered' }
if ($Sysroot) {
    $cache = Join-Path $env:LOCALAPPDATA "Packages/$($installed.PackageFamilyName)/LocalCache"
    $target = Join-Path $cache 'SystemRoot'
    if (Test-Path -LiteralPath $target) { throw "Already provisioned. Existing system files left in $target" }
    $temp = Join-Path $cache "staging-$([guid]::NewGuid())"
    New-Item -ItemType Directory -Path $temp -Force | Out-Null
    try {
        foreach ($item in $files) {
            $dest = Join-Path $temp ([IO.Path]::GetRelativePath($source, $item.FullName))
            [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest)) | Out-Null
            [IO.File]::Copy($item.FullName, $dest)
        }
        [IO.Directory]::Move($temp, $target)
    } finally {
        if (Test-Path -LiteralPath $temp) {
            $remaining = Get-Item -LiteralPath $temp
            if ($remaining.Parent.FullName -eq (Resolve-Path -LiteralPath $cache).Path -and
                $remaining.Name -match '^staging-[0-9a-f-]{36}$') {
                Remove-Item -LiteralPath $remaining.FullName -Recurse -Force
            }
        }
    }
    Write-Output $target
}
Write-Output "$($installed.PackageFamilyName)!App"
