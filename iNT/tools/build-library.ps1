#requires -Version 7.0
using namespace System.Reflection.PortableExecutable

[CmdletBinding()]
param([switch]$Arm64)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$project = Join-Path $root 'src/library/iUWP.Library.csproj'

function Publish-LibraryRuntime([string]$Runtime, [string]$Folder, [Machine]$Expected) {
    $output = Join-Path $root "build/$Folder"
    $artifacts = Join-Path $root "build/library-artifacts/$Runtime"
    dotnet publish $project --configuration Release --runtime $Runtime --no-self-contained `
        -p:UseAppHost=true --artifacts-path $artifacts --output $output
    if ($LASTEXITCODE -ne 0) { throw "Publishing the library for $Runtime failed with $LASTEXITCODE" }

    $exe = Join-Path $output 'iUWP.Library.exe'
    $reader = [PEReader]::new([IO.File]::OpenRead($exe))
    try {
        $actual = $reader.PEHeaders.CoffHeader.Machine
        if ($actual -ne $Expected) { throw "Expected $Expected in $exe, found $actual" }
    } finally {
        $reader.Dispose()
    }
    Write-Output "Published $exe ($actual)"
}

Publish-LibraryRuntime win-x64 Library Amd64
if ($Arm64 -or [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64') {
    Publish-LibraryRuntime win-arm64 Library-arm64 Arm64
}
