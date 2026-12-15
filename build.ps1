#requires -Version 7.0
[CmdletBinding()]
param([switch]$Test, [switch]$AppContainer)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    function Invoke-BuildTool($program) {
        & $program @args
        if ($LASTEXITCODE -ne 0) { throw "$program exited with $LASTEXITCODE" }
    }

    if (-not (Test-Path .venv/Scripts/python.exe)) {
        Invoke-BuildTool uv venv --python 3.13 .venv
    }
    Invoke-BuildTool uv pip install --python .venv/Scripts/python.exe ziglang==0.14.1 unicorn==2.1.4
    $packages = '.venv/Lib/site-packages'
    $zig = "$packages/ziglang/zig.exe"
    $unicorn = "$packages/unicorn"
    New-Item -ItemType Directory -Force build | Out-Null

    # The wheel ships an MSVC static archive. Generate a MinGW import library for its DLL.
    Copy-Item "$unicorn/lib/unicorn.dll" build/
    Invoke-BuildTool $zig dlltool -m i386:x86-64 -d src/unicorn.def -l build/unicorn.lib
    Invoke-BuildTool $zig c++ -std=c++20 -O2 -Wall -Wextra -Ithird_party/idroid "-I$unicorn/include" src/main.cpp src/unicorn.cpp build/unicorn.lib -o build/iuwp.exe
    foreach ($source in Get-ChildItem tests/guest/*.c) {
        $name = $source.BaseName
        Invoke-BuildTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -fno-stack-protector $source.FullName -o "build/$name.o"
        Invoke-BuildTool $zig build-exe "build/$name.o" -target aarch64-ios "-L$packages/ziglang/lib/libc/darwin" -fentry=_main -fno-compiler-rt "-femit-bin=build/$name"
    }
    if ($Test) {
        Invoke-BuildTool $zig c++ -std=c++20 -O2 third_party/idroid/tests/host/machotest.cpp -o build/machotest.exe
        Invoke-BuildTool ./build/machotest.exe
        Invoke-BuildTool .venv/Scripts/python.exe tests/runtime.py
    }
    if ($AppContainer) {
        Invoke-BuildTool .venv/Scripts/python.exe tests/appcontainer.py
    }
} finally {
    Pop-Location
}
