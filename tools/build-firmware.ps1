#requires -Version 7.0
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$PSNativeCommandUseErrorActionPreference = $true
Push-Location "$PSScriptRoot/.."
$old = @{}
foreach ($name in 'PATH','GOPATH','GOCACHE','CGO_ENABLED','CC','CXX','GOTOOLCHAIN') {
    $old[$name] = [Environment]::GetEnvironmentVariable($name)
}
try {
    if (!(Test-Path .venv/Lib/site-packages/ziglang/zig.exe)) { ./build.ps1 }
    New-Item -ItemType Directory -Force .cache, build | Out-Null
    $zip = '.cache/go1.26.12.windows-amd64.zip'
    $sha = '9c7ccefaccc9865cc5493fb02f6eddc053d45acbc6e86f30ab6c400613d7fcf4'
    if (!(Test-Path $zip)) {
        curl.exe -fsSL --retry 2 "https://go.dev/dl/$(Split-Path $zip -Leaf)" -o "$zip.part"
        if ((Get-FileHash "$zip.part").Hash -ne $sha) { throw 'Invalid Go archive' }
        Move-Item "$zip.part" $zip
    }
    if ((Get-FileHash $zip).Hash -ne $sha) { throw 'Invalid Go archive' }
    if (!(Test-Path .cache/go/bin/go.exe)) { tar.exe -xf $zip -C .cache }
    $env:PATH = "$(Resolve-Path .cache/go/bin);$(Resolve-Path .venv/Lib/site-packages/ziglang);$env:PATH"
    $env:GOPATH = Join-Path $PWD '.cache/gopath'
    $env:GOCACHE = Join-Path $PWD '.cache/gocache'
    $env:CGO_ENABLED = '1'
    $env:CC = 'zig.exe cc -target x86_64-windows-gnu'
    $env:CXX = 'zig.exe c++ -target x86_64-windows-gnu'
    $env:GOTOOLCHAIN = 'local'

    $rev = 'a64df1cec9600a74c423cf9f0f61a056b09be953'
    $repo = '.cache/iDroid'
    if (!(Test-Path "$repo/.git")) {
        git init -q $repo
        git -C $repo remote add origin https://github.com/tiann/iDroid.git
    }
    if (!(git -C $repo rev-list --all | Where-Object { $_ -eq $rev })) {
        git -C $repo fetch -q --depth=1 --filter=blob:none origin $rev
        git -C $repo update-ref refs/iuwp/fwprep $rev
    }
    $stage = New-Item -ItemType Directory ".cache/fw-$([guid]::NewGuid())"
    try {
        git -C $repo archive "--output=$stage/fw.tar" $rev tools/fwprep/go.mod tools/fwprep/go.sum tools/fwprep/aea
        tar.exe -xf "$stage/fw.tar" -C $stage
        Copy-Item tools/firmware/*.go "$stage/tools/fwprep/"
        $exe = Join-Path $PWD 'build/iuwp-firmware.exe'
        Push-Location "$stage/tools/fwprep"
        try {
            go test -mod=readonly -p 5 . ./aea
            go build -mod=readonly -trimpath -p 5 -o $exe .
        } finally { Pop-Location }
        Copy-Item "$stage/tools/fwprep/aea/LICENSE" build/aea-LICENSE
    } finally {
        if ($stage.Parent.FullName -eq (Resolve-Path .cache).Path -and $stage.Name -match '^fw-[0-9a-f-]{36}$') {
            Remove-Item -LiteralPath $stage.FullName -Recurse -Force
        }
    }
} finally {
    foreach ($item in $old.GetEnumerator()) { [Environment]::SetEnvironmentVariable($item.Key, $item.Value) }
    Pop-Location
}
