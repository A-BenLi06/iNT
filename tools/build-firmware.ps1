#requires -Version 7.0
[CmdletBinding()]
param(
    [string]$CacheDirectory = "$PSScriptRoot/../.cache",
    [string]$ZigPath = "$PSScriptRoot/../.venv/Lib/site-packages/ziglang/zig.exe",
    [switch]$PrepareDistribution,
    [ValidateSet('x64', 'arm64')][string]$Architecture = 'x64'
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$cache = (New-Item -ItemType Directory -Force -Path $CacheDirectory).FullName
$zig = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ZigPath)
$goVersion = '1.26.12'
$zigVersion = '0.14.1'
$rev = 'a64df1cec9600a74c423cf9f0f61a056b09be953'
$Architecture = $Architecture.ToLowerInvariant()
$arm64 = $Architecture -eq 'arm64'
$goArch = $arm64 ? 'arm64' : 'amd64'
$zigTarget = $arm64 ? 'aarch64-windows-gnu' : 'x86_64-windows-gnu'
$buildDirectory = $arm64 ? 'build/arm64' : 'build'
$machine = $arm64 ? [Reflection.PortableExecutable.Machine]::Arm64 : [Reflection.PortableExecutable.Machine]::Amd64

function Get-VerifiedInput([string]$name, [string]$url, [string]$sha) {
    $file = Join-Path $cache $name
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) {
        $download = "$file.$([guid]::NewGuid()).part"
        try {
            curl.exe -fsSL --retry 2 $url -o $download
            if ((Get-FileHash -LiteralPath $download).Hash -ne $sha) { throw "Invalid SHA-256 for $name" }
            [IO.File]::Move($download, $file, $true)
        } finally {
            if (Test-Path -LiteralPath $download) { Remove-Item -LiteralPath $download -Force }
        }
    }
    if ((Get-FileHash -LiteralPath $file).Hash -ne $sha) { throw "Invalid SHA-256 for $name" }
    $file
}

function Assert-FirmwareMachine([string]$exe) {
    $stream = [IO.File]::OpenRead($exe)
    try {
        $pe = [Reflection.PortableExecutable.PEReader]::new($stream)
        try {
            if ($null -eq $pe.PEHeaders.PEHeader -or $pe.PEHeaders.CoffHeader.Machine -ne $machine) {
                throw "Unexpected PE machine in $exe for win-$Architecture"
            }
        } finally { $pe.Dispose() }
    } finally { $stream.Dispose() }
}

function Get-FirmwareBuildInfo([string]$exe) {
    Assert-FirmwareMachine $exe
    $listing = & go version -m $exe
    if ($listing[0] -notmatch "\sgo$([regex]::Escape($goVersion))$" -or
        !($listing -match '^\s+path\s+idroid/tools/fwprep$') -or
        !($listing -match '^\s+build\s+GOOS=windows$') -or
        !($listing -match "^\s+build\s+GOARCH=$goArch$") -or
        !($listing -match '^\s+build\s+CGO_ENABLED=1$') -or
        ($listing -match '^\s+=>\s')) {
        throw 'Unexpected Go toolchain, module or target in firmware extractor'
    }
    $listing
}

function Export-FirmwareSource([string]$exe, [string]$source, [string]$archive, [string[]]$listing) {
    # Review changes to the actual linked versions before adding them here.
    $audit = @{
        'github.com/VividCortex/ewma@v1.2.0' = @('MIT', 'LICENSE')
        'github.com/acarl005/stripansi@v0.0.0-20180116102854-5a71ef0e047d' = @('MIT', 'LICENSE')
        'github.com/apex/log@v1.9.0' = @('MIT', 'LICENSE')
        'github.com/blacktop/go-apfs@v1.0.34' = @('Apache-2.0', 'LICENSE')
        'github.com/blacktop/go-plist@v1.0.2' = @('BSD-2-Clause', 'LICENSE')
        'github.com/blacktop/lzfse-cgo@v1.3.0' = @('MIT with LZFSE BSD-3-Clause and libzbitmap MIT', 'LICENSE')
        'github.com/dustin/go-humanize@v1.1.0' = @('MIT', 'LICENSE')
        'github.com/fatih/color@v1.19.0' = @('MIT', 'LICENSE.md')
        'github.com/hashicorp/golang-lru/v2@v2.0.7' = @('MPL-2.0 with BSD-3-Clause simplelru/list.go', 'LICENSE', 'simplelru/LICENSE_list')
        'github.com/mattn/go-colorable@v0.1.14' = @('MIT', 'LICENSE')
        'github.com/mattn/go-isatty@v0.0.20' = @('MIT', 'LICENSE')
        'github.com/mattn/go-runewidth@v0.0.16' = @('MIT', 'LICENSE')
        'github.com/pkg/errors@v0.9.1' = @('BSD-2-Clause', 'LICENSE')
        'github.com/rivo/uniseg@v0.4.7' = @('MIT', 'LICENSE.txt')
        'github.com/ulikunitz/xz@v0.5.17' = @('BSD-3-Clause', 'LICENSE')
        'github.com/vbauerster/mpb/v7@v7.5.3' = @('Unlicense', 'UNLICENSE')
        'golang.org/x/crypto@v0.60.0' = @('BSD-3-Clause', 'LICENSE', 'PATENTS')
        'golang.org/x/sync@v0.25.0' = @('BSD-3-Clause', 'LICENSE', 'PATENTS')
        'golang.org/x/sys@v0.50.0' = @('BSD-3-Clause', 'LICENSE', 'PATENTS')
    }
    $notices = (New-Item -ItemType Directory -Path "$source/licenses").FullName
    $modules = @(
        foreach ($line in $listing -match '^\s+dep\s') {
            if ($line -notmatch '^\s+dep\s+(\S+)\s+(\S+)\s+(h1:\S+)$') {
                throw "Unexpected linked firmware dependency: $line"
            }
            $module, $version, $sum = $Matches[1], $Matches[2], $Matches[3]
            $key = "$module@$version"
            $review = $audit[$key]
            if (!$review) { throw "Unaudited linked firmware module $key" }
            $escaped = [regex]::Replace($key, '[A-Z]', { param($m) '!' + $m.Value.ToLowerInvariant() })
            foreach ($name in $review[1..($review.Count - 1)]) {
                $destination = "$notices/go-modules/$module/$name"
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
                Copy-Item -LiteralPath "$env:GOMODCACHE/$escaped/$name" -Destination $destination
            }
            $audit.Remove($key)
            [ordered]@{ module = $module; version = $version; sum = $sum; license = $review[0] }
        }
    )
    if ($audit.Count) { throw "Expected firmware modules missing from the binary: $($audit.Keys -join ', ')" }

    & go mod verify | Out-Host
    & go mod vendor
    Copy-Item -LiteralPath "$source/aea/LICENSE" -Destination "$notices/AEA-MIT.txt"
    foreach ($name in 'LICENSE', 'PATENTS') {
        Copy-Item -LiteralPath "$cache/go/$name" -Destination "$notices/Go-$name.txt"
    }
    foreach ($library in 'crypto', 'net', 'sys', 'text') {
        foreach ($name in 'LICENSE', 'PATENTS') {
            Copy-Item -LiteralPath "$cache/go/src/vendor/golang.org/x/$library/$name" -Destination "$notices/Go-x-$library-$name.txt"
        }
    }
    # The Cgo dependencies include code with separate native notices.
    $zigRoot = Split-Path -Parent $zig
    $native = (New-Item -ItemType Directory -Path "$source/zig-runtime-sources").FullName
    Copy-Item -LiteralPath "$zigRoot/LICENSE" -Destination "$notices/Zig-LICENSE.txt"
    Copy-Item -LiteralPath "$zigRoot/lib/libc/mingw/COPYING" -Destination "$notices/MinGW-w64-COPYING.txt"
    Copy-Item -LiteralPath "$zigRoot/lib/libc/mingw", "$zigRoot/lib/compiler_rt", "$zigRoot/lib/compiler_rt.zig" -Destination $native -Recurse
    $lzfse = Get-VerifiedInput 'lzfse-BSD-3-Clause.txt' 'https://raw.githubusercontent.com/lzfse/lzfse/e634ca58b4821d9f3d560cdc6df5dec02ffc93fd/LICENSE' '2a20082c2219edbbdb2e862a0566ba4f762a564ade7c04b09250ae4464bc4b32'
    $bitmap = Get-VerifiedInput 'libzbitmap-MIT.txt' 'https://raw.githubusercontent.com/eafer/libzbitmap/2fcb0809f5879697c6f97df8058e9f7b1df96e0d/LICENSE' '40e65e7ba62903c113ae3f7dd582cc4e7a8e9719519a367381810f0d2d3539e2'
    Copy-Item -LiteralPath $lzfse, $bitmap -Destination $notices
    $listing[0] = "iuwp-firmware.exe: go$goVersion"
    $listing | Set-Content -LiteralPath "$source/go-version-m.txt" -Encoding utf8
    @(
        "iNT Windows firmware extractor. AEA source from iDroid at $rev."
        'The matching adapter, vendored dependencies, licenses and Zig runtime source are included.'
        "Build prerequisites are Go $goVersion and Zig $zigVersion on PATH."
        'Run these commands in this directory in PowerShell 7.'
        ''
        '$env:GOOS = "windows"'
        ('$env:GOARCH = "{0}"' -f $goArch)
        if ($arm64) { '$env:GOARM64 = "v8.0"' }
        '$env:CGO_ENABLED = "1"'
        ('$env:CC = "zig.exe cc -target {0}"' -f $zigTarget)
        ('$env:CXX = "zig.exe c++ -target {0}"' -f $zigTarget)
        'go build -mod=vendor -buildvcs=false -trimpath -o iuwp-firmware.exe .'
        ''
        "Go standard library source: https://github.com/golang/go/tree/go$goVersion/src"
        "Zig source: https://github.com/ziglang/zig/tree/$zigVersion/lib"
    ) | Set-Content -LiteralPath "$source/README.txt" -Encoding utf8
    [IO.Compression.ZipFile]::CreateFromDirectory($source, $archive)

    [ordered]@{
        schema = 1
        platform = "win-$Architecture"
        binarySha256 = (Get-FileHash -LiteralPath $exe).Hash.ToLowerInvariant()
        sourceSha256 = (Get-FileHash -LiteralPath $archive).Hash.ToLowerInvariant()
        goVersion = $goVersion
        zigVersion = $zigVersion
        iDroidRevision = $rev
        modules = $modules
    }
}

Push-Location "$PSScriptRoot/.."
$old = @{}
foreach ($name in 'PATH','GOPATH','GOMODCACHE','GOCACHE','CGO_ENABLED','CC','CXX','GOTOOLCHAIN','GOOS','GOARCH','GOAMD64','GOARM64','GOFLAGS','GOWORK') {
    $old[$name] = [Environment]::GetEnvironmentVariable($name)
}
try {
    if (!(Test-Path -LiteralPath $zig -PathType Leaf)) {
        if ($PSBoundParameters.ContainsKey('ZigPath')) { throw "Missing Zig compiler at $zig" }
        ./build.ps1
    }
    if ((& $zig version) -ne $zigVersion) { throw "Expected Zig $zigVersion" }
    $build = (New-Item -ItemType Directory -Force -Path $buildDirectory).FullName
    $goArchive = "go$goVersion.windows-amd64.zip"
    $zip = Get-VerifiedInput $goArchive "https://go.dev/dl/$goArchive" '9c7ccefaccc9865cc5493fb02f6eddc053d45acbc6e86f30ab6c400613d7fcf4'
    if (!(Test-Path -LiteralPath "$cache/go/bin/go.exe")) { tar.exe -xf $zip -C $cache }
    $env:PATH = "$cache/go/bin;$(Split-Path -Parent $zig);$env:PATH"
    if ((& go version) -ne "go version go$goVersion windows/amd64") { throw "Expected Go $goVersion x64" }
    $env:GOPATH = Join-Path $cache 'gopath'
    $env:GOMODCACHE = Join-Path $env:GOPATH 'pkg/mod'
    $env:GOCACHE = Join-Path $cache 'gocache'
    $env:CGO_ENABLED = '1'
    $env:CC = "zig.exe cc -target $zigTarget"
    $env:CXX = "zig.exe c++ -target $zigTarget"
    $env:GOTOOLCHAIN = 'local'
    $env:GOOS = 'windows'
    $env:GOARCH = $goArch
    $env:GOAMD64 = 'v1'
    $env:GOARM64 = 'v8.0'
    $env:GOFLAGS = ''
    $env:GOWORK = 'off'

    $repo = Join-Path $cache 'iDroid'
    if (!(Test-Path -LiteralPath "$repo/.git")) {
        git init -q $repo
        git -C $repo remote add origin https://github.com/tiann/iDroid.git
    }
    if (!(git -C $repo rev-list --all | Where-Object { $_ -eq $rev })) {
        git -C $repo fetch -q --depth=1 --filter=blob:none origin $rev
        git -C $repo update-ref refs/iuwp/fwprep $rev
    }
    $stage = (New-Item -ItemType Directory -Path "$build/firmware-build-$([guid]::NewGuid().ToString('N'))").FullName
    try {
        git -C $repo archive "--output=$stage/fw.tar" $rev LICENSE tools/fwprep/go.mod tools/fwprep/go.sum tools/fwprep/aea
        tar.exe -xf "$stage/fw.tar" -C $stage
        $source = "$stage/tools/fwprep"
        Copy-Item tools/firmware/*.go $source
        $exe = "$stage/iuwp-firmware.exe"
        $archive = "$stage/firmware-source.zip"
        Push-Location -LiteralPath $source
        try {
            if ($arm64 -and [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'Arm64') {
                $testOutput = (New-Item -ItemType Directory -Path "$stage/cross-tests").FullName
                & go test -c -mod=readonly -p 5 -o $testOutput . ./aea
                foreach ($name in 'fwprep.test.exe', 'aea.test.exe') {
                    Assert-FirmwareMachine "$testOutput/$name"
                }
                Write-Host 'Cross-compiled both firmware test suites. Runtime tests require Windows ARM64.'
            } else {
                & go test -mod=readonly -p 5 . ./aea
            }
            & go build -mod=readonly -buildvcs=false -trimpath -p 5 -o $exe .
            $listing = Get-FirmwareBuildInfo $exe
            if ($PrepareDistribution) {
                Copy-Item -LiteralPath "$stage/LICENSE" -Destination "$source/LICENSE"
                $manifest = Export-FirmwareSource $exe $source $archive $listing
                $manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$stage/firmware-distribution.json" -Encoding utf8
            }
        } finally { Pop-Location }
        Copy-Item -LiteralPath "$source/aea/LICENSE" -Destination "$build/aea-LICENSE"
        [IO.File]::Move($exe, "$build/iuwp-firmware.exe", $true)
        if ($PrepareDistribution) {
            [IO.File]::Move($archive, "$build/firmware-source.zip", $true)
            [IO.File]::Move("$stage/firmware-distribution.json", "$build/firmware-distribution.json", $true)
        }
    } finally {
        $resolvedStage = (Resolve-Path -LiteralPath $stage).Path
        if ([IO.Path]::GetDirectoryName($resolvedStage) -eq $build -and
            [IO.Path]::GetFileName($resolvedStage) -match '^firmware-build-[0-9a-f]{32}$') {
            Remove-Item -LiteralPath $resolvedStage -Recurse -Force
        }
    }
} finally {
    foreach ($item in $old.GetEnumerator()) { [Environment]::SetEnvironmentVariable($item.Key, $item.Value) }
    Pop-Location
}
